/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_DCP_H
#define APPLE_DCP_H


#include <OS.h>

#include <lock.h>

#include "apple_dart.h"
#include "apple_rtkit.h"


struct dcp_packet_header;


/*!	The display coprocessor's memory for RTKit: the coprocessor's own DART,
	adopted from the boot loader.
*/
class DCPMemory : public AppleRTKitMemory {
public:
								DCPMemory(AppleDart& dart);

	virtual	status_t			Map(phys_addr_t address, size_t size,
									uint64* _deviceAddress);
	virtual	void				Unmap(phys_addr_t address, size_t size);
	virtual	status_t			Lookup(uint64 deviceAddress, size_t size,
									phys_addr_t* _address);

private:
			struct Mapping {
				phys_addr_t		address;
				size_t			size;
				uint64			device_address;
			};

			AppleDart&			fDart;
			Mapping				fMappings[16];
};


/*!	A built-in panel driven by the display coprocessor (DCP), through its
	IOMobileFramebuffer endpoint, as far as its backlight goes: the picture
	stays the boot frame buffer the boot loaders set up. One thread owns the
	coprocessor; requests reach it through Set*() and are applied there.
*/
class AppleDCP {
public:
								AppleDCP(int node);
								~AppleDCP();

			status_t			Init();
			void				Uninit();

			// what the panel control device asks for
			status_t			SetBrightness(float level);
			status_t			GetBrightness(float* _level);
			status_t			SetPower(bool on);
			bool				Power() const { return fRequestedPower; }
			uint32				Flags() const;
			uint32				MaximumNits() const { return fMaximumNits; }
			uint32				CurrentNits() const { return fNits; }

	//!	Restart, power off: the coprocessor goes back to "quiesced".
			void				Shutdown();

	/*!	A system sleep (the device manager's power hook): with
		"sleep_power_off true" in the settings, the display pipe is powered
		off as Linux does it for DPMS off, and on again with the boot frame
		buffer as its layer 0 after the sleep. Otherwise nothing happens
		(the backlight is off already: DPMS through power_daemon).
	*/
			status_t			Suspend();
			status_t			Resume();

private:
			struct MemoryDescriptor {
				area_id			area;
				phys_addr_t		physical_address;
				uint64			device_address;
				size_t			size;
				bool			piodma;
				bool			used;
			};

	static	status_t			_ThreadEntry(void* data);
			void				_Run();
			status_t			_Start();
			status_t			_FindDevices();
			status_t			_AdoptDarts();
			void				_Stop();

	static	void				_ReceiveMessage(void* cookie, uint32 endpoint,
									uint64 message);

			// IOMobileFramebuffer (dcp_iomfb.cpp)
			status_t			_StartIomfb();
			status_t			_Pump(bigtime_t timeout);
			void				_HandleMessage(uint64 message);
			void				_HandleCallback(uint32 context, uint32 offset,
									uint32 length);
			bool				_Callback(uint32 number,
									const uint8* input, uint32 inputLength,
									uint8* output, uint32 outputLength);
			status_t			_Call(const char* tag, const void* input,
									uint32 inputLength, void* output,
									uint32 outputLength,
									bigtime_t timeout = 2000000);
			status_t			_CallSimple(const char* tag,
									uint32* _result = NULL);
			status_t			_SwapBacklight(uint32 nits, bool on);
			status_t			_ApplyRequests();

			// the display pipe off and on (a system sleep)
			status_t			_WaitForPipe(int32 request);
			void				_ApplyPipeRequest();
			status_t			_PipeOff();
			status_t			_PipeOn();
			status_t			_Swap(const char* what, bool layer,
									bool clear, uint32 nits, bool on);
			void				_FindFrameBuffer();
			void				_ReadLayers(const char* when);
			uint32				_RequestedNits() const;

			uint32				_AllocateDescriptor();
			status_t			_AllocateBuffer(uint64 size, uint64* _device,
									uint64* _deviceSize, uint32* _id);
			status_t			_MapPhysical(uint64 physical, uint64 size,
									uint64* _device, uint64* _deviceSize,
									uint32* _id);
			bool				_IsDisplayRegister(uint64 physical,
									uint64 size) const;

			int					fNode;
			mutex				fLock;
				// held by the thread while it talks to the coprocessor
			thread_id			fThread;
			volatile bool		fQuit;
			bool				fStarted;
			bool				fFailed;
			bool				fShutDown;
			bool				fTrace;
			bool				fModeSet;

			AppleDart			fDart;
			AppleDart			fDisplayDart;
			uint32				fPiodmaStream;
			DCPMemory			fMemory;
			AppleRTKit			fRTKit;
			bool				fRTKitAwake;

			// from the device tree
			phys_addr_t			fCoprocessor;
			phys_addr_t			fMailbox;
			uint32				fMailboxVector;
			phys_addr_t			fRegisters[8];
			size_t				fRegisterSizes[8];
			uint32				fRegisterCount;
			uint64				fScratchRegister;
			uint64				fDoorbellRegister;
			uint64				fClockFrequency;

			// the shared memory of the endpoint
			area_id				fSharedArea;
			uint8*				fShared;
			phys_addr_t			fSharedPhysical;
			uint64				fSharedDevice;
			bool				fInitialized;

			// the message queue the RTKit handler fills
			uint64				fMessages[64];
			uint32				fMessageHead;
			uint32				fMessageCount;

			// calls in flight (ours) and callbacks being served
			uint32				fTxOffset;
			uint32				fCallDepth;
			bool				fCallDone[8];
			uint32				fCallbackDepth;
			bool				fCallbackLogged[1000];

			MemoryDescriptor	fDescriptors[32];

			// the backlight
			uint32				fBrightnessScale;
			uint32				fNits;
				// as the firmware published it
			uint32				fMaximumNits;
			uint32				fSwapsCompleted;
			uint32				fLastSwap;

			// requests, under fRequestLock
			spinlock			fRequestLock;
			float				fRequestedLevel;
			bool				fRequestedPower;
			bool				fBrightnessRequested;
			bool				fPowerRequested;
			bool				fResend;
			uint32				fAppliedNits;
			bool				fAppliedPower;
			bool				fApplied;

			// the display pipe in a system sleep
			int32				fPipeRequest;
				// kPipe*, under fRequestLock; the thread sets it back to
				// kPipeNone when done
			status_t			fPipeStatus;
			bool				fPipeOff;
			uint32				fPipeCycles;
			// the boot frame buffer, layer 0 of the pipe
			uint64				fFrameBufferDevice;
			uint32				fFrameBufferWidth;
			uint32				fFrameBufferHeight;
			uint32				fFrameBufferStride;
			uint32				fLayerFormat;
			area_id				fLayerArea;
			volatile uint32*	fLayerRegisters;
				// 0x230050000: the layer address registers at 0x54 and
				// 0x1018 (BOOT.md, "The display coprocessor")
};


#endif	// APPLE_DCP_H
