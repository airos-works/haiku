/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Work submission for the M1's GPU (milestones 2 and 3 of the lab's plan,
 * state/agx-gpu-plan.md): event slots and stamps, a user VM in a TTB slot,
 * work queues, the tiler heap (grown from its statistics), the vertex and
 * fragment commands of a render and the compute command, with the explicit
 * barriers between them. Mesa drives it through the asahi UAPI
 * (agx_uapi.cpp); a kernel test too (APPLE_AGX_REPLAY): it replays a render
 * command Mesa built on Linux on this Mac (agx_tool replay, a capture of
 * tools/apple-silicon/agx-capture) in a VM of its own and gives back what
 * the GPU wrote.
 *
 * The firmware commands are built as the Asahi Linux driver builds them
 * for a G13 with firmware 13.5 (queue/render.rs, queue/compute.rs,
 * workqueue.rs, buffer.rs, event.rs, mmu.rs, gpu.rs of
 * github.com/AsahiLinux/linux commit
 * 201be96df565, "GPL-2.0-only OR MIT", used under the MIT license;
 * Copyright The Asahi Linux Contributors; the notice is in agx_fw_13_5.h),
 * the render's checked byte for byte against what that driver sent for the
 * same render (m1n1's hypervisor tracer over Fedora on this Mac, LAB.md
 * "The GPU"); the compute command's structures checked against m1n1's
 * model's offsets (agx_fw_13_5.h), and the pixels of renders that need it
 * against Fedora's.
 */


#include "agx_driver.h"

#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>
#include <kernel.h>
#include <util/AutoLock.h>
#include <vm/vm.h>


#define TRACE_ALWAYS(x...)	dprintf("apple_agx: " x)


namespace agx {


// gpu.rs: a pipe's doorbell is its type | its priority << 2
static const uint64 kDoorbellPipe = 0;

// buffer.rs: the largest heap macOS uses on a 16 GB Mac
static const uint64 kTvbMaxSize = 862322688;

// microseq.rs
static const uint32 kOpWaitForIdle = 0x01;
static const uint32 kOpRetireStamp = 0x18 | 0x40000000;
static const uint32 kOpStartVertex = 0x22;
static const uint32 kOpFinalizeVertex = 0x23;
static const uint32 kOpStartFragment = 0x24;
static const uint32 kOpFinalizeFragment = 0x25;
static const uint32 kOpTimestamp = 0x19;
static const uint32 kOpStartCompute = 0x29;
static const uint32 kOpFinalizeCompute = 0x2a;
static const uint32 kPipeVertexBit = 1 << 0;
static const uint32 kPipeFragmentBit = 1 << 8;
static const uint32 kPipeComputeBit = 1 << 15;

// hw/t8103.rs
static const uint32 kComputePreempt1Size = 0x7f80;

// workqueue.rs, CommandType
static const uint32 kCommandRunVertex = 0;
static const uint32 kCommandRunFragment = 1;
static const uint32 kCommandRunCompute = 3;
static const uint32 kCommandBarrier = 4;
static const uint32 kCommandInitBuffer = 6;

// workqueue.rs, PRIORITY
static const struct {
	uint32 a, b;
	uint64 c;
	uint32 d, e, f;
} kPriorities[4] = {
	{ 0, 0, 0xffffffffffff0000ULL, 1, 0, 1 },
	{ 1, 1, 0xffffffff00000000ULL, 0, 0, 0 },
	{ 2, 2, 0xffff000000000000ULL, 0, 0, 2 },
	{ 3, 3, 0x0000000000000000ULL, 0, 0, 3 },
};


template<typename T>
static inline T*
as(const GpuObject& object)
{
	return (T*)object.cpu;
}


static inline void
set(agx_u64& field, uint64 value)
{
	field.value = value;
}


static inline uint32
align_up(uint32 value, uint32 alignment)
{
	return (value + alignment - 1) / alignment * alignment;
}


//! event.rs, EventValue::delta(): >= 0 when \a a is at or after \a b
static inline int32
event_delta(uint32 a, uint32 b)
{
	return (int32)(a - b) >> 8;
}


static inline void
tlbi_asid(uint32 asid)
{
	// The UAT listens to the CPU's broadcast invalidations (mem.rs).
	uint64 value = (uint64)asid << 48;
	__asm__ __volatile__(
		".arch armv8.4-a\n"
		"dsb ishst\n"
		"tlbi aside1os, %0\n"
		"dsb sy\n"
		"isb\n" :: "r"(value) : "memory");
}


static uint32
fnv1a(const uint8* data, size_t size)
{
	uint32 hash = 0x811c9dc5;
	for (size_t i = 0; i < size; i++) {
		hash ^= data[i];
		hash *= 0x01000193;
	}
	return hash;
}


/*!	microseq.rs, Timestamp: the firmware writes the time into the
	command's user time stamp pointers (\a start: the start's, before the
	wait for the pipe; else the end's, after it). The offsets are those of
	the command's (\a run) fields.
*/
static size_t
add_timestamp_op(uint8* ops, size_t offset, bool start, uint64 run,
	size_t commandTime, size_t pointers, size_t userPointers, size_t unkTs,
	uint64 workQueue)
{
	TimestampOp& op = *(TimestampOp*)(ops + offset);
	op.header = kOpTimestamp | (start ? 1u << 31 : 0);
	set(op.command_time, run + commandTime);
	set(op.ts_pointers, run + pointers);
	set(op.update_ts, run + pointers + (start
		? offsetof(TimestampPointers, start_addr)
		: offsetof(TimestampPointers, end_addr)));
	set(op.work_queue, workQueue);
	set(op.user_ts_pointers, run + userPointers);
	set(op.unk_ts, run + unkTs);
	op.uuid = 0;
	op.unk_30_padding = 0;
	return offset + sizeof(TimestampOp);
}

#define TIMESTAMP_OP(ops, offset, start, type, run, workQueue) \
	add_timestamp_op(ops, offset, start, run, offsetof(type, command_time), \
		offsetof(type, timestamp_pointers), \
		offsetof(type, user_timestamp_pointers), offsetof(type, unk_ts), \
		workQueue)


//	#pragma mark - objects


status_t
AppleAGX::_Allocate(GpuHeap& heap, size_t size, GpuObject& object,
	size_t alignment)
{
	void* address;
	uint64 gpu;
	status_t status = heap.Allocate(size, &address, &gpu, alignment);
	if (status != B_OK) {
		TRACE_ALWAYS("%s heap: no %#" B_PRIxSIZE " bytes: %s\n", heap.Name(),
			size, strerror(status));
		memset(&object, 0, sizeof(object));
		return status;
	}
	object.cpu = address;
	object.gpu = gpu;
	object.size = size;
	object.heap = &heap;
	return B_OK;
}


void
AppleAGX::_Free(GpuObject& object)
{
	if (object.heap != NULL)
		object.heap->Free(object.gpu, object.size);
	memset(&object, 0, sizeof(object));
}


uint32
AppleAGX::_LiveObjects()
{
	return fPrivate.Objects() + fGpuRO.Objects() + fShared.Objects()
		+ fSharedRO.Objects() + fGpu.Objects() + fTimestamps.Objects();
}


status_t
AppleAGX::_ChannelSend(TxChannel& channel, const void* message, size_t size)
{
	uint32 next = (channel.wptr + 1) % channel.count;
	if (next == load(channel.read_ptr))
		return B_BUSY;
	uint8* slot = channel.ring + channel.wptr * channel.message_size;
	memset(slot, 0, channel.message_size);
	memcpy(slot, message, min_c(size, (size_t)channel.message_size));
	memory_sync();
	store(channel.write_ptr, next);
	channel.wptr = next;
	return B_OK;
}


/*!	gpu.rs, flush_fw_cache() (no context) and invalidate_context(): the
	firmware flushes its data cache either way, after which what was freed
	in the heaps it caches may be handed out again.
*/
status_t
AppleAGX::_FlushFirmwareCache(uint64 context, const GpuContextData* data)
{
	if (fState == STATE_CRASHED) {
		// a lost GPU: no firmware caches anything any more, and what it
		// may still have used (the queues it had work of) is not freed
		fPrivate.CollectGarbage();
		fGpuRO.CollectGarbage();
		return B_OK;
	}
	DeviceControlDestroyContext message = {};
	if (data != NULL) {
		message.ctx_23 = data->unk_23;
		message.ctx_0 = data->unk_0;
		message.ctx_1 = data->unk_1;
		message.ctx_4 = data->unk_4;
		set(message.gpu_context, context);
	} else {
		message.ctx_0 = 0xff;
		message.ctx_1 = 0xff;
	}
	bigtime_t latency;
	status_t status = _SendDeviceControl(AGX_DC_DESTROY_CONTEXT, &message,
		sizeof(message), &latency);
	if (status != B_OK) {
		TRACE_ALWAYS("firmware cache flush: %s\n", strerror(status));
		return status;
	}
	fPrivate.CollectGarbage();
	fGpuRO.CollectGarbage();
	return B_OK;
}


//	#pragma mark - events


status_t
AppleAGX::_InitEvents()
{
	if (fStamps.cpu != NULL)
		return B_OK;
	status_t status = _Allocate(fShared, AGX_NUM_EVENTS * sizeof(uint32),
		fStamps);
	if (status == B_OK) {
		status = _Allocate(fPrivate, AGX_NUM_EVENTS * sizeof(uint32),
			fFwStamps);
	}
	if (status != B_OK)
		return status;
	// event.rs: a slot's stamp starts at its number in the top byte
	uint32* stamps = as<uint32>(fStamps);
	for (uint32 slot = 0; slot < AGX_NUM_EVENTS; slot++)
		store(&stamps[slot], slot << 24);
	memory_sync();
	return B_OK;
}


int32
AppleAGX::_GetEventSlot()
{
	for (uint32 slot = 0; slot < AGX_NUM_EVENTS; slot++) {
		if ((fEventSlotsUsed[slot / 32] & (1u << (slot % 32))) == 0) {
			fEventSlotsUsed[slot / 32] |= 1u << (slot % 32);
			return slot;
		}
	}
	return -1;
}


void
AppleAGX::_PutEventSlot(int32 slot)
{
	if (slot >= 0 && slot < AGX_NUM_EVENTS)
		fEventSlotsUsed[slot / 32] &= ~(1u << (slot % 32));
}


uint32
AppleAGX::_Stamp(int32 slot)
{
	return load(&as<uint32>(fStamps)[slot]);
}


//	#pragma mark - user VM


status_t
AppleAGX::_CreateVm(AgxVm& vm, uint64 kernelStart, uint64 kernelEnd)
{
	vm.table = NULL;
	vm.slot = -1;
	vm.dummy_area = -1;
	vm.buffer_count = 0;
	vm.mapping_count = 0;

	// mmu.rs: the VM's own range, then file.rs vm_create(): aligned to
	// the tiler heap's pages, its lower half GPU-shared, its upper half
	// GPU- and firmware-private
	kernelStart = ROUNDUP(kernelStart, (uint64)AGX_TVB_PAGE_SIZE);
	kernelEnd = ROUNDDOWN(kernelEnd, (uint64)AGX_TVB_PAGE_SIZE);
	if (kernelStart < AGX_UAT_PAGE_SIZE || kernelEnd > AGX_IOVA_UNK_PAGE
		|| kernelEnd <= kernelStart
		|| kernelEnd - kernelStart < 64ULL * 1024 * 1024)
		return B_BAD_VALUE;
	uint64 half = ROUNDDOWN((kernelEnd - kernelStart) / 2,
		(uint64)AGX_TVB_PAGE_SIZE);

	phys_addr_t ttb;
	status_t status = fUatMemory.AllocateTable(&ttb);
	if (status != B_OK)
		return status;
	vm.table = new(std::nothrow) UatPageTable(fUatMemory, ttb, true,
		AGX_UAT_PAGE_SIZE, AGX_IOVA_USER_TOP, AGX_T8103_UAT_OAS);
	if (vm.table == NULL) {
		fUatMemory.FreeTable(ttb);
		return B_NO_MEMORY;
	}
	vm.ualloc.Init("user shared", vm.table, kernelStart, kernelStart + half,
		AGX_PROT_GPU_SHARED_RW, 2 * 1024 * 1024, AGX_TVB_PAGE_SIZE, false);
	vm.ualloc_priv.Init("user private", vm.table, kernelStart + half,
		kernelEnd, AGX_PROT_GPU_FW_PRIV_RW, 512 * 1024, AGX_TVB_PAGE_SIZE,
		false);

	// file.rs: a zeroed page at the top of the user range
	void* address;
	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.alignment = AGX_UAT_PAGE_SIZE;
	vm.dummy_area = create_area_etc(B_SYSTEM_TEAM, "apple_agx dummy page",
		AGX_UAT_PAGE_SIZE, B_CONTIGUOUS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0, 0, &virtualRestrictions,
		&physicalRestrictions, &address);
	if (vm.dummy_area < 0)
		return vm.dummy_area;
	memset(address, 0, AGX_UAT_PAGE_SIZE);
	physical_entry entry;
	status = get_memory_map(address, B_PAGE_SIZE, &entry, 1);
	if (status == B_OK) {
		status = vm.table->Map(AGX_IOVA_UNK_PAGE, entry.address,
			AGX_UAT_PAGE_SIZE, AGX_PROT_GPU_SHARED_RW);
	}
	return status;
}


/*!	mmu.rs, Uat::bind(): a TTB slot for the VM (1 to 63), written under the
	handoff lock, and the slot's ASID invalidated in the TLBs.
*/
status_t
AppleAGX::_BindVm(AgxVm& vm)
{
	if (vm.slot >= 0)
		return B_OK;
	int32 slot = -1;
	for (uint32 i = 1; i < AGX_UAT_NUM_CONTEXTS; i++) {
		if ((fVmSlotsUsed[i / 32] & (1u << (i % 32))) == 0) {
			slot = i;
			break;
		}
	}
	if (slot < 0)
		return B_BUSY;
	if (!_HandoffLock())
		return B_TIMED_OUT;
	if (load(&fHandoff->cur_slot) == (uint32)slot) {
		TRACE_ALWAYS("VM bind to slot %" B_PRId32 ", which the firmware has "
			"as its current one\n", slot);
	}
	store(&fTTBS[slot].ttb0, vm.table->TTB() | AGX_TTBR_VALID
		| ((uint64)slot << AGX_TTBR_ASID_SHIFT));
	store(&fTTBS[slot].ttb1, (uint64)0);
	memory_sync();
	_HandoffUnlock();
	tlbi_asid(slot);
	fVmSlotsUsed[slot / 32] |= 1u << (slot % 32);
	vm.slot = slot;
	return B_OK;
}


status_t
AppleAGX::_MapUserBuffers(AgxVm& vm, const apple_agx_replay& replay)
{
	for (uint32 i = 0; i < replay.bo_count; i++) {
		apple_agx_replay_bo bo;
		if (user_memcpy(&bo, &replay.bos[i], sizeof(bo)) != B_OK)
			return B_BAD_ADDRESS;
		if (vm.buffer_count == AGX_MAX_USER_BUFFERS || bo.size == 0
			|| bo.size > 256ULL * 1024 * 1024)
			return B_BAD_VALUE;
		uint64 size = ROUNDUP(bo.size, AGX_UAT_PAGE_SIZE);
		void* address;
		virtual_address_restrictions virtualRestrictions = {};
		virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
		physical_address_restrictions physicalRestrictions = {};
		physicalRestrictions.alignment = AGX_UAT_PAGE_SIZE;
		area_id area = create_area_etc(B_SYSTEM_TEAM, "apple_agx buffer",
			size, B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0, 0,
			&virtualRestrictions, &physicalRestrictions, &address);
		if (area < 0)
			return area;
		memset(address, 0, size);
		if (bo.data != NULL
			&& user_memcpy(address, bo.data, bo.size) != B_OK) {
			delete_area(area);
			return B_BAD_ADDRESS;
		}
		physical_entry entry;
		status_t status = get_memory_map(address, B_PAGE_SIZE, &entry, 1);
		if (status != B_OK) {
			delete_area(area);
			return status;
		}
		vm.buffers[vm.buffer_count].handle = bo.handle;
		vm.buffers[vm.buffer_count].area = area;
		vm.buffers[vm.buffer_count].address = (uint8*)address;
		vm.buffers[vm.buffer_count].physical = entry.address;
		vm.buffers[vm.buffer_count].size = size;
		vm.buffer_count++;
	}

	for (uint32 i = 0; i < replay.bind_count; i++) {
		apple_agx_replay_bind bind;
		if (user_memcpy(&bind, &replay.binds[i], sizeof(bind)) != B_OK)
			return B_BAD_ADDRESS;
		uint32 b = 0;
		while (b < vm.buffer_count && vm.buffers[b].handle != bind.handle)
			b++;
		if (b == vm.buffer_count || vm.mapping_count == AGX_MAX_USER_MAPPINGS
			|| bind.offset + bind.range > vm.buffers[b].size)
			return B_BAD_VALUE;
		// file.rs: the bind's permissions
		uint64 prot;
		uint32 rw = bind.flags & (DRM_ASAHI_BIND_READ | DRM_ASAHI_BIND_WRITE);
		if (rw == (DRM_ASAHI_BIND_READ | DRM_ASAHI_BIND_WRITE))
			prot = AGX_PROT_GPU_SHARED_RW;
		else if (rw == DRM_ASAHI_BIND_READ)
			prot = AGX_PROT_GPU_SHARED_RO;
		else if (rw == DRM_ASAHI_BIND_WRITE)
			prot = AGX_PROT_GPU_SHARED_WO;
		else
			return B_BAD_VALUE;
		// nothing of the user's may reach into the driver's range
		if (bind.address + bind.range > replay.kernel_start
			&& bind.address < replay.kernel_end)
			return B_BAD_VALUE;
		status_t status = vm.table->Map(bind.address,
			vm.buffers[b].physical + bind.offset, bind.range, prot);
		if (status != B_OK) {
			TRACE_ALWAYS("replay: bind of %#" B_PRIx64 "+%#" B_PRIx64 ": %s\n",
				bind.address, bind.range, strerror(status));
			return status;
		}
		AgxUserMapping& mapping = vm.mappings[vm.mapping_count++];
		mapping.area = vm.buffers[b].area;
		mapping.gpu = bind.address;
		mapping.size = bind.range;
	}
	return B_OK;
}


void
AppleAGX::_DestroyVm(AgxVm& vm)
{
	if (vm.slot >= 0) {
		if (_HandoffLock()) {
			store(&fTTBS[vm.slot].ttb0, (uint64)0);
			store(&fTTBS[vm.slot].ttb1, (uint64)0);
			memory_sync();
			_HandoffUnlock();
		} else
			TRACE_ALWAYS("VM unbind: the handoff lock is held\n");
		tlbi_asid(vm.slot);
		fVmSlotsUsed[vm.slot / 32] &= ~(1u << (vm.slot % 32));
		vm.slot = -1;
	}
	if (vm.table != NULL) {
		for (uint32 i = 0; i < vm.mapping_count; i++)
			vm.table->Unmap(vm.mappings[i].gpu, vm.mappings[i].size);
		vm.mapping_count = 0;
		vm.ualloc.ReleaseAll();
		vm.ualloc_priv.ReleaseAll();
		vm.table->Unmap(AGX_IOVA_UNK_PAGE, AGX_UAT_PAGE_SIZE);
		delete vm.table;
		vm.table = NULL;
	}
	for (uint32 i = 0; i < vm.buffer_count; i++)
		delete_area(vm.buffers[i].area);
	vm.buffer_count = 0;
	if (vm.dummy_area >= 0) {
		delete_area(vm.dummy_area);
		vm.dummy_area = -1;
	}
}


//	#pragma mark - work queues, tiler heap, render queue


status_t
AppleAGX::_CreateWorkQueue(AgxRenderQueue& queue, AgxWorkQueue& wq,
	uint32 pipeType, uint32 priority)
{
	memset(&wq, 0, sizeof(wq));
	wq.size = AGX_WORK_QUEUE_SIZE;
	wq.pipe_type = pipeType;
	wq.priority = priority;
	wq.is_new = true;
	wq.event_slot = -1;

	status_t status = _Allocate(fPrivate, 0x2c18, wq.gpu_buf);
	if (status == B_OK)
		status = _Allocate(fShared, sizeof(RingState), wq.state);
	if (status == B_OK)
		status = _Allocate(fShared, wq.size * sizeof(uint64), wq.ring);
	if (status == B_OK)
		status = _Allocate(fPrivate, sizeof(QueueInfo), wq.info);
	if (status != B_OK)
		return status;
	as<RingState>(wq.state)->rb_size = wq.size;

	QueueInfo& info = *as<QueueInfo>(wq.info);
	set(info.state, wq.state.gpu);
	set(info.ring, wq.ring.gpu);
	set(info.notifier_list, queue.notifier_list.gpu);
	set(info.gpu_buf, wq.gpu_buf.gpu);
	info.event_id = -1;
	info.priority.p0 = kPriorities[priority].a;
	info.priority.p1 = kPriorities[priority].b;
	set(info.priority.p2, kPriorities[priority].c);
	info.priority.p3 = kPriorities[priority].d;
	info.priority.p4 = kPriorities[priority].e;
	info.priority.p5 = kPriorities[priority].f;
	if (pipeType == AGX_PIPE_COMPUTE) {
		// workqueue.rs: compute preemption off ("until we fix it")
		info.priority.p0 = 0;
		info.priority.p5 = 1;
	}
	info.unk_4c = -1;
	info.uuid = queue.id;
	info.unk_54 = -1;
	set(info.gpu_context, queue.context.gpu);

	// workqueue.rs takes an event slot with the first job and gives it
	// back when idle; one for the queue's lifetime does the same here
	wq.event_slot = _GetEventSlot();
	if (wq.event_slot < 0)
		return B_BUSY;
	wq.event_value = _Stamp(wq.event_slot);
	memory_sync();
	return B_OK;
}


void
AppleAGX::_DestroyWorkQueue(AgxWorkQueue& wq)
{
	_PutEventSlot(wq.event_slot);
	wq.event_slot = -1;
	_Free(wq.info);
	_Free(wq.ring);
	_Free(wq.state);
	_Free(wq.gpu_buf);
}


status_t
AppleAGX::_CreateTilerBuffer(AgxVm& vm, AgxTilerBuffer& buffer)
{
	memset(&buffer, 0, sizeof(buffer));
	buffer.slot = -1;
	uint32 maxBlocks = kTvbMaxSize / AGX_TVB_BLOCK_SIZE;
	uint32 maxBlocksNoMemless = kTvbMaxSize / 3 / AGX_TVB_BLOCK_SIZE;
	buffer.max_blocks = maxBlocks;
	buffer.max_pages = maxBlocks * 4;

	status_t status = _Allocate(fShared, sizeof(BufferBlockControl),
		buffer.block_ctl);
	if (status == B_OK)
		status = _Allocate(fShared, sizeof(BufferCounter), buffer.counter);
	if (status == B_OK) {
		status = _Allocate(vm.ualloc_priv, buffer.max_pages * sizeof(uint32),
			buffer.page_list);
	}
	if (status == B_OK) {
		status = _Allocate(vm.ualloc_priv, maxBlocks * 2 * sizeof(uint32),
			buffer.block_list);
	}
	if (status == B_OK)
		status = _Allocate(fPrivate, sizeof(BufferInfo), buffer.info);
	if (status == B_OK)
		status = _Allocate(fShared, 0x40, buffer.kernel_buffer);
	if (status == B_OK)
		status = _Allocate(fShared, sizeof(BufferStats), buffer.stats);
	if (status != B_OK)
		return status;

	BufferInfo& info = *as<BufferInfo>(buffer.info);
	info.cur_id = -1;
	set(info.page_list, buffer.page_list.gpu);
	info.page_list_size = 4 * buffer.max_pages;
	info.max_blocks = maxBlocks;
	set(info.block_list, buffer.block_list.gpu);
	set(info.block_ctl, buffer.block_ctl.gpu);
	info.block_size = AGX_TVB_BLOCK_SIZE;
	set(info.counter, buffer.counter.gpu);
	info.unk_80 = 1;
	info.max_pages = buffer.max_pages;
	info.max_pages_nomemless = maxBlocksNoMemless * 4;
	as<BufferStats>(buffer.stats)->reset = 1;

	for (uint32 slot = 0; slot < AGX_NUM_BUFFER_SLOTS; slot++) {
		if ((fBufferSlotsUsed[slot / 32] & (1u << (slot % 32))) == 0) {
			fBufferSlotsUsed[slot / 32] |= 1u << (slot % 32);
			buffer.slot = slot;
			break;
		}
	}
	if (buffer.slot < 0)
		return B_BUSY;
	memory_sync();
	return _EnsureTvbBlocks(vm, buffer, AGX_TVB_INITIAL_BLOCKS);
}


//!	buffer.rs, ensure_blocks()
status_t
AppleAGX::_EnsureTvbBlocks(AgxVm& vm, AgxTilerBuffer& buffer, uint32 count)
{
	if (count <= buffer.block_count)
		return B_OK;
	if (count > AGX_TVB_MAX_BLOCKS || count > buffer.max_blocks)
		return B_NO_MEMORY;
	uint32* pageList = as<uint32>(buffer.page_list);
	uint32* blockList = as<uint32>(buffer.block_list);
	for (uint32 i = buffer.block_count; i < count; i++) {
		status_t status = _Allocate(vm.ualloc, AGX_TVB_BLOCK_SIZE,
			buffer.blocks[i], AGX_TVB_PAGE_SIZE);
		if (status != B_OK)
			return status;
		uint32 page = buffer.blocks[i].gpu / AGX_TVB_PAGE_SIZE;
		blockList[2 * i] = page;
		for (uint32 j = 0; j < 4; j++)
			pageList[i * 4 + j] = page + j;
		buffer.block_count = i + 1;
	}
	BufferBlockControl& control = *as<BufferBlockControl>(buffer.block_ctl);
	memory_sync();
	store(&control.total, count);
	store(&control.wptr, count);
	BufferInfo& info = *as<BufferInfo>(buffer.info);
	store(&info.page_count, count * 4);
	store(&info.block_count, count);
	store(&info.last_page, count * 4 - 1);
	memory_sync();
	return B_OK;
}


void
AppleAGX::_DestroyTilerBuffer(AgxVm& vm, AgxTilerBuffer& buffer)
{
	for (uint32 i = 0; i < buffer.block_count; i++)
		_Free(buffer.blocks[i]);
	buffer.block_count = 0;
	_Free(buffer.tpc);
	_Free(buffer.stats);
	_Free(buffer.kernel_buffer);
	_Free(buffer.info);
	_Free(buffer.block_list);
	_Free(buffer.page_list);
	_Free(buffer.counter);
	_Free(buffer.block_ctl);
	if (buffer.slot >= 0) {
		fBufferSlotsUsed[buffer.slot / 32] &= ~(1u << (buffer.slot % 32));
		buffer.slot = -1;
	}
}


status_t
AppleAGX::_CreateRenderQueue(AgxRenderQueue& queue, AgxVm& vm,
	uint64 uscExecBase)
{
	memset(&queue, 0, sizeof(queue));
	queue.vm = &vm;
	queue.id = ++fNextQueueId;
	queue.usc_exec_base = uscExecBase;
	queue.vtx.event_slot = queue.frag.event_slot = queue.comp.event_slot = -1;
	queue.buffer.slot = -1;

	// queue/mod.rs, Queue::new()
	status_t status = _Allocate(fShared, sizeof(NotifierList),
		queue.notifier_list);
	if (status == B_OK)
		status = _Allocate(fShared, sizeof(uint64), queue.threshold);
	if (status == B_OK)
		status = _Allocate(fPrivate, sizeof(Notifier), queue.notifier);
	if (status == B_OK)
		status = _Allocate(fShared, sizeof(GpuContextData), queue.context);
	if (status != B_OK)
		return status;

	NotifierList& list = *as<NotifierList>(queue.notifier_list);
	set(list.list_head.next, queue.notifier_list.gpu
		+ offsetof(NotifierList, list_head));

	Notifier& notifier = *as<Notifier>(queue.notifier);
	set(notifier.threshold, queue.threshold.gpu);
	notifier.generation = queue.id;
	notifier.unk_10 = 0x50;
	memset(notifier.state.unk_buf, 0xff, sizeof(notifier.state.unk_buf));

	// workqueue.rs, GpuContextData::default()
	GpuContextData& context = *as<GpuContextData>(queue.context);
	context.unk_0 = 0xff;
	context.unk_1 = 0xff;
	context.unk_5 = 1;
	context.unk_1e = 0xff;
	context.unk_23 = 2;

	status = _CreateTilerBuffer(vm, queue.buffer);
	if (status != B_OK)
		return status;

	// file.rs: Mesa's MEDIUM priority is the work queues' (and pipes') 2
	status = _CreateWorkQueue(queue, queue.vtx, AGX_PIPE_VERTEX, 2);
	if (status == B_OK)
		status = _CreateWorkQueue(queue, queue.frag, AGX_PIPE_FRAGMENT, 2);
	if (status == B_OK)
		status = _CreateWorkQueue(queue, queue.comp, AGX_PIPE_COMPUTE, 2);
	memory_sync();
	return status;
}


void
AppleAGX::_DestroyRenderQueue(AgxRenderQueue& queue)
{
	// workqueue.rs, GpuContext::drop(): the firmware forgets the context
	// (and flushes its cache) before the queue's memory goes
	if (queue.context.cpu != NULL) {
		_FlushFirmwareCache(queue.context.gpu,
			as<GpuContextData>(queue.context));
	}
	_DestroyWorkQueue(queue.vtx);
	_DestroyWorkQueue(queue.frag);
	_DestroyWorkQueue(queue.comp);
	if (queue.vm != NULL)
		_DestroyTilerBuffer(*queue.vm, queue.buffer);
	_Free(queue.context);
	_Free(queue.notifier);
	_Free(queue.threshold);
	_Free(queue.notifier_list);
}


/*!	buffer.rs, auto_grow(): the most pages a scene took since the last
	look, from the heap's statistics; the heap grows to three times that
	when it has less than twice. Returns whether it grew (the firmware then
	needs the descriptor again).
*/
bool
AppleAGX::_AutoGrowTvb(AgxVm& vm, AgxTilerBuffer& buffer)
{
	BufferStats& stats = *as<BufferStats>(buffer.stats);
	uint32 used = load(&stats.max_pages);
	store(&stats.reset, (uint32)1);
	uint32 limit = min_c((uint32)AGX_TVB_MAX_BLOCKS,
		load(&as<BufferInfo>(buffer.info)->max_pages_nomemless) / 4);
	uint32 need = min_c((used * 2 + 3) / 4, limit);
	uint32 want = min_c((used * 3 + 3) / 4, limit);
	if (need <= buffer.block_count)
		return false;
	if (_EnsureTvbBlocks(vm, buffer, want) != B_OK)
		return false;
	fTvbGrows++;
	if (fTrace) {
		TRACE_ALWAYS("tiler heap of buffer slot %" B_PRId32 " grown to %"
			B_PRIu32 " blocks (%" B_PRIu32 " pages used)\n", buffer.slot,
			buffer.block_count, used);
	}
	return true;
}


/*!	gpu.rs, ack_grow(), for the firmware's "grow TVB" event (only seen
	with a synchronous growth the renders here do not ask for): ten blocks
	more, then the acknowledgment.
*/
void
AppleAGX::_GrowTvbNow(uint32 vmSlot, uint32 bufferSlot, uint32 counter)
{
	for (AgxFile* file = fFiles; file != NULL; file = file->next) {
		for (uint32 i = 0; i < file->queue_count; i++) {
			AgxUserQueue* queue = file->queues[i];
			if (queue == NULL || queue->rq->buffer.slot != (int32)bufferSlot)
				continue;
			AgxTilerBuffer& buffer = queue->rq->buffer;
			_EnsureTvbBlocks(queue->vm->vm,
				buffer, min_c(buffer.block_count + 10,
					(uint32)AGX_TVB_MAX_BLOCKS));
		}
	}
	DeviceControlGrowTVBAck ack = {};
	ack.unk_4 = 1;
	ack.buffer_slot = bufferSlot;
	ack.vm_slot = vmSlot;
	ack.counter = counter;
	set(ack.halt_count, load(&fFwStatus->flags.halt_count));
	_SendDeviceControl(AGX_DC_GROW_TVB_ACK, &ack, sizeof(ack), NULL);
}


//!	Free entries of a work queue's ring (workqueue.rs, free_space()).
uint32
AppleAGX::_RingFree(const AgxWorkQueue& wq)
{
	uint32 used = (wq.wptr + wq.size - wq.freed_wptr) % wq.size;
	return wq.size - 1 - used;
}


//!	Whether both stamps of a render have reached their values.
bool
AppleAGX::_RenderDone(const AgxRenderQueue& queue, uint32 vtxValue,
	uint32 fragValue)
{
	return event_delta(_Stamp(queue.vtx.event_slot), vtxValue) >= 0
		&& event_delta(_Stamp(queue.frag.event_slot), fragValue) >= 0;
}


bool
AppleAGX::_StampReached(const AgxWorkQueue& wq, uint32 value)
{
	return event_delta(_Stamp(wq.event_slot), value) >= 0;
}


/*!	workqueue.rs, signal(): the firmware is done with the rings up to
	these positions; one submission fewer for its power management.
*/
void
AppleAGX::_RetireRender(AgxRenderQueue& queue, uint32 vtxWptr,
	uint32 fragWptr)
{
	RingState& vtxState = *as<RingState>(queue.vtx.state);
	RingState& fragState = *as<RingState>(queue.frag.state);
	queue.vtx.freed_wptr = vtxWptr;
	queue.frag.freed_wptr = fragWptr;
	store(&vtxState.cpu_freeptr, vtxWptr);
	store(&fragState.cpu_freeptr, fragWptr);
	store(&fGlobals->pending_submissions,
		load(&fGlobals->pending_submissions) - 1);
	memory_sync();
}


//	#pragma mark - render


struct TileInfo {
	uint32	tiles_x;
	uint32	tiles_y;
	uint32	tiles;
	uint32	utile_width;
	uint32	utile_height;
	uint32	tiles_per_mtile_x;
	uint32	tiles_per_mtile_y;
	uint32	utiles_per_mtile_x;
	uint32	utiles_per_mtile_y;
	uint32	tilemap_size;
	uint32	tpc_size;
	uint32	min_tvb_blocks;
	TilingParameters params;
};


//!	queue/render.rs, get_tiling_params(), for one cluster
static status_t
get_tiling_params(const drm_asahi_cmd_render& cmd, TileInfo& info)
{
	uint32 width = cmd.width_px;
	uint32 height = cmd.height_px;
	uint32 layers = cmd.layers;
	if (layers == 0 || layers > 2048 || width == 0 || height == 0
		|| width > 16384 || height > 16384)
		return B_BAD_VALUE;
	uint32 utileWidth = cmd.utile_width_px;
	uint32 utileHeight = cmd.utile_height_px;
	if (!((utileWidth == 32 && utileHeight == 32)
			|| (utileWidth == 32 && utileHeight == 16)
			|| (utileWidth == 16 && utileHeight == 16)))
		return B_BAD_VALUE;

	const uint32 tileWidth = 32, tileHeight = 32;
	uint32 utilesPerTileX = tileWidth / utileWidth;
	uint32 utilesPerTileY = tileHeight / utileHeight;
	uint32 utilesPerTile = utilesPerTileX * utilesPerTileY;
	uint32 tilesX = (width + tileWidth - 1) / tileWidth;
	uint32 tilesY = (height + tileHeight - 1) / tileHeight;
	const uint32 mtiles = 16;
	uint32 tilesPerMtileX = align_up((tilesX + 3) / 4, 4);
	uint32 tilesPerMtileY = align_up((tilesY + 3) / 4, 4);
	uint32 tilesPerMtile = tilesPerMtileX * tilesPerMtileY;

	uint32 rgnSize = align_up(5 * tilesPerMtile * utilesPerTile, 4) / 4;
	uint32 tpcMtileStride = 8 * utilesPerTile * tilesPerMtile / 4;

	memset(&info, 0, sizeof(info));
	info.tiles_x = tilesX;
	info.tiles_y = tilesY;
	info.tiles = tilesX * tilesY;
	info.utile_width = utileWidth;
	info.utile_height = utileHeight;
	info.tiles_per_mtile_x = tilesPerMtileX;
	info.tiles_per_mtile_y = tilesPerMtileY;
	info.utiles_per_mtile_x = tilesPerMtileX * utilesPerTileX;
	info.utiles_per_mtile_y = tilesPerMtileY * utilesPerTileY;
	info.tilemap_size = 4 * rgnSize * mtiles * layers;
	info.tpc_size = 4 * tpcMtileStride * mtiles * layers;
	info.min_tvb_blocks = align_up((tilesX * tilesY + 127) / 128, 8);

	TilingParameters& p = info.params;
	p.rgn_size = rgnSize;
	p.unk_4 = 0x88;
	p.ppp_ctrl = cmd.ppp_ctrl;
	p.x_max = width - 1;
	p.y_max = height - 1;
	p.te_screen = ((tilesY - 1) << 12) | (tilesX - 1);
	p.te_mtile1 = 3 * tilesPerMtileX | (2 * tilesPerMtileX << 9)
		| (tilesPerMtileX << 18);
	p.te_mtile2 = 3 * tilesPerMtileY | (2 * tilesPerMtileY << 9)
		| (tilesPerMtileY << 18);
	p.tiles_per_mtile = tilesPerMtile;
	p.tpc_stride = tpcMtileStride;
	p.unk_24 = 0x100;
	p.unk_28 = layers > 1 ? 0xe000 | (layers - 1) : 0x8000;
	p.helper_cfg = cmd.vertex_helper.cfg;
	return B_OK;
}


static void
build_attachments(Attachments& out, const drm_asahi_attachment* list,
	uint32 count)
{
	memset(&out, 0, sizeof(out));
	out.count = count;
	for (uint32 i = 0; i < count; i++) {
		set(out.list[i].address, list[i].pointer);
		// queue/mod.rs: in cache lines, 0x17, 1
		out.list[i].size = (list[i].size + 127) >> 7;
		out.list[i].unk_c = 0x17;
		out.list[i].unk_e = 1;
	}
}


/*!	queue/render.rs, submit_render(), for a G13 with firmware 13.5, one
	cluster, no user time stamps; then queue/mod.rs' run: the fragment work
	queue's commands first, then the vertex queue's, each announced on its
	pipe and rung.
*/
status_t
AppleAGX::_SubmitRender(AgxRenderQueue& queue, const drm_asahi_cmd_render& cmd,
	const drm_asahi_attachment* vertexAttachments, uint32 vertexAttachmentCount,
	const drm_asahi_attachment* fragmentAttachments,
	uint32 fragmentAttachmentCount, AgxRenderJob& job, bool submit,
	const AgxWait* waits, uint32 waitCount, uint64 crashItem,
	uint32 userTimestamps)
{
	memset(&job, 0, sizeof(job));
	AgxVm& vm = *queue.vm;
	AgxTilerBuffer& buffer = queue.buffer;

	// room for three items in each ring (barrier, descriptor, command)
	if (_RingFree(queue.vtx) < 4 || _RingFree(queue.frag) < 2 || waitCount > 2)
		return B_WOULD_BLOCK;

	if ((cmd.flags & ~(DRM_ASAHI_RENDER_VERTEX_SCRATCH
			| DRM_ASAHI_RENDER_PROCESS_EMPTY_TILES
			| DRM_ASAHI_RENDER_NO_VERTEX_CLUSTERING
			| DRM_ASAHI_RENDER_DBIAS_IS_INT)) != 0
		|| cmd.ts_vtx.start.handle != 0 || cmd.ts_vtx.end.handle != 0
		|| cmd.ts_frag.start.handle != 0 || cmd.ts_frag.end.handle != 0
		|| vertexAttachmentCount > AGX_MAX_ATTACHMENTS
		|| fragmentAttachmentCount > AGX_MAX_ATTACHMENTS)
		return B_BAD_VALUE;
	uint32 samplesLog2;
	switch (cmd.samples) {
		case 1: samplesLog2 = 0; break;
		case 2: samplesLog2 = 1; break;
		case 4: samplesLog2 = 2; break;
		default: return B_BAD_VALUE;
	}
	TileInfo tile;
	status_t status = get_tiling_params(cmd, tile);
	if (status != B_OK)
		return status;
	bool grown = buffer.bound && submit && _AutoGrowTvb(vm, buffer);
	uint32 blocksBefore = buffer.block_count;
	status = _EnsureTvbBlocks(vm, buffer, tile.min_tvb_blocks);
	if (status != B_OK)
		return status;
	grown |= buffer.block_count != blocksBefore;

#define OBJECT(heap, size, name) \
	do { \
		if (job.object_count == AGX_MAX_JOB_OBJECTS) \
			return B_NO_MEMORY; \
		status = _Allocate(heap, size, job.objects[job.object_count]); \
		if (status != B_OK) \
			return status; \
		name = job.objects[job.object_count++]; \
	} while (false)
#define USER_OBJECT(heap, size, name) \
	do { \
		if (job.object_count == AGX_MAX_JOB_OBJECTS) \
			return B_NO_MEMORY; \
		status = _Allocate(heap, size, job.objects[job.object_count], \
			AGX_TVB_PAGE_SIZE); \
		if (status != B_OK) \
			return status; \
		name = job.objects[job.object_count++]; \
	} while (false)

	// the scene (buffer.rs, new_scene()): one cluster, no layers
	GpuObject userBuffer, heapMeta, tileMap, preemptBuffer, auxFb, scene;
	USER_OBJECT(vm.ualloc, 0x80, userBuffer);
	USER_OBJECT(vm.ualloc, 0x200, heapMeta);
	USER_OBJECT(vm.ualloc, tile.tilemap_size, tileMap);
	const uint32 preempt1 = 0x540, preempt2 = 0x280, preempt3 = 0x20;
	USER_OBJECT(vm.ualloc, preempt1 + preempt2 + preempt3, preemptBuffer);
	if (buffer.tpc.cpu == NULL || buffer.tpc.size < tile.tpc_size) {
		// a render still in flight may use the old one: it goes with
		// this job
		if (buffer.tpc.cpu != NULL) {
			if (job.object_count == AGX_MAX_JOB_OBJECTS)
				return B_NO_MEMORY;
			job.objects[job.object_count++] = buffer.tpc;
			memset(&buffer.tpc, 0, sizeof(buffer.tpc));
		}
		status = _Allocate(vm.ualloc_priv, ROUNDUP(tile.tpc_size,
			(uint32)AGX_UAT_PAGE_SIZE), buffer.tpc, AGX_TVB_PAGE_SIZE);
		if (status != B_OK)
			return status;
	}
	OBJECT(fShared, sizeof(Scene), scene);
	{
		Scene& s = *as<Scene>(scene);
		set(s.user_buffer, userBuffer.gpu);
		set(s.stats, buffer.stats.gpu);
	}
	bool rebind = !buffer.bound || grown;
	USER_OBJECT(vm.ualloc, 0x8000, auxFb);
	job.scene = scene;

	status = _BindVm(vm);
	if (status != B_OK)
		return status;
	uint32 vmSlot = vm.slot;

	uint32 vtxSlot = queue.vtx.event_slot;
	uint32 fragSlot = queue.frag.event_slot;
	uint32 vtxValue = queue.vtx.event_value + 0x100;
	uint32 fragValue = queue.frag.event_value + 0x100;
	uint64 vtxFwStamp = fFwStamps.gpu + vtxSlot * sizeof(uint32);
	uint64 fragFwStamp = fFwStamps.gpu + fragSlot * sizeof(uint32);
	uint64 vtxStamp = fStamps.gpu + vtxSlot * sizeof(uint32);
	uint64 fragStamp = fStamps.gpu + fragSlot * sizeof(uint32);
	uint64 notifierBuffer = queue.notifier.gpu + offsetof(Notifier, state)
		+ offsetof(NotifierState, unk_buf);
	job.vtx_value = vtxValue;
	job.frag_value = fragValue;

	// the fragment queue waits for the vertex queue's stamp
	GpuObject barrier;
	OBJECT(fPrivate, sizeof(Barrier), barrier);
	{
		Barrier& b = *as<Barrier>(barrier);
		b.tag = kCommandBarrier;
		set(b.wait_stamp, vtxFwStamp);
		b.wait_value = vtxValue;
		b.wait_slot = vtxSlot;
		b.stamp_self = fragValue;
	}
	job.barrier = barrier;

	// queue/mod.rs: explicit barriers before the vertex part (Mesa's
	// vdm_barrier and cdm_barrier: earlier fragment or compute work)
	GpuObject vertexBarriers[2] = {};
	for (uint32 i = 0; i < waitCount; i++) {
		OBJECT(fPrivate, sizeof(Barrier), vertexBarriers[i]);
		Barrier& b = *as<Barrier>(vertexBarriers[i]);
		b.tag = kCommandBarrier;
		set(b.wait_stamp, waits[i].fw_stamp);
		b.wait_value = waits[i].value;
		b.wait_slot = waits[i].slot;
		b.stamp_self = vtxValue;
		b.uuid = 0xffffbbbb;
		b.external_barrier = 0;
		b.internal_barrier_type = 1;
	}

	GpuObject timestamps;
	OBJECT(fShared, sizeof(RenderTimestamps), timestamps);

	uint64 tileConfig = 0x280;
	if (cmd.layers > 1)
		tileConfig |= 1;
	if ((cmd.flags & DRM_ASAHI_RENDER_PROCESS_EMPTY_TILES) != 0)
		tileConfig |= 0x10000;
	uint32 utileConfig = ((tile.utile_width / 16) << 12)
		| ((tile.utile_height / 16) << 14) | samplesLog2;
	uint32 samplesPerUtile = (cmd.utile_width_px * cmd.utile_height_px)
		<< samplesLog2;
	uint32 blocksPerUtile = (cmd.sample_size_B * samplesPerUtile + 2047)
		/ 2048;
	uint64 countFragment = queue.counter;
	uint64 countVertex = countFragment + 1;
	queue.counter += 2;
	const uint64 loadBgObjVals = (uint64)cmd.isp_bgobjvals | 0x400;
	const uint32 ispCtl = 0xc000 | (cmd.flags & DRM_ASAHI_RENDER_DBIAS_IS_INT);
	const uint32 tilingControl = 0xa041 | 1;	// t8103.rs; no clustering
	const uint32 clientSequence = queue.id & 0xff;

	// user time stamps (timer queries): the firmware writes them into an
	// object of ours, the driver copies them into the user's buffer when
	// the job is done (agx_uapi.cpp): no user memory in the firmware's half
	const bool vertexTimestamps = (userTimestamps & 3) != 0;
	const bool fragmentTimestamps = (userTimestamps & 0xc) != 0;
	GpuObject userTs = {};
	if (userTimestamps != 0) {
		OBJECT(fTimestamps, sizeof(RenderTimestamps), userTs);
		memset(userTs.cpu, 0, sizeof(RenderTimestamps));
		job.user_ts = userTs;
	}

	// the fragment command and its micro sequence
	GpuObject fragment, fragmentSequence;
	OBJECT(fGpuRO, sizeof(RunFragment), fragment);
	const size_t fragmentSequenceSize = sizeof(StartFragment) + sizeof(uint32)
		+ sizeof(FinalizeFragment) + sizeof(uint32)
		+ (fragmentTimestamps ? 2 * sizeof(TimestampOp) : 0);
	OBJECT(fPrivate, fragmentSequenceSize, fragmentSequence);
	job.run_fragment = fragment;
	job.frag_sequence = fragmentSequence;
	uint64 f = fragment.gpu;
	uint64 fragmentStats = fStatsFragGpu + offsetof(GpuGlobalStatsFrag, stats);
	{
		uint8* ops = (uint8*)fragmentSequence.cpu;
		StartFragment& start = *(StartFragment*)ops;
		start.header = kOpStartFragment;
		set(start.job_params2, f + offsetof(RunFragment, job_params2));
		set(start.job_params1, f + offsetof(RunFragment, job_params1));
		set(start.scene, scene.gpu);
		set(start.stats, fragmentStats);
		set(start.busy_flag, f + offsetof(RunFragment, busy_flag));
		set(start.tvb_overflow_count, f
			+ offsetof(RunFragment, tvb_overflow_count));
		set(start.unk_pointer, f + offsetof(RunFragment, unk_pointee));
		set(start.work_queue, queue.frag.info.gpu);
		set(start.work_item, f);
		start.vm_slot = vmSlot;
		start.unk_50 = 1;
		start.event_generation = queue.id;
		start.buffer_slot = buffer.slot;
		set(start.event_seq, queue.frag.event_seq);
		set(start.unk_758_flag, f + offsetof(RunFragment, unk_758_flag));
		set(start.unk_job_buf, f + offsetof(RunFragment, unk_buf_0));
		build_attachments(start.attachments, fragmentAttachments,
			fragmentAttachmentCount);
		set(start.counter, countFragment);
		set(start.notifier_buf, notifierBuffer);
		size_t offset = sizeof(StartFragment);

		if (fragmentTimestamps) {
			offset = TIMESTAMP_OP(ops, offset, true, RunFragment, f,
				queue.frag.info.gpu);
		}
		*(uint32*)(ops + offset) = kOpWaitForIdle | (kPipeFragmentBit << 8);
		offset += sizeof(uint32);
		if (fragmentTimestamps) {
			offset = TIMESTAMP_OP(ops, offset, false, RunFragment, f,
				queue.frag.info.gpu);
		}

		FinalizeFragment& finalize = *(FinalizeFragment*)(ops + offset);
		finalize.header = kOpFinalizeFragment;
		set(finalize.fw_stamp, fragFwStamp);
		finalize.stamp_value = fragValue;
		set(finalize.scene, scene.gpu);
		set(finalize.buffer, buffer.info.gpu);
		set(finalize.unk_2c, 1);
		set(finalize.stats, fragmentStats);
		set(finalize.unk_pointer, f + offsetof(RunFragment, unk_pointee));
		set(finalize.busy_flag, f + offsetof(RunFragment, busy_flag));
		set(finalize.work_queue, queue.frag.info.gpu);
		set(finalize.work_item, f);
		finalize.vm_slot = vmSlot;
		set(finalize.unk_758_flag, f + offsetof(RunFragment, unk_758_flag));
		finalize.restart_branch_offset = -(int32)offset;
		finalize.has_attachments = fragmentAttachmentCount > 0;
		offset += sizeof(FinalizeFragment);

		*(uint32*)(ops + offset) = kOpRetireStamp;
	}
	{
		RunFragment& r = *as<RunFragment>(fragment);
		r.tag = kCommandRunFragment;
		set(r.counter, countFragment);
		r.vm_slot = vmSlot;
		set(r.microsequence, fragmentSequence.gpu);
		r.microsequence_size = fragmentSequenceSize;
		set(r.notifier, queue.notifier.gpu);
		set(r.buffer, buffer.info.gpu);
		set(r.scene, scene.gpu);
		set(r.unk_buffer_buf, buffer.kernel_buffer.gpu);
		set(r.tvb_tilemap, tileMap.gpu);
		set(r.ppp_multisamplectl, cmd.ppp_multisamplectl);
		r.samples = cmd.samples;
		r.tiles_per_mtile_y = tile.tiles_per_mtile_y;
		r.tiles_per_mtile_x = tile.tiles_per_mtile_x;
		r.isp_merge_upper_x = cmd.isp_merge_upper_x;
		r.isp_merge_upper_y = cmd.isp_merge_upper_y;
		set(r.tile_count, tile.tiles);

		FragmentJobParameters1& p1 = r.job_params1;
		p1.utile_config = utileConfig;
		set(p1.bg.rsrc_spec, cmd.bg.rsrc_spec);
		set(p1.bg.address, cmd.bg.usc);
		set(p1.ppp_multisamplectl, cmd.ppp_multisamplectl);
		set(p1.isp_scissor_base, cmd.isp_scissor_base);
		set(p1.isp_dbias_base, cmd.isp_dbias_base);
		set(p1.isp_oclqry_base, cmd.isp_oclqry_base);
		p1.aux_fb_info.isp_ctl = ispCtl;
		p1.aux_fb_info.width = cmd.width_px;
		p1.aux_fb_info.height = cmd.height_px;
		set(p1.aux_fb_info.unk3, 0x100000);
		set(p1.isp_zls_pixels, cmd.isp_zls_pixels);
		set(p1.zls_ctrl, cmd.zls_ctrl);
		set(p1.z_load, cmd.depth.base);
		set(p1.z_store, cmd.depth.base);
		set(p1.s_load, cmd.stencil.base);
		set(p1.s_store, cmd.stencil.base);
		set(p1.z_load_stride, cmd.depth.stride);
		set(p1.z_store_stride, cmd.depth.stride);
		set(p1.s_load_stride, cmd.stencil.stride);
		set(p1.s_store_stride, cmd.stencil.stride);
		set(p1.z_load_comp, cmd.depth.comp_base);
		set(p1.z_load_comp_stride, cmd.depth.comp_stride);
		set(p1.z_store_comp, cmd.depth.comp_base);
		set(p1.z_store_comp_stride, cmd.depth.comp_stride);
		set(p1.s_load_comp, cmd.stencil.comp_base);
		set(p1.s_load_comp_stride, cmd.stencil.comp_stride);
		set(p1.s_store_comp, cmd.stencil.comp_base);
		set(p1.s_store_comp_stride, cmd.stencil.comp_stride);
		set(p1.tvb_tilemap, tileMap.gpu);
		set(p1.tvb_layermeta, heapMeta.gpu + 0x200);
		set(p1.mtile_stride_dwords, (uint64)(4 * tile.params.rgn_size) << 24);
		set(p1.tvb_heapmeta, heapMeta.gpu);
		set(p1.tile_config, tileConfig);
		set(p1.aux_fb, auxFb.gpu);
		set(p1.usc_exec_base_isp, queue.usc_exec_base);
		set(p1.unk_140, 0x8c60);
		p1.helper_program = cmd.fragment_helper.binary;
		set(p1.helper_arg, cmd.fragment_helper.data);
		set(p1.unk_158, 0x1c);

		FragmentJobParameters2& p2 = r.job_params2;
		p2.eot_rsrc_spec = cmd.eot.rsrc_spec;
		p2.eot_usc = cmd.eot.usc;
		p2.isp_merge_upper_x = cmd.isp_merge_upper_x;
		p2.isp_merge_upper_y = cmd.isp_merge_upper_y;
		p2.utiles_per_mtile_y = tile.utiles_per_mtile_y;
		p2.utiles_per_mtile_x = tile.utiles_per_mtile_x;
		p2.tile_counts = ((tile.tiles_y - 1) << 12) | (tile.tiles_x - 1);
		p2.tib_blocks = blocksPerUtile;
		p2.isp_bgobjdepth = cmd.isp_bgobjdepth;
		p2.isp_bgobjvals = loadBgObjVals;
		p2.unk_3c = 1;
		p2.helper_cfg = cmd.fragment_helper.cfg;

		FragmentJobParameters3& p3 = r.job_params3;
		set(p3.isp_dbias_base.ptr, cmd.isp_dbias_base);
		set(p3.isp_scissor_base.ptr, cmd.isp_scissor_base);
		set(p3.isp_oclqry_base, cmd.isp_oclqry_base);
		set(p3.unk_partial_bg.rsrc_spec, cmd.partial_bg.rsrc_spec);
		set(p3.unk_partial_bg.address, cmd.partial_bg.usc);
		set(p3.partial_bg.rsrc_spec, cmd.partial_bg.rsrc_spec);
		set(p3.partial_bg.address, cmd.partial_bg.usc);
		set(p3.zls_ctrl, cmd.zls_ctrl);
		set(p3.z_load, cmd.depth.base);
		set(p3.z_partial_stride, cmd.depth.stride);
		set(p3.z_partial_comp_stride, cmd.depth.comp_stride);
		set(p3.z_store, cmd.depth.base);
		set(p3.z_partial, cmd.depth.base);
		set(p3.z_partial_comp, cmd.depth.comp_base);
		set(p3.s_load, cmd.stencil.base);
		set(p3.s_partial_stride, cmd.stencil.stride);
		set(p3.s_partial_comp_stride, cmd.stencil.comp_stride);
		set(p3.s_store, cmd.stencil.base);
		set(p3.s_partial, cmd.stencil.base);
		set(p3.s_partial_comp, cmd.stencil.comp_base);
		p3.tib_blocks = blocksPerUtile;
		p3.aux_fb_info = p1.aux_fb_info;
		set(p3.tile_config, tileConfig);
		p3.unk_partial_eot.rsrc_spec = cmd.partial_eot.rsrc_spec;
		p3.unk_partial_eot.address = cmd.partial_eot.usc;
		p3.partial_eot.rsrc_spec = cmd.partial_eot.rsrc_spec;
		p3.partial_eot.address = cmd.partial_eot.usc;
		p3.isp_bgobjdepth = cmd.isp_bgobjdepth;
		p3.isp_bgobjvals = cmd.isp_bgobjvals;
		p3.sample_size = cmd.sample_size_B;
		set(p3.isp_zls_pixels, cmd.isp_zls_pixels);

		r.encoder_params.unk_mask = 0xffffffff;
		set(r.encoder_params.sampler_array, cmd.sampler_heap);
		r.encoder_params.sampler_count = cmd.sampler_count;
		r.encoder_params.sampler_max = cmd.sampler_count + 1;
		r.process_empty_tiles
			= (cmd.flags & DRM_ASAHI_RENDER_PROCESS_EMPTY_TILES) != 0;
		r.no_clear_pipeline_textures = 1;

		r.meta.no_preemption = 0;
		set(r.meta.stamp, fragStamp);
		set(r.meta.fw_stamp, fragFwStamp);
		r.meta.stamp_value = fragValue;
		r.meta.stamp_slot = fragSlot;
		r.meta.flush_stamps = 1;
		r.meta.event_seq = queue.frag.event_seq;
		set(r.unk_buf_10, 1);
		set(r.timestamp_pointers.start_addr, timestamps.gpu
			+ offsetof(RenderTimestamps, frag)
			+ offsetof(JobTimestamps, start));
		set(r.timestamp_pointers.end_addr, timestamps.gpu
			+ offsetof(RenderTimestamps, frag) + offsetof(JobTimestamps, end));
		if (fragmentTimestamps) {
			set(r.user_timestamp_pointers.start_addr, userTs.gpu
				+ offsetof(RenderTimestamps, frag)
				+ offsetof(JobTimestamps, start));
			set(r.user_timestamp_pointers.end_addr, userTs.gpu
				+ offsetof(RenderTimestamps, frag)
				+ offsetof(JobTimestamps, end));
		}
		r.client_sequence = clientSequence;
	}

	// the vertex queue: the tiler heap's descriptor into its slot, once
	GpuObject initBuffer = {};
	if (rebind) {
		OBJECT(fPrivate, sizeof(InitBuffer), initBuffer);
		InitBuffer& b = *as<InitBuffer>(initBuffer);
		b.tag = kCommandInitBuffer;
		b.vm_slot = vmSlot;
		b.buffer_slot = buffer.slot;
		b.block_count = buffer.block_count;
		set(b.buffer, buffer.info.gpu);
		b.stamp_value = vtxValue;
		job.init_buffer = initBuffer;
	}

	GpuObject vertex, vertexSequence;
	OBJECT(fGpuRO, sizeof(RunVertex), vertex);
	const size_t vertexSequenceSize = sizeof(StartVertex) + sizeof(uint32)
		+ sizeof(FinalizeVertex) + sizeof(uint32)
		+ (vertexTimestamps ? 2 * sizeof(TimestampOp) : 0);
	OBJECT(fPrivate, vertexSequenceSize, vertexSequence);
	job.run_vertex = vertex;
	job.vtx_sequence = vertexSequence;
	uint64 v = vertex.gpu;
	uint64 vertexStats = fStatsVtxGpu + offsetof(GpuGlobalStatsVtx, stats);
	{
		uint8* ops = (uint8*)vertexSequence.cpu;
		StartVertex& start = *(StartVertex*)ops;
		start.header = kOpStartVertex;
		set(start.tiling_params, v + offsetof(RunVertex, tiling_params));
		set(start.job_params1, v + offsetof(RunVertex, job_params1));
		set(start.buffer, buffer.info.gpu);
		set(start.scene, scene.gpu);
		set(start.stats, vertexStats);
		set(start.work_queue, queue.vtx.info.gpu);
		start.vm_slot = vmSlot;
		start.unk_38 = 1;
		start.event_generation = queue.id;
		start.buffer_slot = buffer.slot;
		set(start.event_seq, queue.vtx.event_seq);
		set(start.unk_pointer, v + offsetof(RunVertex, unk_pointee));
		set(start.unk_job_buf, v + offsetof(RunVertex, unk_buf_0));
		build_attachments(start.attachments, vertexAttachments,
			vertexAttachmentCount);
		set(start.counter, countVertex);
		set(start.notifier_buf, notifierBuffer);
		start.unk_178 = 1;	// no clustering
		size_t offset = sizeof(StartVertex);

		if (vertexTimestamps) {
			offset = TIMESTAMP_OP(ops, offset, true, RunVertex, v,
				queue.vtx.info.gpu);
		}
		*(uint32*)(ops + offset) = kOpWaitForIdle | (kPipeVertexBit << 8);
		offset += sizeof(uint32);
		if (vertexTimestamps) {
			offset = TIMESTAMP_OP(ops, offset, false, RunVertex, v,
				queue.vtx.info.gpu);
		}

		FinalizeVertex& finalize = *(FinalizeVertex*)(ops + offset);
		finalize.header = kOpFinalizeVertex;
		set(finalize.scene, scene.gpu);
		set(finalize.buffer, buffer.info.gpu);
		set(finalize.stats, vertexStats);
		set(finalize.work_queue, queue.vtx.info.gpu);
		finalize.vm_slot = vmSlot;
		set(finalize.unk_pointer, v + offsetof(RunVertex, unk_pointee));
		set(finalize.fw_stamp, vtxFwStamp);
		finalize.stamp_value = vtxValue;
		finalize.restart_branch_offset = -(int32)offset;
		finalize.has_attachments = vertexAttachmentCount > 0;
		offset += sizeof(FinalizeVertex);

		*(uint32*)(ops + offset) = kOpRetireStamp;
	}
	{
		RunVertex& r = *as<RunVertex>(vertex);
		r.tag = kCommandRunVertex;
		set(r.counter, countVertex);
		r.vm_slot = vmSlot;
		set(r.notifier, queue.notifier.gpu);
		r.buffer_slot = buffer.slot;
		set(r.buffer, buffer.info.gpu);
		set(r.scene, scene.gpu);
		set(r.unk_buffer_buf, buffer.kernel_buffer.gpu);

		VertexJobParameters1& p1 = r.job_params1;
		set(p1.unk_0, 0x200);
		p1.unk_8 = 0x1e3ce508;		// 1e-20f
		p1.unk_c = 0x1e3ce508;
		set(p1.tvb_tilemap, tileMap.gpu);
		set(p1.tpc, buffer.tpc.gpu);
		set(p1.tvb_heapmeta, heapMeta.gpu | (1ULL << 63));
		set(p1.iogpu_unk_54, 0x3a0012006b0003ULL);
		set(p1.iogpu_unk_56, 1);
		p1.utile_config = utileConfig;
		set(p1.ppp_multisamplectl, cmd.ppp_multisamplectl);
		set(p1.tvb_layermeta, heapMeta.gpu + 0x200);
		p1.core_mask[0] = fId.core_mask_0;
		p1.core_mask[1] = fId.core_mask_1;
		set(p1.preempt_buf1, preemptBuffer.gpu);
		set(p1.preempt_buf2, preemptBuffer.gpu + preempt1);
		set(p1.unk_80, 1);
		set(p1.preempt_buf3, (preemptBuffer.gpu + preempt1 + preempt2)
			| (1ULL << 50));
		set(p1.vdm_ctrl_stream_base, cmd.vdm_ctrl_stream_base);
		p1.tiling_control = tilingControl;
		set(p1.usc_exec_base_ta, queue.usc_exec_base);
		set(p1.unk_f0, 0x1c);
		set(p1.unk_f8, 0x8c60);
		p1.helper_program = cmd.vertex_helper.binary;
		set(p1.helper_arg, cmd.vertex_helper.data);
		p1.unk_118 = 0x1c;

		r.tiling_params = tile.params;
		set(r.tpc, buffer.tpc.gpu);
		set(r.tpc_size, tile.tpc_size);
		set(r.microsequence, vertexSequence.gpu);
		r.microsequence_size = vertexSequenceSize;
		r.fragment_stamp_slot = fragSlot;
		r.fragment_stamp_value = fragValue;
		set(r.job_params2.preempt_buf1, preemptBuffer.gpu);

		r.encoder_params.unk_mask = 0xffffffff;
		set(r.encoder_params.sampler_array, cmd.sampler_heap);
		r.encoder_params.sampler_count = cmd.sampler_count;
		r.encoder_params.sampler_max = cmd.sampler_count + 1;
		r.uses_scratch
			= (cmd.flags & DRM_ASAHI_RENDER_VERTEX_SCRATCH) != 0;

		set(r.meta.stamp, vtxStamp);
		set(r.meta.fw_stamp, vtxFwStamp);
		r.meta.stamp_value = vtxValue;
		r.meta.stamp_slot = vtxSlot;
		r.meta.flush_stamps = 1;
		r.meta.event_seq = queue.vtx.event_seq;
		set(r.timestamp_pointers.start_addr, timestamps.gpu
			+ offsetof(RenderTimestamps, vtx) + offsetof(JobTimestamps, start));
		set(r.timestamp_pointers.end_addr, timestamps.gpu
			+ offsetof(RenderTimestamps, vtx) + offsetof(JobTimestamps, end));
		if (vertexTimestamps) {
			set(r.user_timestamp_pointers.start_addr, userTs.gpu
				+ offsetof(RenderTimestamps, vtx)
				+ offsetof(JobTimestamps, start));
			set(r.user_timestamp_pointers.end_addr, userTs.gpu
				+ offsetof(RenderTimestamps, vtx)
				+ offsetof(JobTimestamps, end));
		}
		r.client_sequence = clientSequence;
	}
#undef OBJECT
#undef USER_OBJECT
	if (!submit) {
		// built for a look only: the stamps stay where they are
		return B_OK;
	}

	// the tiler heap is in use from here on (buffer.rs, increment())
	BufferCounter& counter = *as<BufferCounter>(buffer.counter);
	store(&counter.count, load(&counter.count) + 1);
	buffer.bound = true;

	// queue/mod.rs: the notifier's threshold, then gpu.rs, start_op()
	uint64* threshold = as<uint64>(queue.threshold);
	store(threshold, load(threshold) + 2);
	store(&fGlobals->pending_submissions,
		load(&fGlobals->pending_submissions) + 1);
	memory_sync();
	status = _Doorbell(kMessageTxDoorbell | kDoorbellKick);
	if (status != B_OK)
		return status;

	// the commands into the rings, the fragment queue's first
	struct {
		AgxWorkQueue* wq;
		uint64 items[4];
		uint32 count;
	} submissions[2] = {
		{ &queue.frag, { barrier.gpu, fragment.gpu }, 2 },
		{ &queue.vtx, {}, 0 },
	};
	for (uint32 i = 0; i < waitCount; i++)
		submissions[1].items[submissions[1].count++] = vertexBarriers[i].gpu;
	if (rebind)
		submissions[1].items[submissions[1].count++] = initBuffer.gpu;
	// the lab's deliberate firmware crash: the vertex command's item at an
	// address the firmware has nothing at (agx_uapi.cpp, "inject")
	submissions[1].items[submissions[1].count++]
		= crashItem != 0 ? crashItem : vertex.gpu;
	memory_sync();
	for (int i = 0; i < 2; i++) {
		AgxWorkQueue& wq = *submissions[i].wq;
		uint64* ring = as<uint64>(wq.ring);
		RingState& state = *as<RingState>(wq.state);
		for (uint32 c = 0; c < submissions[i].count; c++) {
			ring[wq.wptr] = submissions[i].items[c];
			wq.wptr = (wq.wptr + 1) % wq.size;
		}
		memory_sync();
		store(&state.cpu_wptr, wq.wptr);

		PipeMsg message = {};
		message.pipe_type = wq.pipe_type;
		set(message.work_queue, wq.info.gpu);
		message.wptr = wq.wptr;
		message.event_slot = wq.event_slot;
		message.is_new = wq.is_new;
		status = _ChannelSend(fPipes[wq.pipe_type][wq.priority], &message,
			sizeof(message));
		if (status != B_OK)
			return status;
		wq.is_new = false;
		status = _Doorbell(kMessageTxDoorbell | kDoorbellPipe | wq.pipe_type
			| ((uint64)wq.priority << 2));
		if (status != B_OK)
			return status;
	}

	// submitted: the next render's stamps follow these
	queue.vtx.event_value = vtxValue;
	queue.frag.event_value = fragValue;
	queue.vtx.event_seq++;
	queue.frag.event_seq++;
	job.vtx_wptr = queue.vtx.wptr;
	job.frag_wptr = queue.frag.wptr;
	return B_OK;
}


/*!	queue/compute.rs, submit_compute(), for a G13 with firmware 13.5, no
	user time stamps: the compute command and its micro sequence (start,
	wait for the compute pipe, finalize, retire the stamp) after the
	explicit barriers, on the compute work queue.
*/
status_t
AppleAGX::_SubmitCompute(AgxRenderQueue& queue,
	const drm_asahi_cmd_compute& cmd, const drm_asahi_attachment* attachments,
	uint32 attachmentCount, AgxRenderJob& job, const AgxWait* waits,
	uint32 waitCount, uint32 userTimestamps)
{
	memset(&job, 0, sizeof(job));
	job.compute = true;
	AgxVm& vm = *queue.vm;
	if (cmd.flags != 0 || attachmentCount > AGX_MAX_ATTACHMENTS
		|| waitCount > 2 || cmd.ts.start.handle != 0
		|| cmd.ts.end.handle != 0)
		return B_BAD_VALUE;
	if (_RingFree(queue.comp) < 3)
		return B_WOULD_BLOCK;

	status_t status;
#define OBJECT(heap, size, name, alignment) \
	do { \
		if (job.object_count == AGX_MAX_JOB_OBJECTS) \
			return B_NO_MEMORY; \
		status = _Allocate(heap, size, job.objects[job.object_count], \
			alignment); \
		if (status != B_OK) \
			return status; \
		name = job.objects[job.object_count++]; \
	} while (false)

	// the preemption buffer, in the user VM
	const uint32 preempt2 = kComputePreempt1Size;
	const uint32 preempt3 = preempt2 + 8;
	const uint32 preempt4 = preempt3 + 8;
	const uint32 preempt5 = preempt4 + 8;
	const uint32 preemptSize = preempt5 + 8;
	GpuObject preempt, timestamps;
	OBJECT(vm.ualloc, preemptSize, preempt, AGX_TVB_PAGE_SIZE);
	OBJECT(fShared, sizeof(JobTimestamps), timestamps, 0x80);

	status = _BindVm(vm);
	if (status != B_OK)
		return status;
	uint32 vmSlot = vm.slot;

	uint32 slot = queue.comp.event_slot;
	uint32 value = queue.comp.event_value + 0x100;
	uint64 fwStamp = fFwStamps.gpu + slot * sizeof(uint32);
	uint64 stamp = fStamps.gpu + slot * sizeof(uint32);
	uint64 notifierBuffer = queue.notifier.gpu + offsetof(Notifier, state)
		+ offsetof(NotifierState, unk_buf);
	uint64 count = queue.counter++;
	job.comp_value = value;

	GpuObject barriers[2] = {};
	for (uint32 i = 0; i < waitCount; i++) {
		OBJECT(fPrivate, sizeof(Barrier), barriers[i], 0x80);
		Barrier& b = *as<Barrier>(barriers[i]);
		b.tag = kCommandBarrier;
		set(b.wait_stamp, waits[i].fw_stamp);
		b.wait_value = waits[i].value;
		b.wait_slot = waits[i].slot;
		b.stamp_self = value;
		b.uuid = 0xffffbbbb;
		b.external_barrier = 0;
		b.internal_barrier_type = 1;
	}

	// user time stamps, as for a render (_SubmitRender())
	GpuObject userTs = {};
	if (userTimestamps != 0) {
		OBJECT(fTimestamps, sizeof(JobTimestamps), userTs, 0x80);
		memset(userTs.cpu, 0, sizeof(JobTimestamps));
		job.user_ts = userTs;
	}
	GpuObject run, sequence;
	OBJECT(fGpuRO, sizeof(RunCompute), run, 0x80);
	const size_t sequenceSize = sizeof(StartCompute) + sizeof(uint32)
		+ sizeof(FinalizeCompute) + sizeof(uint32)
		+ (userTimestamps != 0 ? 2 * sizeof(TimestampOp) : 0);
	OBJECT(fPrivate, sequenceSize, sequence, 0x80);
#undef OBJECT
	uint64 r = run.gpu;
	{
		uint8* ops = (uint8*)sequence.cpu;
		StartCompute& start = *(StartCompute*)ops;
		start.header = kOpStartCompute;
		set(start.unk_pointer, r + offsetof(RunCompute, unk_pointee));
		set(start.job_params1, r + offsetof(RunCompute, job_params1));
		set(start.stats, fStatsCompGpu);
		set(start.work_queue, queue.comp.info.gpu);
		start.vm_slot = vmSlot;
		start.unk_28 = 1;
		start.event_generation = queue.id;
		set(start.event_seq, queue.comp.event_seq);
		set(start.job_params2, r + offsetof(RunCompute, job_params2));
		build_attachments(start.attachments, attachments, attachmentCount);
		set(start.unk_flag, r + offsetof(RunCompute, unk_flag));
		set(start.counter, count);
		set(start.notifier_buf, notifierBuffer);
		size_t offset = sizeof(StartCompute);

		if (userTimestamps != 0) {
			// compute.rs: its "unk_ts" is the context store request
			offset = add_timestamp_op(ops, offset, true, r,
				offsetof(RunCompute, command_time),
				offsetof(RunCompute, timestamp_pointers),
				offsetof(RunCompute, user_timestamp_pointers),
				offsetof(RunCompute, context_store_req), queue.comp.info.gpu);
		}
		*(uint32*)(ops + offset) = kOpWaitForIdle | (kPipeComputeBit << 8);
		offset += sizeof(uint32);
		if (userTimestamps != 0) {
			// compute.rs: its "unk_ts" is the context store request
			offset = add_timestamp_op(ops, offset, false, r,
				offsetof(RunCompute, command_time),
				offsetof(RunCompute, timestamp_pointers),
				offsetof(RunCompute, user_timestamp_pointers),
				offsetof(RunCompute, context_store_req), queue.comp.info.gpu);
		}

		FinalizeCompute& finalize = *(FinalizeCompute*)(ops + offset);
		finalize.header = kOpFinalizeCompute;
		set(finalize.stats, fStatsCompGpu);
		set(finalize.work_queue, queue.comp.info.gpu);
		finalize.vm_slot = vmSlot;
		set(finalize.job_params2, r + offsetof(RunCompute, job_params2));
		set(finalize.fw_stamp, fwStamp);
		finalize.stamp_value = value;
		finalize.restart_branch_offset = -(int32)offset;
		finalize.has_attachments = attachmentCount > 0;
		set(finalize.unk_flag, r + offsetof(RunCompute, unk_flag));
		offset += sizeof(FinalizeCompute);

		*(uint32*)(ops + offset) = kOpRetireStamp;
	}
	{
		RunCompute& c = *as<RunCompute>(run);
		c.tag = kCommandRunCompute;
		set(c.counter, count);
		c.vm_slot = vmSlot;
		set(c.notifier, queue.notifier.gpu);

		ComputeJobParameters1& p1 = c.job_params1;
		set(p1.preempt_buf1, preempt.gpu);
		set(p1.cdm_ctrl_stream_base, cmd.cdm_ctrl_stream_base);
		set(p1.preempt_buf2, preempt.gpu + preempt2);
		set(p1.preempt_buf3, preempt.gpu + preempt3);
		set(p1.preempt_buf4, preempt.gpu + preempt4);
		set(p1.preempt_buf5, preempt.gpu + preempt5);
		set(p1.usc_exec_base_cp, queue.usc_exec_base);
		set(p1.unk_38, 0x8c60);
		p1.helper_program = cmd.helper.binary;
		set(p1.helper_arg, cmd.helper.data);
		p1.helper_cfg = cmd.helper.cfg;
		p1.unk_58 = 1;

		set(c.microsequence, sequence.gpu);
		c.microsequence_size = sequenceSize;

		ComputeJobParameters2& p2 = c.job_params2;
		set(p2.preempt_buf1, preempt.gpu);
		set(p2.cdm_ctrl_stream_end, cmd.cdm_ctrl_stream_end);

		c.encoder_params.unk_mask = 0xffffffff;
		set(c.encoder_params.sampler_array, cmd.sampler_heap);
		c.encoder_params.sampler_count = cmd.sampler_count;
		c.encoder_params.sampler_max = cmd.sampler_count + 1;

		set(c.meta.stamp, stamp);
		set(c.meta.fw_stamp, fwStamp);
		c.meta.stamp_value = value;
		c.meta.stamp_slot = slot;
		c.meta.flush_stamps = 1;
		c.meta.event_seq = queue.comp.event_seq;
		set(c.timestamp_pointers.start_addr, timestamps.gpu
			+ offsetof(JobTimestamps, start));
		set(c.timestamp_pointers.end_addr, timestamps.gpu
			+ offsetof(JobTimestamps, end));
		if (userTimestamps != 0) {
			set(c.user_timestamp_pointers.start_addr, userTs.gpu
				+ offsetof(JobTimestamps, start));
			set(c.user_timestamp_pointers.end_addr, userTs.gpu
				+ offsetof(JobTimestamps, end));
		}
		c.client_sequence = queue.id & 0xff;
	}

	// queue/mod.rs: one notification; gpu.rs, start_op()
	uint64* threshold = as<uint64>(queue.threshold);
	store(threshold, load(threshold) + 1);
	store(&fGlobals->pending_submissions,
		load(&fGlobals->pending_submissions) + 1);
	memory_sync();
	status = _Doorbell(kMessageTxDoorbell | kDoorbellKick);
	if (status != B_OK)
		return status;

	AgxWorkQueue& wq = queue.comp;
	uint64* ring = as<uint64>(wq.ring);
	RingState& state = *as<RingState>(wq.state);
	for (uint32 i = 0; i < waitCount; i++) {
		ring[wq.wptr] = barriers[i].gpu;
		wq.wptr = (wq.wptr + 1) % wq.size;
	}
	ring[wq.wptr] = run.gpu;
	wq.wptr = (wq.wptr + 1) % wq.size;
	memory_sync();
	store(&state.cpu_wptr, wq.wptr);

	PipeMsg message = {};
	message.pipe_type = wq.pipe_type;
	set(message.work_queue, wq.info.gpu);
	message.wptr = wq.wptr;
	message.event_slot = wq.event_slot;
	message.is_new = wq.is_new;
	status = _ChannelSend(fPipes[wq.pipe_type][wq.priority], &message,
		sizeof(message));
	if (status != B_OK)
		return status;
	wq.is_new = false;
	status = _Doorbell(kMessageTxDoorbell | kDoorbellPipe | wq.pipe_type
		| ((uint64)wq.priority << 2));
	if (status != B_OK)
		return status;

	wq.event_value = value;
	wq.event_seq++;
	job.comp_wptr = wq.wptr;
	return B_OK;
}


status_t
AppleAGX::_WaitRender(AgxRenderQueue& queue, AgxRenderJob& job,
	bigtime_t timeout)
{
	bigtime_t end = system_time() + timeout;
	uint32 faults = fFaults;
	status_t status = B_OK;
	while (true) {
		if (_RenderDone(queue, job.vtx_value, job.frag_value))
			break;
		if (fRTKit.HasCrashed() || fState == STATE_CRASHED) {
			status = B_DEV_NOT_READY;
			break;
		}
		if (system_time() > end) {
			status = B_TIMED_OUT;
			break;
		}
		// let the driver's thread read the firmware's channels
		mutex_unlock(&fLock);
		snooze(20);
		mutex_lock(&fLock);
	}
	if (fFaults != faults && status == B_OK)
		status = B_IO_ERROR;

	// what the work queues have done (workqueue.rs, signal())
	_RetireRender(queue, job.vtx_wptr, job.frag_wptr);
	return status;
}


void
AppleAGX::_FinishRender(AgxRenderJob& job)
{
	for (uint32 i = 0; i < job.object_count; i++)
		_Free(job.objects[i]);
	job.object_count = 0;
}


/*!	gpu.rs, handle_fault(), handle_timeout() and recover(): the fault's
	register, the work the firmware still waited on marked failed (the
	culprit's queue is lost: _MarkPendingEvents()), then the halted
	firmware is told to go on. With the fault control the Rust driver (and
	macOS) use (Globals.fault_control 0xb), the GPU reads zeros where
	nothing is mapped instead of faulting: a command reading garbage hangs
	and ends in a timeout event of its event slot (\a culpritSlot).
*/
void
AppleAGX::_HandleFault(int32 culpritSlot, bool timeout)
{
	uint64 info = fSGXFaultInfo != NULL ? *fSGXFaultInfo : 0;
	fLastFaultInfo = info;
	fFaults++;
	int32 faultVmSlot = -1;
	if ((info & 1) != 0) {
		faultVmSlot = (info >> 17) & 0x3f;
		// regs.rs, get_fault_info()
		static const char* kReasons[] = { "unmapped", "AF fault",
			"write only", "read only", "no access", "?", "?", "?" };
		uint64 address = (info >> 30) << 6;
		TRACE_ALWAYS("GPU fault: info %#" B_PRIx64 ": %s %s at %#" B_PRIx64
			", VM slot %" B_PRIu64 ", unit %#" B_PRIx64 ", level %" B_PRIu64
			", sideband %#" B_PRIx64 "\n", info, kReasons[(info >> 1) & 7],
			(info & (1 << 4)) != 0 ? "read" : "write", address,
			(info >> 17) & 0x3f, (info >> 9) & 0xff, (info >> 7) & 3,
			(info >> 23) & 0x7f);
	} else
		TRACE_ALWAYS("GPU fault or timeout: no fault recorded\n");

	// workqueue.rs' errors: a fault EIO, a timeout ETIMEDOUT, else ENODATA
	status_t error = faultVmSlot >= 0 ? EIO : timeout ? ETIMEDOUT : ENODATA;
	if (fState == STATE_INITIALIZED && fGlobals != NULL)
		_MarkPendingEvents(culpritSlot, faultVmSlot, error);
	// a stall that ended counts as progress (_CheckProgress())
	fLastProgress = system_time();

	FwStatusFlags& flags = fFwStatus->flags;
	bigtime_t start = system_time();
	while (load(&flags.halted) == 0 && system_time() - start < 100000)
		memory_sync();
	TRACE_ALWAYS("  halt count %" B_PRIu64 ", halted %" B_PRIu32 "\n",
		load(&flags.halt_count), load(&flags.halted));
	if (load(&flags.halted) != 0) {
		store(&flags.halted, (uint32)0);
		store(&flags.resume, (uint32)1);
		memory_sync();
		TRACE_ALWAYS("  resumed\n");
	} else
		TRACE_ALWAYS("  not halted: cannot resume\n");
}


//	#pragma mark - stalls (the watchdog)


/*!	The work the GPU has been at longest: the oldest job in flight, and
	the work queue of it whose stamp has not come. Under the lock.
*/
bool
AppleAGX::_FindStalledWork(AgxFile*& _file, AgxUserQueue*& _queue,
	AgxWorkQueue*& _wq, AgxJob*& _job)
{
	_job = NULL;
	for (AgxFile* file = fFiles; file != NULL; file = file->next) {
		for (uint32 i = 0; i < file->queue_count; i++) {
			AgxUserQueue* queue = file->queues[i];
			if (queue == NULL || queue->head == NULL)
				continue;
			AgxJob* job = queue->head;
			if (_job != NULL && job->submitted >= _job->submitted)
				continue;
			AgxRenderQueue& rq = *queue->rq;
			AgxWorkQueue* wq;
			if (job->has_compute && !_StampReached(rq.comp, job->comp_value))
				wq = &rq.comp;
			else if (job->has_render
				&& event_delta(_Stamp(rq.vtx.event_slot), job->vtx_value) < 0)
				wq = &rq.vtx;
			else if (job->has_render)
				wq = &rq.frag;
			else
				continue;
			_file = file;
			_queue = queue;
			_wq = wq;
			_job = job;
		}
	}
	return _job != NULL;
}


/*!	What the watchdog says about a stall: which program's work the GPU is
	at, on which pipe, and how far the firmware got with it. The firmware's
	read pointer short of the job's place in the ring: it never took the
	job; at it, but no stamp: the GPU is at it (or the firmware is stuck
	with it).
*/
void
AppleAGX::_DescribeStall(char* reason, size_t reasonSize)
{
	AgxFile* file;
	AgxUserQueue* queue;
	AgxWorkQueue* wq;
	AgxJob* job;
	FwStatusFlags& flags = fFwStatus->flags;
	if (!_FindStalledWork(file, queue, wq, job)) {
		snprintf(reason, reasonSize, "no job of a queue found; halted %"
			B_PRIu32, load(&flags.halted));
		return;
	}

	AgxRenderQueue& rq = *queue->rq;
	const char* pipe = wq == &rq.comp ? "compute"
		: wq == &rq.vtx ? "vertex" : "fragment";
	uint32 expected = wq == &rq.comp ? job->comp_value
		: wq == &rq.vtx ? job->vtx_value : job->frag_value;
	uint32 jobWptr = wq == &rq.comp ? job->comp_wptr
		: wq == &rq.vtx ? job->vtx_wptr : job->frag_wptr;
	RingState& state = *as<RingState>(wq->state);
	uint32 pending = 0;
	for (uint32 i = 0; i < B_COUNT_OF(fGlobals->pending_stamps); i++) {
		if ((load(&fGlobals->pending_stamps[i].info) & 1) != 0)
			pending++;
	}
	snprintf(reason, reasonSize, "team %" B_PRId32 ", queue %" B_PRIu32
		", %s job of %" B_PRIu32 " commands, %" B_PRId64 " ms old; slot %"
		B_PRId32 " stamp %#" B_PRIx32 " (firmware %#" B_PRIx32 "), wants %#"
		B_PRIx32 "; ring: job ends at %" B_PRIu32 ", firmware read %" B_PRIu32
		", done %" B_PRIu32 ", written %" B_PRIu32 "; %" B_PRIu32 " stamps "
		"pending, halted %" B_PRIu32 ", GPU %s", file->team, queue->id, pipe,
		job->render_count, (system_time() - job->submitted) / 1000,
		wq->event_slot, _Stamp(wq->event_slot),
		load(&as<uint32>(fFwStamps)[wq->event_slot]), expected, jobWptr,
		load(&state.gpu_rptr), load(&state.gpu_doneptr),
		load(&state.cpu_wptr), pending, load(&flags.halted),
		fPoweredOn ? "on" : "off");
}


/*!	A job the firmware has not taken from its work queue's ring after the
	watchdog's first look (a notification it missed): the work queue is
	announced again, as when the job was submitted. Harmless when it did
	see the first one: it finds nothing new. Returns whether it did.
*/
bool
AppleAGX::_RenotifyStall()
{
	AgxFile* file;
	AgxUserQueue* queue;
	AgxWorkQueue* wq;
	AgxJob* job;
	if (!_FindStalledWork(file, queue, wq, job))
		return false;
	RingState& state = *as<RingState>(wq->state);
	if (load(&state.gpu_rptr) == load(&state.cpu_wptr))
		return false;

	PipeMsg message = {};
	message.pipe_type = wq->pipe_type;
	set(message.work_queue, wq->info.gpu);
	message.wptr = wq->wptr;
	message.event_slot = wq->event_slot;
	message.is_new = false;
	if (_Doorbell(kMessageTxDoorbell | kDoorbellKick) != B_OK
		|| _ChannelSend(fPipes[wq->pipe_type][wq->priority], &message,
			sizeof(message)) != B_OK
		|| _Doorbell(kMessageTxDoorbell | kDoorbellPipe | wq->pipe_type
			| ((uint64)wq->priority << 2)) != B_OK) {
		return false;
	}
	fRenotifies++;
	return true;
}


//	#pragma mark - the kernel test


struct DumpHeader {
	char	name[16];
	uint64	gpu;
	uint32	size;
	uint32	pad;
};


size_t
AppleAGX::_DumpJob(const AgxRenderJob& job, const AgxRenderQueue& queue,
	uint8* out, size_t size)
{
	const struct {
		const char* name;
		const GpuObject* object;
	} objects[] = {
		{ "RunVertex", &job.run_vertex },
		{ "VtxSequence", &job.vtx_sequence },
		{ "RunFragment", &job.run_fragment },
		{ "FragSequence", &job.frag_sequence },
		{ "Barrier", &job.barrier },
		{ "InitBuffer", &job.init_buffer },
		{ "Scene", &job.scene },
		{ "BufferInfo", &queue.buffer.info },
		{ "Notifier", &queue.notifier },
		{ "VtxQueueInfo", &queue.vtx.info },
		{ "FragQueueInfo", &queue.frag.info },
		{ "GpuContext", &queue.context },
	};
	size_t length = 0;
	for (size_t i = 0; i < B_COUNT_OF(objects); i++) {
		const GpuObject& object = *objects[i].object;
		if (object.cpu == NULL)
			continue;
		if (length + sizeof(DumpHeader) + object.size > size)
			break;
		DumpHeader header = {};
		strlcpy(header.name, objects[i].name, sizeof(header.name));
		header.gpu = object.gpu;
		header.size = object.size;
		memcpy(out + length, &header, sizeof(header));
		memcpy(out + length + sizeof(header), object.cpu, object.size);
		length += sizeof(header) + object.size;
	}
	return length;
}


/*!	APPLE_AGX_REPLAY: a capture's buffers in a VM of its own, its render
	command run as often as asked, each run waited for and its check buffer
	hashed; then everything taken down again.
*/
status_t
AppleAGX::_Replay(apple_agx_replay& replay)
{
	if (fState != STATE_INITIALIZED)
		return B_DEV_NOT_READY;
	if (replay.iterations == 0 || replay.iterations > 100000
		|| replay.cmdbuf_size < sizeof(drm_asahi_cmd_header)
		|| replay.cmdbuf_size > 64 * 1024
		|| replay.bo_count > AGX_MAX_USER_BUFFERS
		|| replay.bind_count > AGX_MAX_USER_MAPPINGS)
		return B_BAD_VALUE;

	uint8* commands = (uint8*)malloc(replay.cmdbuf_size);
	if (commands == NULL)
		return B_NO_MEMORY;
	if (user_memcpy(commands, replay.cmdbuf, replay.cmdbuf_size) != B_OK) {
		free(commands);
		return B_BAD_ADDRESS;
	}

	// the command buffer: attachments, then one render (queue/mod.rs)
	drm_asahi_cmd_render render = {};
	drm_asahi_attachment vertexAttachments[AGX_MAX_ATTACHMENTS];
	drm_asahi_attachment fragmentAttachments[AGX_MAX_ATTACHMENTS];
	uint32 vertexCount = 0, fragmentCount = 0;
	bool haveRender = false;
	for (uint32 offset = 0; offset + sizeof(drm_asahi_cmd_header)
			<= replay.cmdbuf_size;) {
		drm_asahi_cmd_header header;
		memcpy(&header, commands + offset, sizeof(header));
		offset += sizeof(header);
		if (offset + header.size > replay.cmdbuf_size)
			break;
		const uint8* body = commands + offset;
		switch (header.cmd_type) {
			case DRM_ASAHI_SET_VERTEX_ATTACHMENTS:
			case DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS:
			{
				uint32 count = header.size / sizeof(drm_asahi_attachment);
				if (count > AGX_MAX_ATTACHMENTS)
					count = AGX_MAX_ATTACHMENTS;
				memcpy(header.cmd_type == DRM_ASAHI_SET_VERTEX_ATTACHMENTS
					? vertexAttachments : fragmentAttachments, body,
					count * sizeof(drm_asahi_attachment));
				if (header.cmd_type == DRM_ASAHI_SET_VERTEX_ATTACHMENTS)
					vertexCount = count;
				else
					fragmentCount = count;
				break;
			}
			case DRM_ASAHI_CMD_RENDER:
				// shorter is allowed: the rest is zero (asahi_drm.h)
				memcpy(&render, body, min_c((size_t)header.size,
					sizeof(render)));
				haveRender = true;
				break;
		}
		offset += header.size;
		if (haveRender)
			break;
	}
	free(commands);
	if (!haveRender)
		return B_BAD_VALUE;

	uint8* dump = NULL;
	if ((replay.flags & APPLE_AGX_REPLAY_DUMP) != 0 && replay.dump != NULL
		&& replay.dump_size > 0 && replay.dump_size <= 64 * 1024) {
		dump = (uint8*)malloc(replay.dump_size);
	}

	status_t status = _InitEvents();
	if (status != B_OK) {
		free(dump);
		return status;
	}

	// a clean start for the accounting: what is garbage now goes first
	_FlushFirmwareCache(0, NULL);
	replay.objects_before = _LiveObjects();
	replay.tables_before = fUatMemory.UsedTables();

	AgxVm* vm = new(std::nothrow) AgxVm;
	AgxRenderQueue* queue = new(std::nothrow) AgxRenderQueue;
	if (vm == NULL || queue == NULL) {
		delete vm;
		delete queue;
		free(dump);
		return B_NO_MEMORY;
	}
	memset(queue, 0, sizeof(*queue));
	status = _CreateVm(*vm, replay.kernel_start, replay.kernel_end);
	if (status == B_OK)
		status = _MapUserBuffers(*vm, replay);
	if (status == B_OK)
		status = _CreateRenderQueue(*queue, *vm, replay.usc_exec_base);
	if (status != B_OK)
		snprintf(replay.error, sizeof(replay.error), "setup: %s",
			strerror(status));

	// the check buffer
	uint8* check = NULL;
	uint64 checkSize = 0;
	for (uint32 i = 0; i < vm->buffer_count; i++) {
		if (vm->buffers[i].handle == replay.check_handle) {
			check = vm->buffers[i].address;
			checkSize = vm->buffers[i].size;
		}
	}

	replay.completed = replay.failed = replay.hash_changes = 0;
	replay.min_us = UINT32_MAX;
	replay.max_us = 0;
	replay.total_us = 0;
	replay.fault_count = 0;
	uint32 faultsBefore = fFaults;
	if (status == B_OK) {
		replay.event_slots[0] = queue->vtx.event_slot;
		replay.event_slots[1] = queue->frag.event_slot;
		replay.stamps_before[0] = _Stamp(queue->vtx.event_slot);
		replay.stamps_before[1] = _Stamp(queue->frag.event_slot);
	}
	for (uint32 i = 0; status == B_OK && i < replay.iterations; i++) {
		drm_asahi_cmd_render command = render;
		bool fault = (replay.flags & APPLE_AGX_REPLAY_FAULT) != 0 && i == 0;
		if (fault) {
			// the vertex control stream where nothing is mapped
			command.vdm_ctrl_stream_base = 0x3e00000000ULL;
		}
		if (check != NULL)
			memset(check, 0, checkSize);
		memory_sync();

		AgxRenderJob job;
		bigtime_t start = system_time();
		bool dry = (replay.flags & APPLE_AGX_REPLAY_DRY) != 0;
		status_t submitStatus = _SubmitRender(*queue, command,
			vertexAttachments, vertexCount, fragmentAttachments,
			fragmentCount, job, !dry);
		status_t waitStatus = submitStatus;
		// the firmware gives up on a job after about 6 s (a timeout
		// event, then it waits to be resumed)
		if (submitStatus == B_OK && !dry)
			waitStatus = _WaitRender(*queue, job, fault ? 20000000 : 2000000);
		bigtime_t took = system_time() - start;
		if (i == 0)
			replay.vm_slot = vm->slot;
		if (i == 0 && dump != NULL)
			replay.dump_size = _DumpJob(job, *queue, dump, replay.dump_size);
		_FinishRender(job);
		if (dry) {
			// nothing ran: a second build would hand out other objects
			// than the first's dump shows
			break;
		}

		if (submitStatus != B_OK) {
			snprintf(replay.error, sizeof(replay.error), "run %" B_PRIu32
				": submission: %s", i, strerror(submitStatus));
			status = submitStatus;
			break;
		}
		if (waitStatus != B_OK) {
			replay.failed++;
			if (waitStatus == B_DEV_NOT_READY || waitStatus == B_TIMED_OUT) {
				snprintf(replay.error, sizeof(replay.error), "run %" B_PRIu32
					": %s (stamps %#" B_PRIx32 "/%#" B_PRIx32 ", waited for %#"
					B_PRIx32 "/%#" B_PRIx32 ")", i, strerror(waitStatus),
					_Stamp(queue->vtx.event_slot),
					_Stamp(queue->frag.event_slot), job.vtx_value,
					job.frag_value);
				status = waitStatus;
				break;
			}
			if (!fault) {
				snprintf(replay.error, sizeof(replay.error), "run %" B_PRIu32
					": %s", i, strerror(waitStatus));
			}
			continue;
		}
		replay.completed++;
		replay.total_us += took;
		replay.min_us = min_c(replay.min_us, (uint32)took);
		replay.max_us = max_c(replay.max_us, (uint32)took);
		if (check != NULL) {
			uint32 hash = fnv1a(check, checkSize);
			if (replay.completed == 1)
				replay.first_hash = hash;
			else if (hash != replay.first_hash)
				replay.hash_changes++;
		}
		// every 64 runs, what the firmware caches may be reused
		if ((replay.completed % 64) == 0)
			_FlushFirmwareCache(0, NULL);
	}
	replay.fault_count = fFaults - faultsBefore;
	replay.fault_info = fLastFaultInfo;
	if (queue->vtx.event_slot >= 0) {
		replay.stamps_after[0] = _Stamp(queue->vtx.event_slot);
		replay.stamps_after[1] = _Stamp(queue->frag.event_slot);
	}

	// the buffers back to the caller
	for (uint32 i = 0; status == B_OK && i < replay.bo_count; i++) {
		apple_agx_replay_bo bo;
		if (user_memcpy(&bo, &replay.bos[i], sizeof(bo)) != B_OK)
			break;
		if (bo.result == NULL)
			continue;
		for (uint32 b = 0; b < vm->buffer_count; b++) {
			if (vm->buffers[b].handle == bo.handle) {
				if (user_memcpy(bo.result, vm->buffers[b].address,
						min_c(bo.size, vm->buffers[b].size)) != B_OK)
					status = B_BAD_ADDRESS;
			}
		}
	}

	bool crashed = fRTKit.HasCrashed();
	if (!crashed) {
		_DestroyRenderQueue(*queue);
		_DestroyVm(*vm);
		_FlushFirmwareCache(0, NULL);
		delete queue;
		delete vm;
	} else {
		// the firmware may still hold any of it: leaked on purpose
		TRACE_ALWAYS("replay: the firmware crashed; its memory is left\n");
	}
	replay.objects_after = _LiveObjects();
	replay.tables_after = fUatMemory.UsedTables();

	if (dump != NULL) {
		if (user_memcpy(replay.dump, dump, replay.dump_size) != B_OK)
			status = B_BAD_ADDRESS;
		free(dump);
	}
	TRACE_ALWAYS("replay: %" B_PRIu32 " of %" B_PRIu32 " runs done, %"
		B_PRIu32 " failed, %" B_PRIu32 " hash changes (first %08" B_PRIx32
		"), %" B_PRIu32 " to %" B_PRIu32 " us, VM slot %" B_PRIu32 ", stamps %#"
		B_PRIx32 " -> %#" B_PRIx32 " / %#" B_PRIx32 " -> %#" B_PRIx32 ", %"
		B_PRIu32 " faults; objects %" B_PRIu32 " -> %" B_PRIu32 ", tables %"
		B_PRIu32 " -> %" B_PRIu32 "%s%s\n", replay.completed,
		replay.iterations, replay.failed, replay.hash_changes,
		replay.first_hash, replay.completed > 0 ? replay.min_us : 0,
		replay.max_us, replay.vm_slot, replay.stamps_before[0],
		replay.stamps_after[0], replay.stamps_before[1],
		replay.stamps_after[1], replay.fault_count, replay.objects_before,
		replay.objects_after, replay.tables_before, replay.tables_after,
		replay.error[0] != '\0' ? "; " : "", replay.error);
	return status;
}


}	// namespace agx
