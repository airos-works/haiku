/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The driver's own declarations, shared by apple_agx.cpp (probe, start,
 * channels) and agx_render.cpp (work submission).
 */
#ifndef AGX_DRIVER_H
#define AGX_DRIVER_H


#include "apple_agx.h"

#include <graphics/apple_agx/apple_agx.h>
#include <graphics/apple_agx/asahi_drm_render.h>


namespace agx {


// gpu.rs
static const uint32 kEndpointFirmware = 0x20;
static const uint32 kEndpointDoorbell = 0x21;
static const uint64 kMessageInit = 0x81ULL << 48;
static const uint64 kInitDataMask = (1ULL << 44) - 1;
static const uint64 kMessageTxDoorbell = 0x83ULL << 48;
static const uint64 kMessageFwCtl __attribute__((unused)) = 0x84ULL << 48;
static const uint64 kMessageRxDoorbell = 0x42ULL << 48;
static const uint64 kDoorbellKick = 0x10;
static const uint64 kDoorbellDeviceControl = 0x11;

static const uint64 kIovaPrivate = 0xffffffa000000000ULL;
static const uint64 kIovaGpuRO = 0xffffffa600000000ULL;
static const uint64 kIovaShared = 0xffffffa800000000ULL;
static const uint64 kIovaSharedRO = 0xffffffaa00000000ULL;
static const uint64 kIovaGpu = 0xffffffac00000000ULL;
static const uint64 kIovaRTKit = 0xffffffae00000000ULL;
static const uint64 kIovaRTKitEnd = 0xffffffae10000000ULL;
static const uint64 kIovaMMIO = 0xffffffaf00000000ULL;
static const uint64 kIovaMMIOEnd = 0xffffffb000000000ULL;

// mmu.rs
static const uint64 kPPLMagic = 0x4b1d000000000002ULL;

// regs.rs
static const uint32 kSGXFaultInfo __attribute__((unused)) = 0x17030;
static const uint32 kSGXIdVersion = 0xd04000;
static const uint32 kSGXCoreMask0 = 0xd01500;
static const uint32 kSGXCoreMask1 = 0xd01514;
static const uint32 kASCCPUControl = 0x44;
static const uint32 kASCCPURun = 1 << 4;

// channel sizes (gpu.rs, channel.rs)
static const uint32 kPipes = 4;
static const uint32 kTxRingSize = 0x100;
static const uint32 kEventRingSize = 0x100;
static const uint32 kKTraceRingSize = 0x200;
static const uint32 kStatsRingSize = 0x100;


struct Handoff {
	uint64	magic_ap;
	uint64	magic_fw;
	uint8	lock_ap;
	uint8	lock_fw;
	uint16	__pad0;
	uint32	turn;
	uint32	cur_slot;
	uint32	__pad1;
	struct {
		uint64	state;
		uint64	address;
		uint64	size;
	} flush[AGX_UAT_NUM_CONTEXTS + 1];
	uint8	unk2;
	uint8	__pad2[7];
	uint64	unk3;
};
static_assert(offsetof(Handoff, flush) == 0x20, "handoff");
static_assert(offsetof(Handoff, unk2) == 0x638, "handoff");
static_assert(offsetof(Handoff, unk3) == 0x640, "handoff");

struct TTBSlot {
	uint64	ttb0;
	uint64	ttb1;
};


template<typename T>
static inline T
load(const T* address)
{
	return __atomic_load_n(address, __ATOMIC_ACQUIRE);
}


template<typename T, typename V>
static inline void
store(T* address, V value)
{
	__atomic_store_n(address, (T)value, __ATOMIC_RELEASE);
}


static inline void
memory_sync()
{
	__asm__ __volatile__("dsb sy" ::: "memory");
}


static inline agx_u64
gpu_pointer(uint64 address)
{
	agx_u64 pointer;
	pointer.value = address;
	return pointer;
}




//	#pragma mark - work submission (agx_render.cpp)


//!	An object of a GpuHeap: where the CPU and the GPU see it.
struct GpuObject {
	void*		cpu;
	uint64		gpu;
	size_t		size;
	GpuHeap*	heap;
};

#define AGX_NUM_EVENTS			128		// event.rs, NUM_EVENTS
#define AGX_NUM_BUFFER_SLOTS	127		// buffer.rs, NUM_BUFFERS
#define AGX_WORK_QUEUE_SIZE		0x500	// queue/mod.rs, WQ_SIZE
#define AGX_TVB_PAGE_SIZE		0x8000	// buffer.rs, PAGE_SIZE
#define AGX_TVB_BLOCK_SIZE		0x20000	// 4 pages
#define AGX_TVB_INITIAL_BLOCKS	8		// asahi.rs, initial_tvb_size
#define AGX_TVB_MAX_BLOCKS		64		// what this driver grows to
#define AGX_MAX_ATTACHMENTS		16

/*!	A work queue (workqueue.rs): a ring of pointers to work items the
	firmware takes in order, of one pipe type, with one event slot.
*/
struct AgxWorkQueue {
	GpuObject	info;			// QueueInfo, private
	GpuObject	state;			// RingState, shared
	GpuObject	ring;			// uint64[size], shared
	GpuObject	gpu_buf;		// 0x2c18 bytes, private
	uint32		size;
	uint32		wptr;
	uint32		pipe_type;		// AGX_PIPE_*
	uint32		priority;		// the pipe index: 0 to 3
	bool		is_new;
	int32		event_slot;		// -1: none yet
	uint32		event_value;	// where the slot's stamp is when idle
	uint64		event_seq;
};

/*!	A tiler heap (buffer.rs, "Buffer"): blocks of 128 KiB in the user VM
	the firmware takes pages from while it bins primitives, and its
	descriptor the firmware keeps per buffer manager slot.
*/
struct AgxTilerBuffer {
	GpuObject	info;			// BufferInfo, private
	GpuObject	block_ctl;		// shared
	GpuObject	counter;		// shared
	GpuObject	page_list;		// user VM, firmware private
	GpuObject	block_list;
	GpuObject	kernel_buffer;	// shared, 0x40
	GpuObject	stats;			// shared
	GpuObject	tpc;			// user VM, firmware private
	GpuObject	blocks[AGX_TVB_MAX_BLOCKS];	// user VM
	uint32		block_count;
	uint32		max_pages;
	uint32		max_blocks;
	int32		slot;			// buffer manager slot, -1: none
	bool		bound;			// the firmware knows it in that slot
};

struct AgxUserMapping {
	area_id		area;			// the buffer's memory
	uint64		gpu;
	uint64		size;
};

#define AGX_MAX_USER_BUFFERS	64
#define AGX_MAX_USER_MAPPINGS	96

/*!	A user VM (mmu.rs, Vm): a lower half of the UAT with its own tables,
	bound to a TTB slot while it renders. The kernel range (from the VM's
	creator, as drm_asahi_vm_create has it) holds the driver's objects:
	GPU-shared below its middle, GPU- and firmware-private above.
*/
struct AgxVm {
	UatPageTable*	table;
	int32		slot;			// TTB slot 1 to 63, -1: not bound
	GpuHeap		ualloc;
	GpuHeap		ualloc_priv;
	area_id		dummy_area;		// the page at AGX_IOVA_UNK_PAGE
	uint32		buffer_count;
	struct {
		uint32	handle;
		area_id	area;
		uint8*	address;
		phys_addr_t physical;
		uint64	size;
	}			buffers[AGX_MAX_USER_BUFFERS];
	uint32		mapping_count;
	AgxUserMapping mappings[AGX_MAX_USER_MAPPINGS];
};

/*!	A render queue (queue/mod.rs): a notifier, a GPU context, a tiler
	buffer and the vertex and fragment work queues.
*/
struct AgxRenderQueue {
	AgxVm*		vm;
	uint32		id;
	uint64		usc_exec_base;
	GpuObject	notifier_list;	// NotifierList, shared
	GpuObject	threshold;		// uint64, shared
	GpuObject	notifier;		// Notifier, private
	GpuObject	context;		// GpuContextData, shared
	AgxTilerBuffer buffer;
	AgxWorkQueue vtx;
	AgxWorkQueue frag;
	uint64		counter;		// V13_0B4's command counter
};

#define AGX_MAX_JOB_OBJECTS		16

//!	One render in flight: its objects, freed once its stamps are reached.
struct AgxRenderJob {
	GpuObject	objects[AGX_MAX_JOB_OBJECTS];
	uint32		object_count;
	uint32		vtx_value;		// the stamps that mean "done"
	uint32		frag_value;
	GpuObject	run_vertex;		// for a dump
	GpuObject	run_fragment;
	GpuObject	vtx_sequence;
	GpuObject	frag_sequence;
	GpuObject	scene;
	GpuObject	barrier;
	GpuObject	init_buffer;
};


struct TxChannel {
	uint32*				read_ptr;
	uint32*				write_ptr;
	uint8*				ring;
	uint32				count;
	uint32				message_size;
	uint32				wptr;
	ChannelRing			raw;
};

struct RxChannel {
	ChannelState*		state;		// one per sub-channel
	uint8*				ring;
	uint32				count;
	uint32				message_size;
	uint32				sub_channels;
	uint32				rptr[AGX_FWLOG_LEVELS];
	ChannelRing			raw;
};


class AppleAGX {
public:
								AppleAGX(int node);
								~AppleAGX();

			status_t			Init();
			void				Uninit();

			status_t			ReadStatus(char* buffer, size_t* _length,
									off_t position);
			status_t			Control(uint32 op, void* buffer,
									size_t length);

private:
	static	status_t			_ThreadEntry(void* data);
			void				_Run();

			status_t			_ReadSettings();
			status_t			_FindDevice();
			status_t			_Probe();
			status_t			_ReadIdRegisters();
			status_t			_ReadM1n1Blobs();
			void				_CheckReservedMemory();
			void				_CompareBlobs();
			status_t			_Start();
			status_t			_InitUat();
			status_t			_HandoffInit();
			bool				_HandoffLock();
			void				_HandoffUnlock();
			status_t			_BuildInitData();
			status_t			_MakeTx(TxChannel& channel, GpuHeap& ring,
									uint32 count, uint32 messageSize,
									bool fwctl);
			status_t			_MakeRx(RxChannel& channel, uint32 count,
									uint32 messageSize, uint32 subChannels);
			status_t			_MapIO();
			status_t			_SendDeviceControl(uint32 type,
									const void* payload, size_t payloadSize,
									bigtime_t* _latency);
			status_t			_Doorbell(uint64 message);

	static	void				_HandleMessage(void* cookie, uint32 endpoint,
									uint64 message);
			void				_PollChannels();
			void				_PollEvents();
			void				_PollFwLog();
			void				_PollStats();
			void				_PollKTrace();
			void				_SamplePower();

			// work submission (agx_render.cpp)
			status_t			_Replay(apple_agx_replay& replay);
			status_t			_Allocate(GpuHeap& heap, size_t size,
									GpuObject& object,
									size_t alignment = 0x80);
			void				_Free(GpuObject& object);
			status_t			_ChannelSend(TxChannel& channel,
									const void* message, size_t size);
			status_t			_FlushFirmwareCache(uint64 context,
									const GpuContextData* data);
			uint32				_LiveObjects();
			status_t			_InitEvents();
			int32				_GetEventSlot();
			void				_PutEventSlot(int32 slot);
			uint32				_Stamp(int32 slot);
			status_t			_CreateVm(AgxVm& vm, uint64 kernelStart,
									uint64 kernelEnd);
			status_t			_BindVm(AgxVm& vm);
			void				_DestroyVm(AgxVm& vm);
			status_t			_MapUserBuffers(AgxVm& vm,
									const apple_agx_replay& replay);
			status_t			_CreateWorkQueue(AgxRenderQueue& queue,
									AgxWorkQueue& wq, uint32 pipeType,
									uint32 priority);
			void				_DestroyWorkQueue(AgxWorkQueue& wq);
			status_t			_CreateTilerBuffer(AgxVm& vm,
									AgxTilerBuffer& buffer);
			status_t			_EnsureTvbBlocks(AgxVm& vm,
									AgxTilerBuffer& buffer, uint32 count);
			void				_DestroyTilerBuffer(AgxVm& vm,
									AgxTilerBuffer& buffer);
			status_t			_CreateRenderQueue(AgxRenderQueue& queue,
									AgxVm& vm, uint64 uscExecBase);
			void				_DestroyRenderQueue(AgxRenderQueue& queue);
			status_t			_SubmitRender(AgxRenderQueue& queue,
									const drm_asahi_cmd_render& cmd,
									const drm_asahi_attachment* vertexAttachments,
									uint32 vertexAttachmentCount,
									const drm_asahi_attachment* fragmentAttachments,
									uint32 fragmentAttachmentCount,
									AgxRenderJob& job, bool submit);
			status_t			_WaitRender(AgxRenderQueue& queue,
									AgxRenderJob& job, bigtime_t timeout);
			void				_FinishRender(AgxRenderJob& job);
			void				_HandleFault();
			size_t				_DumpJob(const AgxRenderJob& job,
									const AgxRenderQueue& queue, uint8* out,
									size_t size);

			int					fNode;
			mutex				fLock;
			thread_id			fThread;
			volatile bool		fQuit;

			// settings
			bool				fStartFirmware;
			bool				fTrace;
			bool				fIdleTimestamp;
			bool				fCrashTest;

			// what the probe found
			phys_addr_t			fASC;
			phys_addr_t			fSGX;
			phys_addr_t			fMailbox;
			int32				fMailboxVector;
			phys_addr_t			fRegions[6];
			size_t				fRegionSizes[6];
			uint32				fBlobSizes[3];
			uint8*				fM1n1Blobs[3];
			uint32				fFirmware[3];
			GpuId				fId;
			PowerConfig			fPower;
			uint32				fCPUControlFound;
			char				fProbeResult[160];
			char				fReservedResult[512];
			char				fBlobResult[512];

			// the firmware
			KernelUatMemory		fUatMemory;
			UatPageTable*		fKernelTable;
			UatPageTable*		fLowerTable;
			area_id				fHandoffArea;
			Handoff*			fHandoff;
			area_id				fTTBSArea;
			TTBSlot*			fTTBS;
			area_id				fMarkerArea;
			GpuHeap				fPrivate;
			GpuHeap				fShared;
			GpuHeap				fSharedRO;
			GpuHeap				fGpu;
			GpuHeap				fGpuRO;
			GpuRTKitMemory		fRTKitMemory;
			AppleRTKit			fRTKit;
			bool				fRTKitUp;
			area_id				fBufferManagerArea;
			uint64				fNextMMIO;

			InitData*			fInitData;
			uint64				fInitDataGpu;
			RuntimePointers*	fRuntimePointers;
			HwDataA*			fHwDataA;
			HwDataB*			fHwDataB;
			Globals*			fGlobals;
			FwStatus*			fFwStatus;

			TxChannel			fDeviceControl;
			TxChannel			fFwCtl;
			TxChannel			fPipes[3][kPipes];
			RxChannel			fEvents;
			RxChannel			fFwLog;
			RxChannel			fKTrace;
			RxChannel			fStats;
			RawFwLogPayloadMsg*	fFwLogPayload;
			uint64				fFwLogPayloadGpu;

			// what happened
			enum {
				STATE_OFF = 0,
				STATE_PROBED,
				STATE_HANDOFF,
				STATE_INITIALIZED,
				STATE_FAILED,
				STATE_CRASHED,
			}					fState;
			char				fFailure[160];
			bigtime_t			fStartTime;
			bigtime_t			fHandoffTime;
			bigtime_t			fRTKitTime;
			bigtime_t			fInitializedTime;
			uint32				fDeviceControlSent;
			uint32				fDeviceControlTaken;
			bigtime_t			fDeviceControlLatency[4];
			uint32				fRxDoorbells;
			uint32				fUnknownMessages;
			uint32				fLogMessages[AGX_FWLOG_LEVELS];
			uint32				fLogErrors;
			uint32				fStatsMessages[16];
			uint32				fEventMessages[16];
			uint32				fKTraceMessages;
			uint32				fKicks;
			bigtime_t			fLastPowerOn;
			bigtime_t			fLastPowerOff;
			bool				fPoweredOn;
			uint32				fPowerOnAfterKick;
			bigtime_t			fLastKick;
			uint32				fLastPwrStatus;
			uint32				fPwrStatusChanges;
			uint32				fLastGpuIdle;
			uint32				fGpuIdleChanges;
			uint32				fCrashes;

			// work submission
			GpuObject			fStamps;		// uint32[128], shared
			GpuObject			fFwStamps;		// uint32[128], private
			uint32				fEventSlotsUsed[AGX_NUM_EVENTS / 32];
			uint32				fBufferSlotsUsed[4];
			uint32				fVmSlotsUsed[2];
			uint32				fNextQueueId;
			uint64				fStatsVtxGpu;
			uint64				fStatsFragGpu;
			volatile uint32		fFaults;
			uint64				fLastFaultInfo;
			uint32				fEventFlags;
			area_id				fSGXFaultArea;
			volatile uint64*	fSGXFaultInfo;
			bool				fReplayBusy;
};


}	// namespace agx


#endif	// AGX_DRIVER_H
