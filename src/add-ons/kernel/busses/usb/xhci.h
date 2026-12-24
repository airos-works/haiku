/*
 * Copyright 2011-2019, Haiku Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Augustin Cavalier <waddlesplash>
 *		Michael Lotz <mmlr@mlotz.ch>
 *		Jian Chiang <j.jian.chiang@gmail.com>
 *		Jérôme Duval <jerome.duval@gmail.com>
 */
#ifndef XHCI_H
#define XHCI_H


#include <condition_variable.h>
#include <util/DoublyLinkedList.h>

#include "usb_private.h"
#include "xhci_hardware.h"


struct pci_info;
struct pci_device_module_info;
struct pci_device;
struct xhci_td;
struct xhci_device;
struct xhci_endpoint;
class PhysicalMemoryAllocator;
class XHCIRootHub;


// A controller that is not on PCI, such as the DesignWare USB3 core of an
// ARM SoC described by a flattened device tree.
struct xhci_platform_info {
	phys_addr_t register_base;
	size_t register_size;
	uint32 interrupt;
	bool dma_coherent;
	bool broken_port_disable;
		// DWC_usb3 up to 3.00a cannot disable a port (Linux
		// "quirk-broken-port-ped").
	bool dma_64bit;
		// The controller's DMA reaches all of memory and has to: the
		// machine has none below 4 GB (Apple Silicon). The controller must
		// take 64 bit addresses (HCCPARAMS1 AC64).
	bool usb2_only;
		// The USB 3 root ports are not used (the attachment disconnects
		// them from their PHY where it can): devices, and hubs' USB 2
		// halves, connect through the USB 2 ports.
};


/* The endpoint ring needs space for 2 TRBs per transfer
 * (one for the link TRB, and one for the Event Data TRB). */
#define XHCI_ENDPOINT_RING_SIZE	(XHCI_MAX_TRANSFERS * 2)

// How many transfers in a row may halt an endpoint with an error (other than
// a stall) and have it reset at once, see _MayRecoverHaltedEndpoint().
#define XHCI_MAX_HALT_RECOVERIES	3

/* Some controllers (the VIA VL805) read up to four TRBs past the one they
 * execute, and may later take what they read for the contents of another
 * ring that has come to use that memory. Unused TRBs follow every endpoint
 * ring, and for those controllers every transfer descriptor's TRBs. */
#define XHCI_TRB_GUARD_COUNT	4
#define XHCI_ENDPOINT_RING_STRIDE \
	(XHCI_ENDPOINT_RING_SIZE + XHCI_TRB_GUARD_COUNT)


struct xhci_td : public DoublyLinkedListLinkImpl<xhci_td> {
	xhci_trb*	trbs;
	phys_addr_t	trb_addr;
	uint32		trb_count;
	uint32		trb_used;
	uint32		trb_allocated;
		// TRBs in the allocation, guard included
	int16		chunk_slot;
	int16		chunk_endpoint;
		// the endpoint whose chunk cache the TRBs return to, or -1

	void**		buffers;
	phys_addr_t* buffer_addrs;
	size_t		buffer_size;
	uint32		buffer_count;

	Transfer*	transfer;
	uint8		trb_completion_code;
	int32		td_transferred;
	int32		trb_left;
};


struct xhci_endpoint {
	mutex 			lock;

	xhci_device*	device;
	uint8			id;
	uint8			status;

	uint16			max_burst_payload;
	uint16			max_packet_size;

	DoublyLinkedList<xhci_td> td_list;
	uint8			used;
	uint8			next;
	uint32			cancel_count;
		// Cancellation drops lock while stopping the controller. Do not link
		// new descriptors until every overlapping cancellation has finished.
	bool			recovering;
		// A halted endpoint is being reset: descriptors linked meanwhile are
		// rung once it has been.
	uint8			halt_errors;
		// transfers in a row that halted it with an error other than a stall
	bool			cancel_deferred;
		// its transfers were cancelled while the bus was suspended to idle:
		// their descriptors stay linked (the controller's dequeue pointer
		// is still on them) and new ones are refused (cancel_count stays
		// raised) until _ResumeFromIdle() clears the ring

	xhci_trb*		trbs; // [XHCI_ENDPOINT_RING_SIZE]
	phys_addr_t 	trb_addr;
};


struct xhci_td_chunk {
	xhci_trb*	trbs;
	phys_addr_t	trb_addr;
	uint32		count;
};


struct xhci_device {
	uint8 slot;
	uint8 address;
	area_id trb_area;
	phys_addr_t trb_addr;
	struct xhci_trb *trbs; // [XHCI_MAX_ENDPOINTS - 1][XHCI_ENDPOINT_RING_STRIDE]

	// TRB memory of finished transfer descriptors, kept per endpoint so that
	// it never moves from one ring to another (see XHCI_TRB_GUARD_COUNT).
	xhci_td_chunk td_chunks[XHCI_MAX_ENDPOINTS - 1][XHCI_MAX_TRANSFERS];

	area_id input_ctx_area;
	phys_addr_t input_ctx_addr;
	struct xhci_input_device_ctx *input_ctx;

	area_id device_ctx_area;
	phys_addr_t device_ctx_addr;
	struct xhci_device_ctx *device_ctx;

	xhci_endpoint endpoints[XHCI_MAX_ENDPOINTS - 1];

	bool keep_awake;
		// its driver wants its root port kept out of U3 in a suspend to idle
	bool keep_running;
		// its driver wants the whole bus left running in a suspend to idle
	bool wake_source;
		// its driver wants it to wake the system (a keyboard): remote
		// wake-up is on for it and the hubs above it (usb.cpp), and its root
		// port is watched in a suspend to idle
	bool recovery_timed_out;
		// a command to reset one of its halted endpoints got no answer

	Device* usb_device;
		// the stack's object, to set the device up again after a reset
};


class XHCI : public BusManager {
public:
	static	status_t			AddTo(Stack *stack);

								XHCI(pci_info *info, pci_device_module_info* pci, pci_device* device, Stack *stack,
									device_node* node,
									const xhci_platform_info* platform = NULL);
								~XHCI();

	virtual	const char *		TypeName() const { return "xhci"; }
	virtual	uint64				PhysicalTransferLimit() const;

			status_t			Start();
			status_t			Suspend(int32 state);
			status_t			Resume();

			// What a port controller says of a controller whose port does
			// not show everything itself (xhci_fdt.cpp)
			status_t			PlatformDisconnected();
			status_t			PlatformConnected(
									status_t (*setUp)(void* cookie),
									void* cookie);
	virtual	status_t			SubmitTransfer(Transfer *transfer);
			status_t			SubmitControlRequest(Transfer *transfer);
			status_t			SubmitNormalRequest(Transfer *transfer);
	virtual	status_t			CancelQueuedTransfers(Pipe *pipe, bool force);

	virtual	status_t			StartDebugTransfer(Transfer *transfer);
	virtual	status_t			CheckDebugTransfer(Transfer *transfer);
	virtual	void				CancelDebugTransfer(Transfer *transfer);

	virtual	status_t			NotifyPipeChange(Pipe *pipe,
									usb_change change);
	virtual	status_t			SetKeepAwake(Device *device, bool keepAwake);

			// what a bus with a disk does in a suspend to idle, unless the
			// settings say ("idle_suspend_disks"): the platform's default
			void				SetIdleSuspendDisksDefault(bool suspend);
	virtual	status_t			SetKeepRunning(Device *device,
									bool keepRunning);
	virtual	status_t			SetWakeSource(Device *device, bool wake);
			// whether devices may wake the system from a suspend to idle,
			// unless the settings say ("idle_wake"): the platform's default
			void				SetIdleWakeDefault(bool wake);
	virtual	status_t			PlatformResetPort(uint8 index);

	virtual	Device *			AllocateDevice(Hub *parent,
									int8 hubAddress, uint8 hubPort,
									usb_speed speed);
	virtual	void				FreeDevice(Device *device);

			// Port operations for root hub
			uint8				PortCount() const { return fPortCount; }
			status_t			GetPortStatus(uint8 index,
									usb_port_status *status);
			status_t			SetPortFeature(uint8 index, uint16 feature);
			status_t			ClearPortFeature(uint8 index, uint16 feature);

			status_t			GetPortSpeed(uint8 index, usb_speed *speed);

private:
			// Controller resets
			status_t			ControllerReset();
			status_t			ControllerHalt();
			bool				_ControllerGone();

			// Suspend to idle
			void				_StopEndpoints(int32& stopped);
			void				_ResetResumeDevices();
			status_t			_ResetResumeDevice(xhci_device* device,
									uint8 port);
			status_t			_ConfigureResetDevice(xhci_device* device,
									uint32 endpointFlags);
			status_t			_SuspendToIdle();
			status_t			_ResumeFromIdle();
			status_t			_ClearEndpointRing(xhci_endpoint* endpoint);
			void				_FinishDeferredCancels();
			void				_CheckIdleWake(uint32 status);
			status_t			_PowerDown();
			status_t			_PowerUp();
			void				_ResetCommandRing();
			status_t			_DetachDevices();
			void				_SetInterruptModeration();

			// Interrupt functions
	static	int32				InterruptHandler(void *data);
			int32				Interrupt();

			// Device management
	inline	xhci_device*		_DeviceAt(uint8 slot) const;
			void				CleanupDevice(xhci_device *device);

			// Endpoint management
			status_t			ConfigureEndpoint(xhci_endpoint* ep, uint8 slot,
									uint8 number, uint8 type, bool directionIn,
									uint16 interval, uint16 maxPacketSize,
									usb_speed speed, uint8 maxBurst,
									uint16 bytesPerInterval);
			uint8				_GetEndpointState(xhci_endpoint* ep);

			status_t			_InsertEndpointForPipe(Pipe *pipe);
			status_t			_RemoveEndpointForPipe(Pipe *pipe);

			// Event management
	static	int32				EventThread(void *data);
			void				CompleteEvents();
			void				ProcessEvents();

			// Transfer management
	static	int32				FinishThread(void *data);
			void				FinishTransfers();

			// Descriptor management
			xhci_td *			CreateDescriptor(uint32 trbCount,
									uint32 bufferCount, size_t bufferSize,
									xhci_endpoint* endpoint = NULL);
			void				FreeDescriptor(xhci_td *descriptor);
			void				_FreeDescriptorChunks(xhci_device* device);

			size_t				WriteDescriptor(xhci_td *descriptor,
									generic_io_vec *vector, size_t vectorCount, bool physical,
									const usb_isochronous_data* isochronous = NULL);
			size_t				ReadDescriptor(xhci_td *descriptor,
									generic_io_vec *vector, size_t vectorCount, bool physical,
									const usb_isochronous_data* isochronous,
									size_t received);

			status_t			_LinkDescriptorForPipe(xhci_td *descriptor,
									xhci_endpoint *endpoint);
			status_t			_UnlinkDescriptorForPipe(xhci_td *descriptor,
									xhci_endpoint *endpoint);
			bool				_MayRecoverHaltedEndpoint(
									xhci_endpoint* endpoint);
			void				_RecoverHaltedEndpoint(
									xhci_endpoint* endpoint, xhci_td* td);

			// Command
			void				DumpRing(xhci_trb *trb, uint32 size);
			void				QueueCommand(xhci_trb *trb);
			void				HandleCmdComplete(xhci_trb *trb);
			void				HandleTransferComplete(xhci_trb *trb);
			status_t			DoCommand(xhci_trb* trb, bool poll = false);

			// Doorbell
			void				Ring(uint8 slot, uint8 endpoint);

			// DMA memory: uncached on controllers that do not snoop the CPU
			// caches, from the USB stack otherwise
			status_t			AllocateChunk(void** logicalAddress,
									phys_addr_t* physicalAddress, size_t size);
			status_t			FreeChunk(void* logicalAddress,
									phys_addr_t physicalAddress, size_t size);
			area_id				AllocateArea(void** logicalAddress,
									phys_addr_t* physicalAddress, size_t size,
									const char* name);
	inline	void				_DeviceMemoryBarrier();
	inline	bool				_DirectPhysical(Transfer* transfer) const;
			bool				_Trusted64BitDMA() const;
			generic_size_t		_PhysicalTRBLength(phys_addr_t address,
									generic_size_t remaining,
									const xhci_endpoint* endpoint) const;
			bool				_IsDisabledSuperSpeedPort(uint8 index) const;

			// Commands
			status_t			Noop(bool poll = false);
			status_t			EnableSlot(uint8 *slot);
			status_t			DisableSlot(uint8 slot);
			status_t			SetAddress(uint64 inputContext, bool bsr,
									uint8 slot);
			status_t			ConfigureEndpoint(uint64 inputContext,
									bool deconfigure, uint8 slot);
			status_t			EvaluateContext(uint64 inputContext,
									uint8 slot);
			status_t			ResetEndpoint(bool preserve, xhci_endpoint* endpoint);
			status_t			StopEndpoint(bool suspend, xhci_endpoint* endpoint);
			status_t			SetTRDequeue(uint64 dequeue, uint16 stream,
									uint8 endpoint, uint8 slot);
			status_t			ResetDevice(uint8 slot);

			// Operational register functions
	inline	void				WriteOpReg(uint32 reg, uint32 value);
	inline	uint32				ReadOpReg(uint32 reg);
	inline	status_t			WaitOpBits(uint32 reg, uint32 mask, uint32 expected,
									bigtime_t timeout = 250000);

			// Capability register functions
	inline	uint32				ReadCapReg32(uint32 reg);
	inline	void				WriteCapReg32(uint32 reg, uint32 value);

			// Runtime register functions
	inline	uint32				ReadRunReg32(uint32 reg);
	inline	void				WriteRunReg32(uint32 reg, uint32 value);

			// Doorbell register functions
	inline	uint32				ReadDoorReg32(uint32 reg);
	inline	void				WriteDoorReg32(uint32 reg, uint32 value);

			// Context functions
	inline	addr_t				_OffsetContextAddr(addr_t p);
	inline	uint32				_ReadContext(uint32* p);
	inline	void				_WriteContext(uint32* p, uint32 value);
	inline	uint64				_ReadContext(uint64* p);
	inline	void				_WriteContext(uint64* p, uint64 value);

			void				_SwitchIntelPorts();

private:
			area_id				fRegisterArea;
			uint8 *				fRegisters;
			uint32				fCapabilityRegisterOffset;
			uint32				fOperationalRegisterOffset;
			uint32				fRuntimeRegisterOffset;
			uint32				fDoorbellRegisterOffset;

			pci_info *			fPCIInfo;
			pci_device_module_info* fPci;
			pci_device*			fDevice;

			Stack *				fStack;
			PhysicalMemoryAllocator* fDMAAllocator;
			bool				fDMAAnyAddress;
			bool				fTransfers64Bit;
				// reaches transfer buffers above 4 GB
			uint32				fIRQ;
			bool				fUseMSI;
			bool				fInterruptInstalled;
			bool				fBrokenPortDisable;
			bool				fUSB2Only;
			bool				fTRBOverfetch;
			mutex				fChunkLock;

			area_id				fErstArea;
			xhci_erst_element *	fErst;
			xhci_trb *			fEventRing;
			xhci_trb *			fCmdRing;
			uint64				fCmdAddr;
			uint32				fCmdResult[2];

			area_id				fDcbaArea;
			struct xhci_device_context_array * fDcba;
			phys_addr_t			fDcbaPhysical;
			phys_addr_t			fErstPhysical;
			phys_addr_t			fCmdRingPhysical;
			bool				fPortsDisconnected;
			bool				fIdleSuspended;
			bool				fNeedsResetResume;
			bool				fResettingDevices;
			enum port_change : uint8 {
				kPortUnchanged,
				kPortRescan,
				kPortLost
			};
			port_change			fPortChange[XHCI_MAX_PORTS];
			bool				fIdleKeptRunning;
				// transfers are refused and doorbells held back
			bool				fIdleSuspendDisks;
				// "idle_suspend_disks true" in the xhci driver settings: a
				// bus with a disk is suspended to idle too
			bool				fIdleSuspendDisksSet;
				// the settings say which
			bool				fIdleHalted;
				// commands are refused
			mutex				fIdleLock;
				// a suspend to idle and its resume against cancelling
				// transfers (which sends commands, or may not)
			bool				fIdleWake;
				// a wake source (a keyboard) may end a suspend to idle: its
				// root port in U3 with the controller left running
			bool				fIdleWakeSet;
				// the settings say ("idle_wake")
			bool				fIdleWakeTest;
				// test ("test_idle_wake true"): the controller sends an
				// event every 2 s in the sleep (MFINDEX wrap events), which
				// wakes the system as a port's would
			bool				fPortWakeArmed[XHCI_MAX_PORTS];
				// in the sleep: a wake source is behind this port
			bool				fIdleWakeArmed;
				// in the sleep: the controller runs for a wake source
			int32				fIdleWakeReported;
				// wake events reported in the sleep
			uint32				fIdleWakePortStatus;
				// the port status that was reported
			uint32				fIdleWakeStatus;
				// and the controller's
			uint8				fIdleWakePort;
			bool				fPortIdleSuspended[XHCI_MAX_PORTS];
			bool				fIdleD3Allowed;
				// explicitly selected by "idle_d3" in the xhci settings
			bool				fDeepIdleD3;
				// platform default, only for deep suspend to idle
			bool				fIdlePoweredDown;
				// in D3hot, with its state saved (XHCI 1.2 § 4.23.2)
			uint32				fIdlePortStatus[XHCI_MAX_PORTS];
				// what the ports looked like before

			struct {
				uint32			command;
				uint32			dnctrl;
				uint32			dcbaap_lo;
				uint32			dcbaap_hi;
				uint32			config;
				uint32			erstsz;
				uint32			erstba_lo;
				uint32			erstba_hi;
				uint32			erdp_lo;
				uint32			erdp_hi;
				uint32			iman;
				uint32			imod;
			} fSavedRegisters;

			spinlock			fSpinlock;

			sem_id				fCmdCompSem;
			bool				fStopThreads;
			int32				fGone;
				// the controller has disappeared from the bus

			// Root Hub
			XHCIRootHub *		fRootHub;

			// Port management
			uint8				fPortCount;
			uint8				fSlotCount;
			usb_speed			fPortSpeeds[XHCI_MAX_PORTS];
			// a warm reset change that does not clear (a USB-C port whose
			// lanes all carry DisplayPort: no clock for its USB 3 side)
			bool				fStuckWarmResetChange[XHCI_MAX_PORTS];
			bool				fPortGoneChange[XHCI_MAX_PORTS];
				// a disconnect still to be reported after the controller left

			// Scratchpad
			uint32				fScratchpadCount;
			area_id				fScratchpadArea[XHCI_MAX_SCRATCHPADS];
			void *				fScratchpad[XHCI_MAX_SCRATCHPADS];

			// Devices
			// (by slot; allocated when a slot is first used, and kept: an event
			// for a slot that was just disabled may still look at it)
			struct xhci_device*	fDevices[XHCI_MAX_DEVICES];
			int32				fContextSizeShift; // 0/1 for 32/64 bytes

			// Transfers
			mutex				fFinishedLock;
			DoublyLinkedList<xhci_td> fFinishedList;
			Pipe*				fProcessingPipe;
			ConditionVariable	fCallbackDone;
			sem_id				fFinishTransfersSem;
			thread_id			fFinishThread;

			// Events
			sem_id				fEventSem;
			thread_id			fEventThread;
			mutex				fEventLock;
			uint16				fEventIdx;
			uint16				fCmdIdx;
			uint8				fEventCcs;
			uint8				fCmdCcs;

			// Transfer error log rate limiting; guarded by fEventLock.
			bigtime_t			fLastTransferErrorLog;
			uint32				fSuppressedTransferErrors;
			uint8				fLastTransferErrorCode;

			uint32				fExitLatMax;
};


class XHCIRootHub : public Hub {
public:
									XHCIRootHub(Object *rootObject,
										int8 deviceAddress);

static	status_t					ProcessTransfer(XHCI *ehci,
										Transfer *transfer);
};


#endif // !XHCI_H
