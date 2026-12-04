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
#include "agx_memory.h"
#include "agx_sync.h"

#include <stdlib.h>
#include <string.h>

#include <condition_variable.h>
#include <sys/stat.h>
#include <util/AVLTree.h>

#include <graphics/apple_agx/apple_agx.h>
#include <graphics/apple_agx/asahi_drm.h>
#include <graphics/apple_agx/apple_agx_haiku.h>

struct selectsync;

#define APPLE_AGX_DRIVER_MODULE_NAME	"drivers/graphics/apple_agx/driver_v1"
#define APPLE_AGX_DEVICE_MODULE_NAME	"drivers/graphics/apple_agx/device_v1"

static_assert(sizeof(struct drm_asahi_cmd_header) == 8, "cmd_header");
static_assert(sizeof(struct drm_asahi_attachment) == 24, "attachment");
static_assert(sizeof(struct drm_asahi_cmd_render) == 240, "cmd_render");
static_assert(sizeof(struct drm_asahi_params_global) == 592, "params");
static_assert(sizeof(struct drm_asahi_gem_bind_op) == 32, "bind_op");
static_assert(sizeof(struct drm_asahi_submit) == 40, "submit");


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
static const uint64 kIovaTimestamps = 0xffffffae10000000ULL;	// gpu.rs:
static const uint64 kIovaTimestampsEnd = 0xffffffae14000000ULL;	// user ones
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
#define AGX_TVB_MAX_BLOCKS		256		// what this driver grows to (32 MiB)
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
	uint32		event_value;	// the stamp of the last item submitted
	uint64		event_seq;
	uint32		freed_wptr;		// the ring up to here is done (cpu_freeptr)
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
	uint32		tvb_grows;
	uint32		id;
	uint64		usc_exec_base;
	GpuObject	notifier_list;	// NotifierList, shared
	GpuObject	threshold;		// uint64, shared
	GpuObject	notifier;		// Notifier, private
	GpuObject	context;		// GpuContextData, shared
	AgxTilerBuffer buffer;
	AgxWorkQueue vtx;
	AgxWorkQueue frag;
	AgxWorkQueue comp;
	uint64		counter;		// V13_0B4's command counter
};

#define AGX_MAX_JOB_OBJECTS		20

/*!	A barrier: the work item that follows waits until the stamp of an
	event slot has reached a value (queue/mod.rs, explicit barriers).
*/
struct AgxWait {
	uint32		slot;
	uint64		fw_stamp;
	uint32		value;
};

//!	One render in flight: its objects, freed once its stamps are reached.
struct AgxRenderJob {
	GpuObject	objects[AGX_MAX_JOB_OBJECTS];
	uint32		object_count;
	uint32		vtx_value;		// the stamps that mean "done"
	uint32		frag_value;
	uint32		vtx_wptr;		// where the work queues' rings are after it
	uint32		frag_wptr;
	bool		compute;		// a compute command: comp_* only
	uint32		comp_value;
	uint32		comp_wptr;
	GpuObject	run_vertex;		// for a dump
	GpuObject	run_fragment;
	GpuObject	vtx_sequence;
	GpuObject	frag_sequence;
	GpuObject	scene;
	GpuObject	barrier;
	GpuObject	init_buffer;
	GpuObject	user_ts;		// what the firmware wrote for the user's time
								// stamps (RenderTimestamps, JobTimestamps)
	struct {
		struct AgxTimestampObject* object;	// referenced; NULL: none
		uint64	offset;
	}			user_ts_targets[4];	// render: vertex start, end, fragment
									// start, end; compute: start, end
};


//	#pragma mark - the interface for applications (agx_uapi.cpp)


/*!	A buffer object: 16 KiB aligned runs of memory (the GPU's pages are
	16 KiB, the CPU's 4 KiB: agx_memory.h), referenced by its handle and by
	every mapping into a VM.
*/
struct AgxBo {
	int32		refs;
	uint32		bound;			// its mappings in user VMs
	AgxMemory*	memory;			// NULL: the frame buffer
	phys_addr_t	physical;		// the frame buffer's
	uint64		size;
	uint32		flags;			// DRM_ASAHI_GEM_*
	uint32		vm_id;			// DRM_ASAHI_GEM_VM_PRIVATE: its VM
	bool		frame_buffer;	// the boot frame buffer: no area, never freed
	bool		shared;			// exported or imported (ABI 3): in the VMs of
								// several files (agx_sync.h, buffer_release())
	uint64		id;				// a shared one's, for fstat() of its fds
	AgxResv		resv;			// a shared one's implicit sync (dma_resv)
};

/*!	A buffer's range bound as a time stamp object (GEM_BIND_OBJECT): the
	driver copies the user time stamps of the jobs that name it there.
*/
struct AgxTimestampObject {
	int32		refs;			// its handle and the jobs that name it
	AgxBo*		bo;				// referenced
	uint64		offset;
	uint64		size;
};

//!	A range of a user VM bound to (part of) a buffer.
struct AgxMapping {
	AVLTreeNode	tree_node;
	uint64		gpu;
	uint64		size;
	AgxBo*		bo;
	uint64		offset;			// into the buffer
	uint64		prot;
	bool		single_page;	// the page at offset, repeated
};

/*!	A user VM's mappings by address: they never overlap, so a bind finds the
	ones its range cuts in O(log n). (A list made every bind walk all of
	them: honeykrisp's sparse buffers are thousands of mappings, a scratch
	page over everything not bound, split by every bound block.)
*/
struct AgxMappingTreeDefinition {
	typedef uint64		Key;
	typedef AgxMapping	Value;

	AVLTreeNode* GetAVLTreeNode(Value* value) const
		{ return &value->tree_node; }
	Value* GetValue(AVLTreeNode* node) const
		{ return (Value*)((uint8*)node - offsetof(AgxMapping, tree_node)); }
	int Compare(const Key& a, const Value* b) const
		{ return a < b->gpu ? -1 : (a > b->gpu ? 1 : 0); }
	int Compare(const Value* a, const Value* b) const
		{ return Compare(a->gpu, b); }
};

typedef AVLTree<AgxMappingTreeDefinition> AgxMappingTree;

struct AgxUserVm {
	AgxVm		vm;
	uint32		id;
	uint64		kernel_start;
	uint64		kernel_end;
	AgxMappingTree mappings;
	int32		queues;			// queues on it
	bool		destroyed;		// its handle is gone
};

//!	One submission: its renders' objects and the stamps that end it.
struct AgxJob {
	AgxJob*		next;
	uint64		seq;			// of its file
	AgxFence*	fence;
	AgxRenderJob* renders;		// and compute commands
	uint32		render_count;	// of both
	uint32		renders_only;	// render commands
	uint32		vtx_value;		// the last command's stamps per queue
	uint32		frag_value;
	uint32		comp_value;
	uint32		vtx_wptr;
	uint32		frag_wptr;
	uint32		comp_wptr;
	bool		has_render;
	bool		has_compute;
	bigtime_t	submitted;
};

struct AgxUserQueue {
	uint32		id;
	AgxUserVm*	vm;
	AgxRenderQueue* rq;
	AgxJob*		head;			// in submission order
	AgxJob*		tail;
	uint32		in_flight;
	status_t	lost;			// B_OK, or why its work is refused: a GPU
								// fault or timeout it caused
	bool		used;			// the firmware has had work of it
	uint64		fence_context;	// its jobs' fences' (agx_sync.h)
};

/*!	A buffer's memory, freed once the jobs that might use it are done; or
	a shared buffer's reference, let go of then (agx_sync.h,
	buffer_release()).
*/
struct AgxDeferredFree {
	AgxDeferredFree* next;
	AgxMemory*	memory;
	AgxBo*		bo;				// a reference instead of memory
	uint64		size;
	uint64		before_seq;		// jobs of the file before this one
};

/*!	A file descriptor the driver made (ABI 3, agx_share.cpp): a buffer
	(dma-buf), a sync object or a sync file (a fence), referenced. It is
	one of the team's file descriptors like any other: dup(), fork() and a
	unix socket's SCM_RIGHTS hand it on, and only a team that has it can
	import what it stands for.
*/
enum {
	AGX_OBJECT_BUFFER = 1,
	AGX_OBJECT_SYNCOBJ,
	AGX_OBJECT_SYNC_FILE,
};

struct AgxSelector {
	AgxSelector*	next;
	struct selectsync* sync;
	uint8			event;
};

struct AgxObjectFd {
	class AppleAGX*	agx;
	uint32			kind;
	AgxBo*			bo;
	AgxSyncobj*		syncobj;
	AgxFence*		fence;		// a sync file's (NULL: signaled)
	AgxSelector*	selectors;	// select() and poll() waiting for it
	AgxObjectFd*	next_watched;	// in AppleAGX::fWatched while it has some
	bool			watched;
};

//!	One open of the device: what a client made.
struct AgxFile {
	AgxFile*	next;
	uint32		id;
	team_id		team;
	AgxBo**		bos;
	uint32		bo_count;
	AgxSyncobj** syncobjs;
	uint32		syncobj_count;
	AgxUserVm**	vms;
	uint32		vm_count;
	AgxUserQueue** queues;
	uint32		queue_count;
	AgxTimestampObject** objects;	// GEM_BIND_OBJECT's (time stamps)
	uint32		object_count;
	uint64		next_seq;
	AgxDeferredFree* deferred;
	bool		closing;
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


//	#pragma mark - handles (agx_uapi.cpp, agx_share.cpp)


#define MAX_HANDLES				65536


template<typename T> static inline uint32
add_handle(T**& table, uint32& count, T* object)
{
	for (uint32 i = 0; i < count; i++) {
		if (table[i] == NULL) {
			table[i] = object;
			return i + 1;
		}
	}
	if (count == MAX_HANDLES)
		return 0;
	uint32 newCount = count == 0 ? 64 : min_c(count * 2, (uint32)MAX_HANDLES);
	T** newTable = (T**)realloc(table, newCount * sizeof(T*));
	if (newTable == NULL)
		return 0;
	memset(newTable + count, 0, (newCount - count) * sizeof(T*));
	table = newTable;
	newTable[count] = object;
	uint32 handle = count + 1;
	count = newCount;
	return handle;
}


template<typename T> static inline T*
lookup_handle(T** table, uint32 count, uint32 handle)
{
	if (handle == 0 || handle > count)
		return NULL;
	return table[handle - 1];
}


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

			// the interface for applications (agx_uapi.cpp)
			status_t			OpenFile(AgxFile** _file);
			void				CloseFile(AgxFile* file);
			status_t			FileControl(AgxFile* file, uint32 op,
									void* buffer, size_t length);

			// object file descriptors (agx_share.cpp)
			void				ObjectFdFree(AgxObjectFd* object);
			status_t			ObjectFdControl(AgxObjectFd* object,
									uint32 op, void* buffer, size_t length);
			off_t				ObjectFdSeek(AgxObjectFd* object, off_t pos,
									int seekType);
			status_t			ObjectFdStat(AgxObjectFd* object,
									struct stat* stat);
			status_t			ObjectFdSelect(AgxObjectFd* object,
									uint8 event, struct selectsync* sync);
			status_t			ObjectFdDeselect(AgxObjectFd* object,
									uint8 event, struct selectsync* sync);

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
									AgxRenderJob& job, bool submit,
									const AgxWait* waits = NULL,
									uint32 waitCount = 0,
									uint64 crashItem = 0,
									uint32 userTimestamps = 0);
			status_t			_SubmitCompute(AgxRenderQueue& queue,
									const drm_asahi_cmd_compute& cmd,
									const drm_asahi_attachment* attachments,
									uint32 attachmentCount, AgxRenderJob& job,
									const AgxWait* waits, uint32 waitCount,
									uint32 userTimestamps = 0);
			bool				_StampReached(const AgxWorkQueue& wq,
									uint32 value);
			uint32				_RingFree(const AgxWorkQueue& wq);
			bool				_RenderDone(const AgxRenderQueue& queue,
									uint32 vtxValue, uint32 fragValue);
			void				_RetireRender(AgxRenderQueue& queue,
									uint32 vtxWptr, uint32 fragWptr);
			bool				_AutoGrowTvb(AgxVm& vm,
									AgxTilerBuffer& buffer);
			void				_GrowTvbNow(uint32 vmSlot, uint32 bufferSlot,
									uint32 counter);
			status_t			_WaitRender(AgxRenderQueue& queue,
									AgxRenderJob& job, bigtime_t timeout);
			void				_FinishRender(AgxRenderJob& job);
			void				_FinishUserTimestamps(AgxFile* file,
										AgxRenderJob& job, bool copy);
			void				_PutTimestampObject(AgxFile* file,
										AgxTimestampObject* object);
			status_t			_ResolveTimestamps(AgxFile* file,
										const drm_asahi_timestamp* const* stamps,
										uint32 count,
										AgxTimestampObject** targets,
										uint64* offsets, uint32& _mask);
			void				_HandleFault(int32 culpritSlot, bool timeout);
			uint32				_MarkPendingEvents(int32 culpritSlot,
										int32 faultVmSlot, status_t error);
			bool				_FindEventOwner(uint32 slot, AgxFile*& _file,
										AgxUserQueue*& _queue,
										AgxWorkQueue*& _wq);
			void				_LoseQueue(AgxFile* file, AgxUserQueue* queue,
										status_t error);
			void				_DeviceLost(const char* reason);
			status_t			_FileLoss(AgxFile* file);
			void				_CheckProgress();
			bool				_FindStalledWork(AgxFile*& _file,
									AgxUserQueue*& _queue,
									AgxWorkQueue*& _wq, AgxJob*& _job);
			void				_DescribeStall(char* reason,
									size_t reasonSize);
			bool				_RenotifyStall();
			size_t				_DumpJob(const AgxRenderJob& job,
									const AgxRenderQueue& queue, uint8* out,
									size_t size);

			// the interface for applications (agx_uapi.cpp)
			status_t			_Dispatch(AgxFile* file, uint32 nr,
									void* data);
			void				_RetireJobs();
			void				_FailAllJobs(status_t error);
			void				_FreeDeferred(AgxFile* file, bool all);
			uint64				_OldestJob(AgxFile* file);
			status_t			_WaitForChange(bigtime_t deadline);
			void				_ReleaseBo(AgxFile* file, AgxBo* bo);
			status_t			_UnbindRange(AgxFile* file, AgxUserVm* vm,
									uint64 start, uint64 size);
			status_t			_BindRange(AgxFile* file, AgxUserVm* vm,
									const drm_asahi_gem_bind_op& op);
			void				_DropBoMappings(AgxFile* file, AgxBo* bo);
			status_t			_MapBo(AgxUserVm* vm, uint64 address,
										AgxBo* bo, uint64 offset, uint64 size,
										uint64 prot);
			void				_PutUserVm(AgxFile* file, AgxUserVm* vm);
			status_t			_WaitQueueIdle(AgxUserQueue* queue,
									bigtime_t timeout);
			void				_DestroyUserQueue(AgxFile* file,
									AgxUserQueue* queue);
			status_t			_Submit(AgxFile* file,
									drm_asahi_submit& submit);
			void				_RefuseSubmission(AgxFile* file,
									const drm_asahi_sync* syncs,
									uint32 inCount, uint32 count,
									status_t error);
			status_t			_SyncobjWait(AgxFile* file,
									const uint32* handles,
									const uint64* points, uint32 count,
									uint32 flags, bigtime_t deadline,
									uint32* _first);
			status_t			_GetParams(drm_asahi_get_params& args);

			// object file descriptors (agx_share.cpp)
			status_t			_ObjectRequest(AgxFile* file, uint32 nr,
										void* data, void* user);
			AgxObjectFd*		_NewObject(uint32 kind);
			status_t			_PublishObject(AgxObjectFd* object,
										int flags, int32* userFd,
										int32& _fd);
			void				_PutObject(AgxObjectFd* object);
			status_t			_ShareBo(AgxFile* file, AgxBo* bo);
			uint32				_FindBoHandle(AgxFile* file, AgxBo* bo);
			status_t			_SyncFileRequest(AgxObjectFd* object,
										uint32 nr, void* user,
										size_t length);
			status_t			_BufferFdRequest(AgxObjectFd* object,
										uint32 nr, void* user,
										size_t length);
			bool				_ObjectReady(AgxObjectFd* object,
										uint8 event);
			void				_NotifySelectors();
			void				_SignalChanged();

			int					fNode;
			mutex				fLock;
			thread_id			fThread;
			volatile bool		fQuit;

			// settings
			bool				fStartFirmware;
			bool				fTrace;
			bool				fIdleTimestamp;
			bool				fCrashTest;
			uint32				fFaultControl;	// Globals.fault_control
			bool				fLabFaults;		// agx_tool inject allowed
			bigtime_t			fWatchdog;		// no progress for this long
												// with jobs in flight: lost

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
			GpuHeap				fTimestamps;	// user time stamps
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
			uint64				fStatsCompGpu;
			volatile uint32		fFaults;
			uint64				fLastFaultInfo;
			uint32				fEventFlags;
			area_id				fSGXFaultArea;
			volatile uint64*	fSGXFaultInfo;
			bool				fReplayBusy;

			// the interface for applications
			AgxFile*			fFiles;
			uint32				fNextFileId;
			ConditionVariable	fChanged;		// a fence signaled, a sync
												// object changed
			uint64				fJobsSubmitted;
			uint64				fJobsCompleted;
			uint32				fJobsInFlight;
			uint32				fTvbGrows;
			uint32				fTimestampsWritten;
			uint64				fBindOps;		// VM_BIND's binds and unbinds
			bigtime_t			fBindTime;
			uint32				fRetiredSinceFlush;
			struct {
				uint32			vm_slot;
				uint32			buffer_slot;
				uint32			counter;
			}					fPendingGrows[8];
			uint32				fPendingGrowCount;

			// shared buffers and sync objects (ABI 3, agx_share.cpp)
			AgxObjectFd*		fWatched;		// selected, not ready yet
			uint32				fObjectFds;		// alive
			uint32				fSharedBos;		// alive
			uint64				fNextFenceContext;
			uint64				fNextBoId;

			// failures, and the lab's deliberate ones (agx_tool inject,
			// the "inject_*" settings)
			uint32				fTimeouts;
			uint32				fLostQueues;
			uint32				fRefusedSubmissions;
			bigtime_t			fLastProgress;	// a job retired (or the first
												// went out)
			bigtime_t			fStallSeen;		// fLastProgress of the stall
												// the watchdog looked at
			uint32				fStalls;		// first looks at a stall
			uint32				fRenotifies;	// work queues announced again
			uint32				fHaltsWithoutEvent;
			uint32				fInjectKind;	// APPLE_AGX_INJECT_*, armed
			uint64				fInjectAtJob;	// at this submission or later
			team_id				fInjectTeam;	// of this team only (-1: any)
			uint32				fInjected;
			uint64				fInjectAfter[2];	// the settings': a timeout,
												// a crash at the n-th job
};


}	// namespace agx


#endif	// AGX_DRIVER_H
