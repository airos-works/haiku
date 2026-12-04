/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The GPU's interface for applications (milestone 3 of the lab's plan,
 * state/agx-gpu-plan.md): Linux's asahi UAPI (asahi_drm.h) and the generic
 * DRM requests Mesa's asahi driver uses, behind Haiku op codes
 * (apple_agx_haiku.h), the scheme of the Adreno driver.
 *
 * Per open: buffer objects (contiguous, 16 KiB aligned kernel areas,
 * cloned into the caller's team on request), VMs (a lower half of the UAT
 * each, with the ranges bound to buffers), queues (a render queue each:
 * agx_render.cpp), sync objects (binary and timeline, holding the fences
 * of submissions) and time stamp objects. A submission waits for its input
 * fences, then its render commands go to the firmware at once; the
 * driver's thread retires them when their stamps are reached (the
 * firmware's event "flag") and signals their fences.
 *
 * What it does follows the Asahi Linux driver's file.rs and queue/mod.rs
 * (github.com/AsahiLinux/linux commit 201be96df565, "GPL-2.0-only OR MIT",
 * used under the MIT license; Copyright The Asahi Linux Contributors; the
 * notice is in agx_fw_13_5.h): the same checks of every request and the
 * same values in GET_PARAMS. Linux' DRM core (GEM, sync objects, the GPU
 * scheduler) was not used; sync objects are written after the Adreno
 * driver's (adreno_drm.cpp).
 */


#include "agx_driver.h"

#include <errno.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>
#include <kernel.h>
#include <team.h>
#include <AutoDeleter.h>
#include <boot_item.h>
#include <frame_buffer_console.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

#include <graphics/apple_agx/drm.h>


#define TRACE_ALWAYS(x...)	dprintf("apple_agx: " x)


namespace agx {


#define DRIVER_NAME				"asahi"
#define DRIVER_DATE				"20261203"
#define DRIVER_DESC				"Apple AGX G13G (air/OS)"

#define MAX_HANDLES				65536
#define MAX_SYNCS				128
#define MAX_BINDS				4096
#define MAX_CMDBUF_SIZE			(256 * 1024)
#define MAX_BO_SIZE				(1024ULL * 1024 * 1024)
#define MAX_TIMELINE_POINTS		4096
#define MAX_SYNCOBJ_HANDLES		4096

// file.rs
#define MAX_COMMANDS_PER_SUBMISSION	64
#define VM_KERNEL_MIN_SIZE		0x20000000ULL
#define VM_USER_START			AGX_UAT_PAGE_SIZE
#define VM_USER_END				AGX_IOVA_UNK_PAGE

// how long a team's end, a queue's destruction and a submission's input
// fences may wait for the GPU: the firmware gives up on a job after about
// 6 s and is then resumed (agx_render.cpp, _HandleFault())
#define IDLE_TIMEOUT			20000000LL
#define FENCE_TIMEOUT			30000000LL


static inline int32
event_delta(uint32 a, uint32 b)
{
	return (int32)(a - b) >> 8;
}


static inline RingState*
as_ring_state(const AgxWorkQueue& wq)
{
	return (RingState*)wq.state.cpu;
}


static inline void
tlbi_asid(uint32 asid)
{
	uint64 value = (uint64)asid << 48;
	__asm__ __volatile__(
		".arch armv8.4-a\n"
		"dsb ishst\n"
		"tlbi aside1os, %0\n"
		"dsb sy\n"
		"isb\n" :: "r"(value) : "memory");
}


//	#pragma mark - handles


template<typename T> static uint32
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


template<typename T> static T*
lookup_handle(T** table, uint32 count, uint32 handle)
{
	if (handle == 0 || handle > count)
		return NULL;
	return table[handle - 1];
}


static status_t
copy_from_user(void* to, uint64 from, size_t size)
{
	if (size == 0)
		return B_OK;
	if (!IS_USER_ADDRESS((void*)(addr_t)from)
		|| !IS_USER_ADDRESS((void*)(addr_t)(from + size - 1)))
		return EFAULT;
	return user_memcpy(to, (const void*)(addr_t)from, size) == B_OK
		? B_OK : EFAULT;
}


static status_t
copy_to_user(uint64 to, const void* from, size_t size)
{
	if (size == 0)
		return B_OK;
	if (!IS_USER_ADDRESS((void*)(addr_t)to)
		|| !IS_USER_ADDRESS((void*)(addr_t)(to + size - 1)))
		return EFAULT;
	return user_memcpy((void*)(addr_t)to, from, size) == B_OK
		? B_OK : EFAULT;
}


static bigtime_t
deadline_from_nanoseconds(int64 nanoseconds)
{
	// absolute CLOCK_MONOTONIC, which is system_time() on Haiku
	if (nanoseconds <= 0)
		return 0;
	if (nanoseconds >= INT64_MAX / 2)
		return B_INFINITE_TIMEOUT;
	return nanoseconds / 1000;
}


//!	The CPU's counter (24 MHz) in nanoseconds: GET_TIME's and the user
//!	time stamps' unit.
static inline uint64
ticks_to_nanoseconds(uint64 ticks)
{
	return ticks / 3 * 125 + (ticks % 3) * 125 / 3;
}


//	#pragma mark - fences, sync objects


static AgxFence*
fence_create()
{
	AgxFence* fence = (AgxFence*)calloc(1, sizeof(AgxFence));
	if (fence != NULL)
		fence->refs = 1;
	return fence;
}


static AgxFence*
fence_get(AgxFence* fence)
{
	if (fence != NULL)
		fence->refs++;
	return fence;
}


static void
fence_put(AgxFence* fence)
{
	if (fence != NULL && --fence->refs == 0)
		free(fence);
}


static inline bool
fence_done(const AgxFence* fence)
{
	return fence == NULL || fence->signaled;
}


static void
syncobj_free(AgxSyncobj* syncobj)
{
	for (uint32 i = 0; i < syncobj->count; i++)
		fence_put(syncobj->points[i].fence);
	free(syncobj->points);
	free(syncobj);
}


//!	Drops the signaled points at the start; a binary one keeps its last.
static void
syncobj_collect(AgxSyncobj* syncobj)
{
	uint32 drop = 0;
	while (drop < syncobj->count && fence_done(syncobj->points[drop].fence)) {
		if (syncobj->points[drop].point > syncobj->completed)
			syncobj->completed = syncobj->points[drop].point;
		drop++;
	}
	if (drop == syncobj->count && drop > 0)
		drop--;
	if (drop > 0) {
		for (uint32 i = 0; i < drop; i++)
			fence_put(syncobj->points[i].fence);
		memmove(syncobj->points, syncobj->points + drop,
			(syncobj->count - drop) * sizeof(AgxSyncPoint));
		syncobj->count -= drop;
	}
}


static uint64
syncobj_last_point(AgxSyncobj* syncobj)
{
	return syncobj->count > 0 ? syncobj->points[syncobj->count - 1].point
		: syncobj->completed;
}


/*!	Whether \a point has a fence (\a submitted) and whether it is
	signaled; \a _fence is the fence to wait for. Point 0: the current
	fence.
*/
static void
syncobj_state(AgxSyncobj* syncobj, uint64 point, bool& submitted,
	bool& signaled, AgxFence*& _fence)
{
	syncobj_collect(syncobj);
	_fence = NULL;
	if (point == 0) {
		submitted = syncobj->has_fence;
		if (syncobj->count > 0)
			_fence = syncobj->points[syncobj->count - 1].fence;
		signaled = submitted && fence_done(_fence);
		return;
	}
	submitted = syncobj_last_point(syncobj) >= point;
	signaled = syncobj->completed >= point;
	if (submitted && !signaled) {
		for (uint32 i = 0; i < syncobj->count; i++) {
			if (!fence_done(syncobj->points[i].fence)) {
				_fence = syncobj->points[i].fence;
				break;
			}
		}
		if (_fence == NULL)
			signaled = true;
	}
}


//!	A binary sync object's fence replaced (drm_syncobj_replace_fence()).
static void
syncobj_replace(AgxSyncobj* syncobj, AgxFence* fence)
{
	uint64 point = syncobj_last_point(syncobj);
	for (uint32 i = 0; i < syncobj->count; i++)
		fence_put(syncobj->points[i].fence);
	syncobj->count = 0;
	if (syncobj->capacity == 0) {
		syncobj->points = (AgxSyncPoint*)malloc(8 * sizeof(AgxSyncPoint));
		if (syncobj->points == NULL) {
			// nothing to wait for: the closest to correct
			syncobj->has_fence = true;
			return;
		}
		syncobj->capacity = 8;
	}
	syncobj->points[0].point = point;
	syncobj->points[0].fence = fence_get(fence);
	syncobj->count = 1;
	syncobj->has_fence = true;
}


/*!	A timeline point added. A point at or below the last one (two
	submissions that took their points in one order and came in the
	other) joins the last point: waiters on it then also wait for this
	fence, as Linux splits the timeline there.
*/
static status_t
syncobj_add_point(AgxSyncobj* syncobj, uint64 point, AgxFence* fence)
{
	if (point == 0) {
		syncobj_replace(syncobj, fence);
		return B_OK;
	}
	syncobj_collect(syncobj);
	uint64 last = syncobj_last_point(syncobj);
	if (point < last)
		point = last;
	if (syncobj->count == syncobj->capacity) {
		if (syncobj->capacity >= MAX_TIMELINE_POINTS)
			return ENOMEM;
		uint32 capacity = syncobj->capacity == 0 ? 8 : syncobj->capacity * 2;
		AgxSyncPoint* points = (AgxSyncPoint*)realloc(syncobj->points,
			capacity * sizeof(AgxSyncPoint));
		if (points == NULL)
			return ENOMEM;
		syncobj->points = points;
		syncobj->capacity = capacity;
	}
	syncobj->points[syncobj->count].point = point;
	syncobj->points[syncobj->count].fence = fence_get(fence);
	syncobj->count++;
	syncobj->has_fence = true;
	return B_OK;
}


//	#pragma mark - jobs


/*!	The firmware's work of every file's queues: what has reached its stamps
	is taken down and its fence signaled. Under the lock; the driver's
	thread calls it on every event and ten times a second, waiters before
	they look.
*/
void
AppleAGX::_RetireJobs()
{
	if (fState == STATE_CRASHED || fRTKit.HasCrashed()) {
		_FailAllJobs(ENODEV);
		return;
	}
	if (fState != STATE_INITIALIZED || fJobsInFlight == 0)
		return;

	bool any = false;
	for (AgxFile* file = fFiles; file != NULL; file = file->next) {
		for (uint32 i = 0; i < file->queue_count; i++) {
			AgxUserQueue* queue = file->queues[i];
			if (queue == NULL)
				continue;
			while (queue->head != NULL) {
				AgxJob* job = queue->head;
				AgxRenderQueue& rq = *queue->rq;
				if ((job->has_render
						&& !_RenderDone(rq, job->vtx_value, job->frag_value))
					|| (job->has_compute
						&& !_StampReached(rq.comp, job->comp_value)))
					break;
				// workqueue.rs, signal(): the rings up to the job are free
				if (job->has_render) {
					rq.vtx.freed_wptr = job->vtx_wptr;
					rq.frag.freed_wptr = job->frag_wptr;
					store(&as_ring_state(rq.vtx)->cpu_freeptr, job->vtx_wptr);
					store(&as_ring_state(rq.frag)->cpu_freeptr,
						job->frag_wptr);
				}
				if (job->has_compute) {
					rq.comp.freed_wptr = job->comp_wptr;
					store(&as_ring_state(rq.comp)->cpu_freeptr,
						job->comp_wptr);
				}
				store(&fGlobals->pending_submissions,
					load(&fGlobals->pending_submissions) - job->render_count);
				memory_sync();
				for (uint32 r = 0; r < job->render_count; r++) {
					_FinishUserTimestamps(file, job->renders[r],
						job->fence->error == B_OK);
					_FinishRender(job->renders[r]);
				}
				queue->head = job->next;
				if (queue->head == NULL)
					queue->tail = NULL;
				queue->in_flight--;
				fJobsInFlight--;
				fJobsCompleted++;
				fRetiredSinceFlush++;
				fLastProgress = system_time();
				job->fence->signaled = true;
				fence_put(job->fence);
				free(job->renders);
				free(job);
				any = true;
			}
		}
		_FreeDeferred(file, false);
	}
	// queues being taken down are not in their file's table any more
	if (any)
		fChanged.NotifyAll();

	// what the finished jobs left in the heaps the firmware caches may be
	// used again once its cache has been flushed
	uint32 garbage = fPrivate.GarbageCount() + fGpuRO.GarbageCount();
	if (garbage >= 1024 || (garbage > 0 && fJobsInFlight == 0
			&& fRetiredSinceFlush >= 64)) {
		_FlushFirmwareCache(0, NULL);
		fRetiredSinceFlush = 0;
	}
}


/*!	The firmware is gone: every job ends with \a error. What the firmware
	may still hold is left as it is (leaked on purpose).
*/
void
AppleAGX::_FailAllJobs(status_t error)
{
	bool any = false;
	for (AgxFile* file = fFiles; file != NULL; file = file->next) {
		for (uint32 i = 0; i < file->queue_count; i++) {
			AgxUserQueue* queue = file->queues[i];
			if (queue == NULL)
				continue;
			while (queue->head != NULL) {
				AgxJob* job = queue->head;
				queue->head = job->next;
				for (uint32 r = 0; r < job->render_count; r++)
					_FinishUserTimestamps(file, job->renders[r], false);
				job->fence->error = error;
				job->fence->signaled = true;
				fence_put(job->fence);
				free(job->renders);
				free(job);
				queue->in_flight--;
				fJobsInFlight--;
				any = true;
			}
			queue->tail = NULL;
		}
	}
	if (any)
		fChanged.NotifyAll();
}


/*!	The GPU is gone for good (a firmware that stopped answering, or one
	that crashed): every job ends with ENODEV, new clients are not taken
	(the device answers no DRM_IOCTL_VERSION, so Mesa's asahi vendor steps
	aside and new programs draw with softpipe), and the programs already
	drawing go on without it: their submissions are refused, everything
	else (buffers, sync objects) still answers.
*/
void
AppleAGX::_DeviceLost(const char* reason)
{
	if (fState == STATE_CRASHED)
		return;
	strlcpy(fFailure, reason, sizeof(fFailure));
	fState = STATE_CRASHED;
	uint32 inFlight = fJobsInFlight;
	_FailAllJobs(ENODEV);
	TRACE_ALWAYS("the GPU is lost (%s): %" B_PRIu32 " jobs failed; new "
		"programs draw without it until the next restart\n", reason,
		inFlight);
}


/*!	The driver's thread, ten times a second: jobs in flight and none
	retired for "watchdog" seconds (30 by default; the firmware itself
	gives up on a job after about 6 s and is resumed) is a GPU that will
	not come back: lost, rather than waits that never end.

	A third of the way there it looks first (airos-works/haiku#332): it
	says which work is stuck and how far the firmware got with it, and it
	tries what can be undone without a restart. A firmware that halted
	without the event that says so (a fault or a timeout of its own) is
	handled as if the event had come: the work it waited on fails, its
	queue is lost, the firmware goes on. A job the firmware never took
	from its ring has its work queue announced again.
*/
void
AppleAGX::_CheckProgress()
{
	if (fJobsInFlight == 0 || fWatchdog <= 0 || fState != STATE_INITIALIZED)
		return;
	bigtime_t now = system_time();
	if (fLastProgress == 0 || now - fLastProgress < fWatchdog / 3)
		return;

	char description[384];
	if (fStallSeen != fLastProgress) {
		fStallSeen = fLastProgress;
		fStalls++;
		_DescribeStall(description, sizeof(description));
		TRACE_ALWAYS("no job finished in %" B_PRId64 " s with %" B_PRIu32
			" in flight: %s\n", (now - fLastProgress) / 1000000,
			fJobsInFlight, description);

		if (load(&fFwStatus->flags.halted) != 0) {
			AgxFile* file;
			AgxUserQueue* queue;
			AgxWorkQueue* wq;
			AgxJob* job;
			int32 culprit = _FindStalledWork(file, queue, wq, job)
				? wq->event_slot : -1;
			fHaltsWithoutEvent++;
			fTimeouts++;
			TRACE_ALWAYS("  the firmware halted without saying why: handled "
				"as a timeout of slot %" B_PRId32 "\n", culprit);
			_HandleFault(culprit, true);
			_RetireJobs();
		} else if (_RenotifyStall()) {
			TRACE_ALWAYS("  the firmware had not taken the job from its "
				"ring: its work queue was announced again\n");
		}
		return;
	}

	if (now - fLastProgress < fWatchdog)
		return;
	_DescribeStall(description, sizeof(description));
	char reason[512];
	snprintf(reason, sizeof(reason), "no job finished in %" B_PRId64 " s "
		"with %" B_PRIu32 " in flight; %s", (now - fLastProgress) / 1000000,
		fJobsInFlight, description);
	_DeviceLost(reason);
}


//!	The queue and the file that own an event slot.
bool
AppleAGX::_FindEventOwner(uint32 slot, AgxFile*& _file, AgxUserQueue*& _queue,
	AgxWorkQueue*& _wq)
{
	for (AgxFile* file = fFiles; file != NULL; file = file->next) {
		for (uint32 i = 0; i < file->queue_count; i++) {
			AgxUserQueue* queue = file->queues[i];
			if (queue == NULL)
				continue;
			AgxRenderQueue& rq = *queue->rq;
			AgxWorkQueue* wqs[3] = { &rq.vtx, &rq.frag, &rq.comp };
			for (int w = 0; w < 3; w++) {
				if (wqs[w]->event_slot == (int32)slot) {
					_file = file;
					_queue = queue;
					_wq = wqs[w];
					return true;
				}
			}
		}
	}
	return false;
}


/*!	A queue whose work made the GPU fault or time out: what it submits from
	now on is refused (ECANCELED, Mesa then reports a lost context), what
	is in flight finishes as the firmware lets it.
*/
void
AppleAGX::_LoseQueue(AgxFile* file, AgxUserQueue* queue, status_t error)
{
	if (queue->lost != B_OK)
		return;
	queue->lost = error;
	fLostQueues++;
	TRACE_ALWAYS("queue %" B_PRIu32 " of file %" B_PRIu32 " (team %" B_PRId32
		") lost: %s; %" B_PRIu32 " of its jobs in flight\n", queue->id,
		file->id, file->team, strerror(error), queue->in_flight);
}


/*!	Whether what a file submits can still be done: ENODEV once the GPU is
	lost, the error of a queue of the file that is lost (ECANCELED for
	what is not an error number a program knows from a wait), B_OK.
*/
status_t
AppleAGX::_FileLoss(AgxFile* file)
{
	if (fState != STATE_INITIALIZED || fRTKit.HasCrashed())
		return ENODEV;
	for (uint32 i = 0; i < file->queue_count; i++) {
		AgxUserQueue* queue = file->queues[i];
		if (queue != NULL && queue->lost != B_OK) {
			// not ETIMEDOUT: Mesa would take that for a wait that ran out
			return queue->lost == EIO ? EIO : ECANCELED;
		}
	}
	return B_OK;
}


/*!	gpu.rs, mark_pending_events(): after a fault or a timeout, the work of
	the event slots the firmware still waits on fails: with \a error where
	it caused the failure (the event slot of a timeout, the VM slot of a
	fault), ECANCELED elsewhere. Returns how many slots were pending.
*/
uint32
AppleAGX::_MarkPendingEvents(int32 culpritSlot, int32 faultVmSlot,
	status_t error)
{
	uint32 pending = 0;
	for (uint32 i = 0; i < B_COUNT_OF(fGlobals->pending_stamps); i++) {
		PendingStamp& stamp = fGlobals->pending_stamps[i];
		uint32 info = load(&stamp.info);
		if ((info & 1) == 0)
			continue;
		uint32 slot = (info >> 4) & 0x7f;
		uint32 value = load(&stamp.wait_value);
		pending++;
		AgxFile* file;
		AgxUserQueue* queue;
		AgxWorkQueue* wq;
		bool owned = _FindEventOwner(slot, file, queue, wq);
		bool guilty = false;
		if (owned) {
			if (faultVmSlot >= 0)
				guilty = queue->vm->vm.slot == faultVmSlot;
			else if (culpritSlot >= 0)
				guilty = (int32)slot == culpritSlot;
			else
				guilty = true;	// nothing tells which: all that waited
			bool compute = wq == &queue->rq->comp;
			uint32 failed = 0;
			for (AgxJob* job = queue->head; job != NULL; job = job->next) {
				if (compute ? !job->has_compute : !job->has_render)
					continue;
				uint32 jobValue = wq == &queue->rq->vtx ? job->vtx_value
					: wq == &queue->rq->frag ? job->frag_value
					: job->comp_value;
				if (event_delta(jobValue, value) > 0)
					break;
				if (job->fence->error == B_OK) {
					job->fence->error = guilty ? error : ECANCELED;
					failed++;
				}
			}
			if (guilty)
				_LoseQueue(file, queue, error);
			TRACE_ALWAYS("  pending: slot %" B_PRIu32 " (queue %" B_PRIu32
				" of team %" B_PRId32 ") at %#" B_PRIx32 ": %" B_PRIu32
				" jobs failed%s\n", slot, queue->id, file->team, value, failed,
				guilty ? ", the culprit" : "");
		} else {
			TRACE_ALWAYS("  pending: slot %" B_PRIu32 " at %#" B_PRIx32 ", no "
				"queue of ours\n", slot, value);
		}
		store(&stamp.info, (uint32)0);
		store(&stamp.wait_value, (uint32)0);
	}
	// a fault names its VM: its queues are the culprits even where no
	// stamp was pending any more
	if (faultVmSlot >= 0) {
		for (AgxFile* file = fFiles; file != NULL; file = file->next) {
			for (uint32 i = 0; i < file->queue_count; i++) {
				AgxUserQueue* queue = file->queues[i];
				if (queue != NULL && queue->vm->vm.slot == faultVmSlot
					&& queue->in_flight > 0)
					_LoseQueue(file, queue, error);
			}
		}
	}
	memory_sync();
	return pending;
}


/*!	A submission that does not go to the GPU (the GPU is lost, or its
	queue): its output sync objects still get a fence, signaled with the
	error, so that nothing waits for it for ever (Mesa's waits on the
	batch, the other contexts' on the screen's timeline).
*/
void
AppleAGX::_RefuseSubmission(AgxFile* file, const drm_asahi_sync* syncs,
	uint32 inCount, uint32 count, status_t error)
{
	fRefusedSubmissions++;
	AgxFence* fence = fence_create();
	if (fence == NULL)
		return;
	fence->signaled = true;
	fence->error = error;
	for (uint32 i = inCount; i < count; i++) {
		AgxSyncobj* syncobj = lookup_handle(file->syncobjs,
			file->syncobj_count, syncs[i].handle);
		if (syncobj == NULL)
			continue;
		if (syncs[i].sync_type == DRM_ASAHI_SYNC_SYNCOBJ)
			syncobj_replace(syncobj, fence);
		else
			syncobj_add_point(syncobj, syncs[i].timeline_value, fence);
	}
	fence_put(fence);
	fChanged.NotifyAll();
}


//	#pragma mark - user time stamps


/*!	file.rs / queue/common.rs, get_timestamp_object(): the time stamp
	objects a command names (handle 0: none), each referenced for the job;
	bit n of \a _mask for the n-th.
*/
status_t
AppleAGX::_ResolveTimestamps(AgxFile* file,
	const drm_asahi_timestamp* const* stamps, uint32 count,
	AgxTimestampObject** targets, uint64* offsets, uint32& _mask)
{
	_mask = 0;
	for (uint32 i = 0; i < count; i++) {
		if (stamps[i]->handle == 0)
			continue;
		AgxTimestampObject* object = lookup_handle(file->objects,
			file->object_count, stamps[i]->handle);
		status_t status = object == NULL ? ENOENT
			: stamps[i]->offset > object->size - 8 || object->size < 8
				? ERANGE : B_OK;
		if (status != B_OK) {
			for (uint32 j = 0; j < i; j++) {
				if (targets[j] != NULL)
					_PutTimestampObject(file, targets[j]);
				targets[j] = NULL;
			}
			_mask = 0;
			return status;
		}
		object->refs++;
		targets[i] = object;
		offsets[i] = stamps[i]->offset;
		_mask |= 1u << i;
	}
	return B_OK;
}


void
AppleAGX::_PutTimestampObject(AgxFile* file, AgxTimestampObject* object)
{
	if (--object->refs > 0)
		return;
	_ReleaseBo(file, object->bo);
	free(object);
}


/*!	A job's user time stamps, which the firmware wrote into the job's own
	object (_SubmitRender(): in its window for them), copied into the
	buffers the user named (\a copy: the job ended well), the objects let
	go. The firmware writes nanoseconds (the CPU's 24 MHz counter scaled,
	GET_TIME's time base): measured on the M1 iMac, the values are the
	counter's ticks times 125 / 3 (its own time stamps, which the driver
	asks for in every command, are ticks).
*/
void
AppleAGX::_FinishUserTimestamps(AgxFile* file, AgxRenderJob& job, bool copy)
{
	const uint64* written = (const uint64*)job.user_ts.cpu;
	for (uint32 i = 0; i < 4; i++) {
		AgxTimestampObject* object = job.user_ts_targets[i].object;
		if (object == NULL)
			continue;
		job.user_ts_targets[i].object = NULL;
		if (copy && written != NULL && object->bo->memory != NULL) {
			uint64 value = load(&written[i]);
			fTimestampsWritten++;
			if (fTrace) {
				TRACE_ALWAYS("user time stamp %" B_PRIu32 ": %" B_PRIu64
					" ns\n", i, value);
			}
			memcpy(object->bo->memory->address + object->offset
				+ job.user_ts_targets[i].offset, &value, sizeof(value));
		}
		_PutTimestampObject(file, object);
	}
}


//!	The sequence number of the file's oldest job in flight (or the next).
uint64
AppleAGX::_OldestJob(AgxFile* file)
{
	uint64 oldest = file->next_seq;
	for (uint32 i = 0; i < file->queue_count; i++) {
		AgxUserQueue* queue = file->queues[i];
		if (queue != NULL && queue->head != NULL && queue->head->seq < oldest)
			oldest = queue->head->seq;
	}
	return oldest;
}


void
AppleAGX::_FreeDeferred(AgxFile* file, bool all)
{
	if (file->deferred == NULL)
		return;
	uint64 oldest = _OldestJob(file);
	AgxDeferredFree** link = &file->deferred;
	while (*link != NULL) {
		AgxDeferredFree* entry = *link;
		if (all || entry->before_seq <= oldest) {
			*link = entry->next;
			agx_memory_free(entry->memory);
			free(entry);
		} else
			link = &entry->next;
	}
}


/*!	Waits for a fence or a sync object to change, or until \a deadline (at
	most 10 ms: the stamps are looked at then too). The lock is released
	meanwhile.
*/
status_t
AppleAGX::_WaitForChange(bigtime_t deadline)
{
	bigtime_t until = system_time() + 10000;
	if (deadline != B_INFINITE_TIMEOUT && deadline < until)
		until = deadline;
	ConditionVariableEntry entry;
	fChanged.Add(&entry);
	mutex_unlock(&fLock);
	status_t status = entry.Wait(B_ABSOLUTE_TIMEOUT | B_CAN_INTERRUPT, until);
	mutex_lock(&fLock);
	if (status == B_INTERRUPTED)
		return EINTR;
	return B_OK;
}


//	#pragma mark - buffers, VMs


//!	One reference less; the last one frees the memory, once no job of the
//!	file submitted before can use it any more.
void
AppleAGX::_ReleaseBo(AgxFile* file, AgxBo* bo)
{
	if (--bo->refs > 0)
		return;
	if (bo->frame_buffer) {
		// nothing of it is ours to free
		free(bo);
		return;
	}
	if (_OldestJob(file) < file->next_seq) {
		AgxDeferredFree* entry
			= (AgxDeferredFree*)malloc(sizeof(AgxDeferredFree));
		if (entry != NULL) {
			entry->memory = bo->memory;
			entry->size = bo->size;
			entry->before_seq = file->next_seq;
			entry->next = file->deferred;
			file->deferred = entry;
			free(bo);
			return;
		}
		// rather leaked than reused under the GPU
		TRACE_ALWAYS("buffer of %" B_PRIu64 " bytes leaked\n", bo->size);
		free(bo);
		return;
	}
	agx_memory_free(bo->memory);
	free(bo);
}


/*!	file.rs, do_gem_unbind() and the GPU VM manager's split: whatever is
	bound in the range goes, mappings reaching out of it keep their rest.
*/
status_t
AppleAGX::_UnbindRange(AgxFile* file, AgxUserVm* vm, uint64 start,
	uint64 size)
{
	uint64 end = start + size;
	bool unmapped = false;
	// the first mapping that may reach into the range: the last one
	// starting at or before it (they do not overlap), else the first after
	AgxMapping* mapping = vm->mappings.FindClosest(start, true);
	if (mapping == NULL)
		mapping = vm->mappings.LeftMost();
	else if (mapping->gpu + mapping->size <= start)
		mapping = vm->mappings.Next(mapping);
	while (mapping != NULL && mapping->gpu < end) {
		AgxMapping* next = vm->mappings.Next(mapping);
		uint64 mappingEnd = mapping->gpu + mapping->size;
		uint64 cutStart = max_c(start, mapping->gpu);
		uint64 cutEnd = min_c(end, mappingEnd);
		vm->vm.table->Unmap(cutStart, cutEnd - cutStart);
		unmapped = true;

		bool keepLeft = mapping->gpu < cutStart;
		bool keepRight = cutEnd < mappingEnd;
		if (keepLeft && keepRight) {
			AgxMapping* right = (AgxMapping*)malloc(sizeof(AgxMapping));
			mapping->size = cutStart - mapping->gpu;
			if (right == NULL) {
				// the right part stays mapped without a record: it goes
				// with the VM
				mapping = next;
				continue;
			}
			right->gpu = cutEnd;
			right->size = mappingEnd - cutEnd;
			right->bo = mapping->bo;
			right->offset = mapping->offset;
			if (!mapping->single_page)
				right->offset += cutEnd - mapping->gpu;
			right->prot = mapping->prot;
			right->single_page = mapping->single_page;
			mapping->bo->refs++;
			mapping->bo->bound++;
			vm->mappings.Insert(right);
		} else if (keepLeft) {
			mapping->size = cutStart - mapping->gpu;
		} else if (keepRight) {
			// its key grows within its own old range: the order stays
			if (!mapping->single_page)
				mapping->offset += cutEnd - mapping->gpu;
			mapping->size = mappingEnd - cutEnd;
			mapping->gpu = cutEnd;
		} else {
			vm->mappings.Remove(mapping);
			mapping->bo->bound--;
			_ReleaseBo(file, mapping->bo);
			free(mapping);
		}
		mapping = next;
	}
	if (unmapped && vm->vm.slot >= 0)
		tlbi_asid(vm->vm.slot);
	return B_OK;
}


//!	file.rs, do_gem_bind(): what is there is replaced.
status_t
AppleAGX::_BindRange(AgxFile* file, AgxUserVm* vm,
	const drm_asahi_gem_bind_op& op)
{
	if (((op.addr | op.range | op.offset) & AGX_UAT_PAGE_MASK) != 0
		|| (op.flags & ~(DRM_ASAHI_BIND_READ | DRM_ASAHI_BIND_WRITE
			| DRM_ASAHI_BIND_SINGLE_PAGE)) != 0
		|| op.range == 0)
		return EINVAL;
	bool singlePage = (op.flags & DRM_ASAHI_BIND_SINGLE_PAGE) != 0;
	AgxBo* bo = lookup_handle(file->bos, file->bo_count, op.handle);
	if (bo == NULL)
		return ENOENT;
	uint64 end = op.addr + op.range;
	uint64 accessed = singlePage ? AGX_UAT_PAGE_SIZE : op.range;
	if (end < op.addr || op.offset + accessed < op.offset
		|| op.offset + accessed > bo->size)
		return EINVAL;
	if (op.addr < VM_USER_START || end > VM_USER_END)
		return EINVAL;
	if (end > vm->kernel_start && op.addr < vm->kernel_end)
		return EINVAL;

	uint64 prot;
	uint32 rw = op.flags & (DRM_ASAHI_BIND_READ | DRM_ASAHI_BIND_WRITE);
	if (rw == (DRM_ASAHI_BIND_READ | DRM_ASAHI_BIND_WRITE))
		prot = AGX_PROT_GPU_SHARED_RW;
	else if (rw == DRM_ASAHI_BIND_READ)
		prot = AGX_PROT_GPU_SHARED_RO;
	else if (rw == DRM_ASAHI_BIND_WRITE)
		prot = AGX_PROT_GPU_SHARED_WO;
	else
		return EINVAL;

	AgxMapping* mapping = (AgxMapping*)malloc(sizeof(AgxMapping));
	if (mapping == NULL)
		return ENOMEM;
	_UnbindRange(file, vm, op.addr, op.range);

	status_t status = B_OK;
	if (singlePage) {
		for (uint64 offset = 0; status == B_OK && offset < op.range;
				offset += AGX_UAT_PAGE_SIZE) {
			status = _MapBo(vm, op.addr + offset, bo, op.offset,
				AGX_UAT_PAGE_SIZE, prot);
			if (status != B_OK)
				vm->vm.table->Unmap(op.addr, offset);
		}
	} else
		status = _MapBo(vm, op.addr, bo, op.offset, op.range, prot);
	if (status != B_OK) {
		free(mapping);
		TRACE_ALWAYS("bind of %#" B_PRIx64 "+%#" B_PRIx64 ": %s\n", op.addr,
			op.range, strerror(status));
		return status == B_NO_MEMORY ? ENOMEM : status;
	}
	mapping->gpu = op.addr;
	mapping->size = op.range;
	mapping->bo = bo;
	mapping->offset = op.offset;
	mapping->prot = prot;
	mapping->single_page = singlePage;
	vm->mappings.Insert(mapping);
	bo->refs++;
	bo->bound++;
	return B_OK;
}


/*!	[\a offset, \a offset + \a size) of a buffer at \a address of a VM:
	its runs one by one (agx_memory.h); all or nothing.
*/
status_t
AppleAGX::_MapBo(AgxUserVm* vm, uint64 address, AgxBo* bo, uint64 offset,
	uint64 size, uint64 prot)
{
	if (bo->memory == NULL)
		return vm->vm.table->Map(address, bo->physical + offset, size, prot);
	uint64 done = 0;
	while (done < size) {
		uint64 contiguous;
		phys_addr_t physical = agx_memory_physical(bo->memory, offset + done,
			&contiguous);
		if (contiguous == 0) {
			vm->vm.table->Unmap(address, done);
			return B_BAD_VALUE;
		}
		uint64 length = min_c(contiguous, size - done);
		status_t status = vm->vm.table->Map(address + done, physical, length,
			prot);
		if (status != B_OK) {
			vm->vm.table->Unmap(address, done);
			return status;
		}
		done += length;
	}
	return B_OK;
}


//!	file.rs, unbind_gem_object(): a closed handle's mappings in every VM.
void
AppleAGX::_DropBoMappings(AgxFile* file, AgxBo* bo)
{
	// Mesa unbinds its buffers before it closes them: nothing to look for
	for (uint32 i = 0; bo->bound > 0 && i < file->vm_count; i++) {
		AgxUserVm* vm = file->vms[i];
		if (vm == NULL)
			continue;
		bool unmapped = false;
		AgxMappingTree::Iterator iterator = vm->mappings.GetIterator();
		while (AgxMapping* mapping = iterator.Next()) {
			if (mapping->bo != bo)
				continue;
			vm->vm.table->Unmap(mapping->gpu, mapping->size);
			unmapped = true;
			iterator.Remove();
			bo->bound--;
			_ReleaseBo(file, bo);
				// the handle's reference keeps it
			free(mapping);
			if (bo->bound == 0)
				break;
		}
		if (unmapped && vm->vm.slot >= 0)
			tlbi_asid(vm->vm.slot);
	}
}


//!	A VM whose handle is gone, taken down when its last queue is.
void
AppleAGX::_PutUserVm(AgxFile* file, AgxUserVm* vm)
{
	if (!vm->destroyed || vm->queues > 0)
		return;
	while (AgxMapping* mapping = vm->mappings.LeftMost()) {
		vm->mappings.Remove(mapping);
		vm->vm.table->Unmap(mapping->gpu, mapping->size);
		mapping->bo->bound--;
		_ReleaseBo(file, mapping->bo);
		free(mapping);
	}
	_DestroyVm(vm->vm);
	delete vm;
}


//	#pragma mark - queues


status_t
AppleAGX::_WaitQueueIdle(AgxUserQueue* queue, bigtime_t timeout)
{
	bigtime_t deadline = system_time() + timeout;
	while (true) {
		_RetireJobs();
		if (queue->in_flight == 0)
			return B_OK;
		if (fState == STATE_CRASHED)
			return ENODEV;
		if (system_time() >= deadline)
			return B_TIMED_OUT;
		// not interruptible: a dying team's last thread comes here
		bigtime_t until = min_c(deadline, system_time() + 10000);
		ConditionVariableEntry entry;
		fChanged.Add(&entry);
		mutex_unlock(&fLock);
		entry.Wait(B_ABSOLUTE_TIMEOUT, until);
		mutex_lock(&fLock);
	}
}


//!	An idle queue (or one the GPU never finished: then it is leaked).
void
AppleAGX::_DestroyUserQueue(AgxFile* file, AgxUserQueue* queue)
{
	AgxUserVm* vm = queue->vm;
	if (queue->in_flight > 0 || (fState == STATE_CRASHED && queue->used)) {
		TRACE_ALWAYS("queue %" B_PRIu32 ": %" B_PRIu32 " jobs never finished;"
			" its memory is left to the GPU\n", queue->id, queue->in_flight);
		// the VM and everything mapped stays too
		vm->queues = INT32_MAX / 2;
		return;
	}
	_DestroyRenderQueue(*queue->rq);
	delete queue->rq;
	delete queue;
	vm->queues--;
	_PutUserVm(file, vm);
}


//	#pragma mark - submission


/*!	queue/mod.rs, submit(): the input fences waited for, then each render
	command to the firmware, with the attachments set before it; the job's
	fence goes into the output sync objects.
*/
status_t
AppleAGX::_Submit(AgxFile* file, drm_asahi_submit& args)
{
	if (args.flags != 0 || args.pad != 0)
		return EINVAL;
	uint32 syncCount = args.in_sync_count + args.out_sync_count;
	if (syncCount > MAX_SYNCS || args.in_sync_count > MAX_SYNCS
		|| args.out_sync_count > MAX_SYNCS
		|| args.cmdbuf_size == 0 || args.cmdbuf_size > MAX_CMDBUF_SIZE)
		return EINVAL;
	if (lookup_handle(file->queues, file->queue_count, args.queue_id) == NULL)
		return ENOENT;

	drm_asahi_sync syncs[MAX_SYNCS];
	status_t status = copy_from_user(syncs, args.syncs,
		syncCount * sizeof(drm_asahi_sync));
	if (status != B_OK)
		return status;
	uint8* commands = (uint8*)malloc(args.cmdbuf_size);
	if (commands == NULL)
		return ENOMEM;
	MemoryDeleter commandsDeleter(commands);
	status = copy_from_user(commands, args.cmdbuf, args.cmdbuf_size);
	if (status != B_OK)
		return status;

	// the sync objects (file.rs, SyncItem::parse_array())
	AgxFence* inFences[MAX_SYNCS];
	uint32 inFenceCount = 0;
	struct FencesPutter {
		AgxFence** fences;
		uint32& count;
		~FencesPutter()
		{
			for (uint32 i = 0; i < count; i++)
				fence_put(fences[i]);
		}
	} fencesPutter = { inFences, inFenceCount };
	for (uint32 i = 0; i < syncCount; i++) {
		const drm_asahi_sync& sync = syncs[i];
		if (sync.sync_type != DRM_ASAHI_SYNC_SYNCOBJ
			&& sync.sync_type != DRM_ASAHI_SYNC_TIMELINE_SYNCOBJ)
			return EINVAL;
		if (sync.sync_type == DRM_ASAHI_SYNC_SYNCOBJ
			&& sync.timeline_value != 0)
			return EINVAL;
		AgxSyncobj* syncobj = lookup_handle(file->syncobjs,
			file->syncobj_count, sync.handle);
		if (syncobj == NULL)
			return ENOENT;
		if (i >= args.in_sync_count)
			continue;
		bool submitted, signaled;
		AgxFence* fence;
		syncobj_state(syncobj, sync.sync_type == DRM_ASAHI_SYNC_SYNCOBJ
			? 0 : sync.timeline_value, submitted, signaled, fence);
		if (!submitted)
			return EINVAL;
		if (!signaled)
			inFences[inFenceCount++] = fence_get(fence);
	}

	// the commands: counted first (queue/mod.rs)
	uint32 renders = 0, computes = 0;
	for (uint32 offset = 0; offset < args.cmdbuf_size;) {
		drm_asahi_cmd_header header;
		if (offset + sizeof(header) > args.cmdbuf_size)
			return EINVAL;
		memcpy(&header, commands + offset, sizeof(header));
		offset += sizeof(header);
		if (offset + header.size > args.cmdbuf_size)
			return EINVAL;
		offset += header.size;
		switch (header.cmd_type) {
			case DRM_ASAHI_CMD_RENDER:
				renders++;
				break;
			case DRM_ASAHI_CMD_COMPUTE:
				computes++;
				break;
			case DRM_ASAHI_SET_VERTEX_ATTACHMENTS:
			case DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS:
			case DRM_ASAHI_SET_COMPUTE_ATTACHMENTS:
				if (header.size % sizeof(drm_asahi_attachment) != 0
					|| header.size / sizeof(drm_asahi_attachment)
						> AGX_MAX_ATTACHMENTS)
					return EINVAL;
				break;
			default:
				return EINVAL;
		}
	}
	uint32 commandCount = renders + computes;
	if (commandCount == 0 || commandCount > MAX_COMMANDS_PER_SUBMISSION)
		return EINVAL;

	// a lost GPU or a lost queue: nothing more goes out
	{
		AgxUserQueue* queue = lookup_handle(file->queues, file->queue_count,
			args.queue_id);
		status_t refused = fState != STATE_INITIALIZED ? ENODEV
			: queue->lost;
		if (refused != B_OK) {
			_RefuseSubmission(file, syncs, args.in_sync_count, syncCount,
				refused);
			return refused;
		}
	}

	// the input fences and room in the rings (the firmware's own work
	// only: they come)
	bigtime_t deadline = system_time() + FENCE_TIMEOUT;
	AgxUserQueue* queue;
	while (true) {
		_RetireJobs();
		queue = lookup_handle(file->queues, file->queue_count,
			args.queue_id);
		if (queue == NULL)
			return ENOENT;
		// the GPU or the queue may have been lost while this waited
		status_t refused = fState != STATE_INITIALIZED ? ENODEV
			: queue->lost;
		if (refused != B_OK) {
			_RefuseSubmission(file, syncs, args.in_sync_count, syncCount,
				refused);
			return refused;
		}
		bool ready = true;
		for (uint32 i = 0; i < inFenceCount; i++) {
			if (!fence_done(inFences[i]))
				ready = false;
		}
		if (_RingFree(queue->rq->vtx) < 4 * renders + 1
			|| _RingFree(queue->rq->frag) < 2 * renders + 1
			|| _RingFree(queue->rq->comp) < 3 * computes + 1)
			ready = false;
		if (ready)
			break;
		if (system_time() >= deadline) {
			TRACE_ALWAYS("submit: input fences or the rings did not come "
				"free in %" B_PRId64 " s\n", (int64)(FENCE_TIMEOUT / 1000000));
			return ETIME;
		}
		status = _WaitForChange(deadline);
		if (status != B_OK)
			return status;
	}

	AgxJob* job = (AgxJob*)calloc(1, sizeof(AgxJob));
	AgxRenderJob* renderJobs = (AgxRenderJob*)calloc(commandCount,
		sizeof(AgxRenderJob));
	AgxFence* fence = fence_create();
	if (job == NULL || renderJobs == NULL || fence == NULL) {
		free(job);
		free(renderJobs);
		free(fence);
		return ENOMEM;
	}
	job->renders = renderJobs;
	job->fence = fence;

	drm_asahi_attachment vertexAttachments[AGX_MAX_ATTACHMENTS];
	drm_asahi_attachment fragmentAttachments[AGX_MAX_ATTACHMENTS];
	drm_asahi_attachment computeAttachments[AGX_MAX_ATTACHMENTS];
	uint32 vertexCount = 0, fragmentCount = 0, computeCount = 0;

	// queue/mod.rs: what explicit barriers can wait for: index 0 is the
	// work of earlier submissions (if any is left), n the n-th render
	// (fragment) or compute command of this one
	// the lab's deliberate failures (agx_tool inject, "inject_*_after")
	uint32 inject = APPLE_AGX_INJECT_NONE;
	if (renders > 0) {
		if (fInjectAfter[0] != 0 && fJobsSubmitted + 1 >= fInjectAfter[0]) {
			inject = APPLE_AGX_INJECT_TIMEOUT;
			fInjectAfter[0] = 0;
		} else if (fInjectAfter[1] != 0
			&& fJobsSubmitted + 1 >= fInjectAfter[1]) {
			inject = APPLE_AGX_INJECT_CRASH;
			fInjectAfter[1] = 0;
		} else if (fInjectKind != APPLE_AGX_INJECT_NONE
			&& fJobsSubmitted >= fInjectAtJob
			&& (fInjectTeam < 0 || fInjectTeam == file->team)) {
			inject = fInjectKind;
			fInjectKind = APPLE_AGX_INJECT_NONE;
		}
	}

	struct Event {
		bool valid;
		uint32 value;
	};
	Event renderEvents[MAX_COMMANDS_PER_SUBMISSION + 1];
	Event computeEvents[MAX_COMMANDS_PER_SUBMISSION + 1];
	uint32 renderEventCount = 1, computeEventCount = 1;
	{
		AgxRenderQueue& rq = *queue->rq;
		renderEvents[0].value = rq.frag.event_value;
		renderEvents[0].valid = !_StampReached(rq.frag, rq.frag.event_value);
		computeEvents[0].value = rq.comp.event_value;
		computeEvents[0].valid = !_StampReached(rq.comp, rq.comp.event_value);
	}
	status = B_OK;
	for (uint32 offset = 0; status == B_OK && offset < args.cmdbuf_size;) {
		drm_asahi_cmd_header header;
		memcpy(&header, commands + offset, sizeof(header));
		offset += sizeof(header);
		const uint8* body = commands + offset;
		offset += header.size;
		switch (header.cmd_type) {
			case DRM_ASAHI_SET_VERTEX_ATTACHMENTS:
			case DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS:
			{
				uint32 count = header.size / sizeof(drm_asahi_attachment);
				drm_asahi_attachment* list
					= header.cmd_type == DRM_ASAHI_SET_VERTEX_ATTACHMENTS
						? vertexAttachments : fragmentAttachments;
				memcpy(list, body, count * sizeof(drm_asahi_attachment));
				for (uint32 i = 0; i < count; i++) {
					if (list[i].flags != 0 || list[i].pad != 0)
						status = EINVAL;
				}
				if (header.cmd_type == DRM_ASAHI_SET_VERTEX_ATTACHMENTS)
					vertexCount = count;
				else
					fragmentCount = count;
				break;
			}
			case DRM_ASAHI_SET_COMPUTE_ATTACHMENTS:
			{
				computeCount = header.size / sizeof(drm_asahi_attachment);
				memcpy(computeAttachments, body,
					computeCount * sizeof(drm_asahi_attachment));
				for (uint32 i = 0; i < computeCount; i++) {
					if (computeAttachments[i].flags != 0
						|| computeAttachments[i].pad != 0)
						status = EINVAL;
				}
				break;
			}
			case DRM_ASAHI_CMD_RENDER:
			case DRM_ASAHI_CMD_COMPUTE:
			{
				// the explicit barriers
				AgxRenderQueue& rq = *queue->rq;
				AgxWait waits[2];
				uint32 waitCount = 0;
				if (header.vdm_barrier != DRM_ASAHI_BARRIER_NONE) {
					if (header.vdm_barrier >= renderEventCount) {
						status = EINVAL;
						break;
					}
					const Event& event = renderEvents[header.vdm_barrier];
					if (event.valid) {
						waits[waitCount].slot = rq.frag.event_slot;
						waits[waitCount].fw_stamp = fFwStamps.gpu
							+ rq.frag.event_slot * sizeof(uint32);
						waits[waitCount].value = event.value;
						waitCount++;
					}
				}
				if (header.cdm_barrier != DRM_ASAHI_BARRIER_NONE) {
					if (header.cdm_barrier >= computeEventCount) {
						status = EINVAL;
						break;
					}
					const Event& event = computeEvents[header.cdm_barrier];
					if (event.valid) {
						waits[waitCount].slot = rq.comp.event_slot;
						waits[waitCount].fw_stamp = fFwStamps.gpu
							+ rq.comp.event_slot * sizeof(uint32);
						waits[waitCount].value = event.value;
						waitCount++;
					}
				}
				status = _BindVm(queue->vm->vm);
				if (status != B_OK)
					break;
				AgxRenderJob& renderJob = renderJobs[job->render_count];
				if (header.cmd_type == DRM_ASAHI_CMD_COMPUTE) {
					drm_asahi_cmd_compute compute = {};
					memcpy(&compute, body, min_c((size_t)header.size,
						sizeof(compute)));
					// user time stamps (file.rs, get_timestamp_object())
					const drm_asahi_timestamp* stamps[2] = {
						&compute.ts.start, &compute.ts.end };
					AgxTimestampObject* targets[4] = {};
					uint64 offsets[4] = {};
					uint32 mask = 0;
					status = _ResolveTimestamps(file, stamps, 2, targets,
						offsets, mask);
					if (status != B_OK)
						break;
					memset(&compute.ts, 0, sizeof(compute.ts));
					status = _SubmitCompute(rq, compute, computeAttachments,
						computeCount, renderJob, waits, waitCount, mask);
					for (uint32 t = 0; t < 2; t++) {
						renderJob.user_ts_targets[t].object = targets[t];
						renderJob.user_ts_targets[t].offset = offsets[t];
					}
					if (status != B_OK) {
						_FinishUserTimestamps(file, renderJob, false);
						_FinishRender(renderJob);
						TRACE_ALWAYS("submit: compute %" B_PRIu32 " of %"
							B_PRIu32 ": %s\n", job->render_count + 1,
							commandCount, strerror(status));
						break;
					}
					job->comp_value = renderJob.comp_value;
					job->comp_wptr = renderJob.comp_wptr;
					job->has_compute = true;
					computeEvents[computeEventCount].valid = true;
					computeEvents[computeEventCount].value
						= renderJob.comp_value;
					computeEventCount++;
					job->render_count++;
					break;
				}
				// shorter is allowed: the rest is zero (asahi_drm.h)
				drm_asahi_cmd_render render = {};
				memcpy(&render, body, min_c((size_t)header.size,
					sizeof(render)));
				// user time stamps (timer queries): written by the firmware
				// into an object of the job, copied when it is done
				const drm_asahi_timestamp* stamps[4] = { &render.ts_vtx.start,
					&render.ts_vtx.end, &render.ts_frag.start,
					&render.ts_frag.end };
				AgxTimestampObject* targets[4] = {};
				uint64 offsets[4] = {};
				uint32 mask = 0;
				status = _ResolveTimestamps(file, stamps, 4, targets, offsets,
					mask);
				if (status != B_OK)
					break;
				memset(&render.ts_vtx, 0, sizeof(render.ts_vtx));
				memset(&render.ts_frag, 0, sizeof(render.ts_frag));
				uint64 crashItem = 0;
				if (inject == APPLE_AGX_INJECT_TIMEOUT) {
					// a vertex stream where the VM has nothing (soft faults:
					// the GPU reads zeros and hangs; hard: it faults)
					static const uint64 kCandidates[] = { 0x3e00000000ULL,
						0x5e00000000ULL, 0x6e00000000ULL, 0x1e00000000ULL };
					for (uint32 c = 0; c < B_COUNT_OF(kCandidates); c++) {
						uint64 address = kCandidates[c];
						if (queue->vm->vm.table->Lookup(address) != 0
							|| (address + AGX_UAT_PAGE_SIZE
									> queue->vm->kernel_start
								&& address < queue->vm->kernel_end))
							continue;
						render.vdm_ctrl_stream_base = address;
						fInjected++;
						TRACE_ALWAYS("lab: the vertex stream of a render of "
							"team %" B_PRId32 " (queue %" B_PRIu32 ") at %#"
							B_PRIx64 ", where nothing is mapped\n",
							file->team, queue->id, address);
						break;
					}
					inject = APPLE_AGX_INJECT_NONE;
				} else if (inject == APPLE_AGX_INJECT_CRASH) {
					// the end of the firmware-private heap's range, never
					// mapped (agx_driver.h): the firmware reads its work
					// item there
					crashItem = kIovaGpuRO - 0x100000;
					fInjected++;
					TRACE_ALWAYS("lab: the vertex work item of a render of "
						"team %" B_PRId32 " (queue %" B_PRIu32 ") at %#"
						B_PRIx64 ", where nothing is mapped: the firmware "
						"will crash\n", file->team, queue->id, crashItem);
					inject = APPLE_AGX_INJECT_NONE;
				}
				status = _SubmitRender(rq, render, vertexAttachments,
					vertexCount, fragmentAttachments, fragmentCount,
					renderJob, true, waits, waitCount, crashItem, mask);
				for (uint32 t = 0; t < 4; t++) {
					renderJob.user_ts_targets[t].object = targets[t];
					renderJob.user_ts_targets[t].offset = offsets[t];
				}
				if (status != B_OK) {
					_FinishUserTimestamps(file, renderJob, false);
					_FinishRender(renderJob);
					TRACE_ALWAYS("submit: render %" B_PRIu32 " of %" B_PRIu32
						" (%ux%u): %s\n", job->render_count + 1, commandCount,
						render.width_px, render.height_px, strerror(status));
					break;
				}
				job->vtx_value = renderJob.vtx_value;
				job->frag_value = renderJob.frag_value;
				job->vtx_wptr = renderJob.vtx_wptr;
				job->frag_wptr = renderJob.frag_wptr;
				job->has_render = true;
				job->renders_only++;
				renderEvents[renderEventCount].valid = true;
				renderEvents[renderEventCount].value = renderJob.frag_value;
				renderEventCount++;
				job->render_count++;
				break;
			}
		}
	}

	if (job->render_count == 0) {
		free(renderJobs);
		free(job);
		fence_put(fence);
		return status == B_BAD_VALUE ? EINVAL : status;
	}

	// in flight (what went out of a submission that failed half way too)
	job->seq = file->next_seq++;
	job->submitted = system_time();
	if (queue->tail != NULL)
		queue->tail->next = job;
	else
		queue->head = job;
	queue->tail = job;
	queue->in_flight++;
	queue->used = true;
	if (fJobsInFlight++ == 0)
		fLastProgress = job->submitted;
	fJobsSubmitted++;

	for (uint32 i = args.in_sync_count; i < syncCount; i++) {
		AgxSyncobj* syncobj = lookup_handle(file->syncobjs,
			file->syncobj_count, syncs[i].handle);
		if (syncobj == NULL)
			continue;
		if (syncs[i].sync_type == DRM_ASAHI_SYNC_SYNCOBJ)
			syncobj_replace(syncobj, fence);
		else
			syncobj_add_point(syncobj, syncs[i].timeline_value, fence);
	}
	fChanged.NotifyAll();
	return status == B_BAD_VALUE ? EINVAL : status;
}


//	#pragma mark - sync object requests


/*!	Waits until all (\a waitAll) or any of the sync objects' points are
	signaled (or have a fence, WAIT_AVAILABLE). Under the lock.
*/
status_t
AppleAGX::_SyncobjWait(AgxFile* file, const uint32* handles,
	const uint64* points, uint32 count, uint32 flags, bigtime_t deadline,
	uint32* _first)
{
	bool waitAll = (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL) != 0;
	bool forSubmit = (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT) != 0;
	bool available = (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE) != 0;

	// Mesa's Vulkan runtime waits with WAIT_FOR_SUBMIT, its GL driver never
	// does (and asserts on a failed wait). A Vulkan program is told here
	// that its work is lost (the GPU, one of its queues, or the job it
	// waits for): vkWaitForFences() then fails, and the program learns of
	// it before its next vkQueueSubmit(), which honeykrisp does not
	// survive when the submission is refused (airos-works/haiku#332).
	bool reportLoss = forSubmit && !available;

	while (true) {
		_RetireJobs();
		if (reportLoss) {
			status_t lost = _FileLoss(file);
			if (lost != B_OK)
				return lost;
		}
		uint32 done = 0, first = count;
		bool failed = false;
		for (uint32 i = 0; i < count; i++) {
			AgxSyncobj* syncobj = lookup_handle(file->syncobjs,
				file->syncobj_count, handles[i]);
			if (syncobj == NULL)
				return EINVAL;
			bool submitted, signaled;
			AgxFence* fence;
			syncobj_state(syncobj, points != NULL ? points[i] : 0, submitted,
				signaled, fence);
			if (!submitted && !forSubmit)
				return EINVAL;
			bool ready = available ? submitted : signaled;
			if (ready) {
				done++;
				if (first == count)
					first = i;
			}
			if (fence != NULL && fence->signaled && fence->error != B_OK)
				failed = true;
		}
		if ((waitAll && done == count) || (!waitAll && done > 0)) {
			if (_first != NULL)
				*_first = first == count ? 0 : first;
			// a job that ended in failure did not do its work
			return reportLoss && failed ? ECANCELED : B_OK;
		}
		if (fState != STATE_INITIALIZED)
			return ENODEV;
		if (deadline != B_INFINITE_TIMEOUT && system_time() >= deadline)
			return ETIME;
		status_t status = _WaitForChange(deadline);
		if (status != B_OK)
			return status;
	}
}


template<typename T> static status_t
copy_array(T*& array, uint64 userAddress, uint32 count)
{
	array = (T*)malloc(max_c(1, count) * sizeof(T));
	if (array == NULL)
		return ENOMEM;
	status_t status = copy_from_user(array, userAddress, count * sizeof(T));
	if (status != B_OK) {
		free(array);
		array = NULL;
	}
	return status;
}


//	#pragma mark - requests


status_t
AppleAGX::_GetParams(drm_asahi_get_params& args)
{
	if (args.param_group != 0 || args.pad != 0)
		return EINVAL;
	drm_asahi_params_global params = {};
	params.gpu_generation = fId.gpu_gen;
	params.gpu_variant = (uint32)fId.gpu_variant;
	// GpuRevisionID (A0 = 1 ... C1 = 6) as GpuRevision, in BCD
	static const uint32 kRevisions[] = { 0, 0x00, 0x01, 0x10, 0x11, 0x20, 0x21 };
	params.gpu_revision = fId.gpu_rev_id < B_COUNT_OF(kRevisions)
		? kRevisions[fId.gpu_rev_id] : 0;
	params.chip_id = AGX_T8103_CHIP_ID;
	params.num_dies = 1;
	params.num_clusters_total = fId.num_clusters;
	params.num_cores_per_cluster = fId.num_cores;
	params.max_frequency_khz = fPower.max_freq_mhz * 1000;
	params.core_masks[0] = fId.core_mask;
	params.vm_start = VM_USER_START;
	params.vm_end = VM_USER_END;
	params.vm_kernel_min_size = VM_KERNEL_MIN_SIZE;
	params.max_commands_per_submission = MAX_COMMANDS_PER_SUBMISSION;
	params.max_attachments = AGX_MAX_ATTACHMENTS;
	// user time stamps are always in nanoseconds
	params.command_timestamp_frequency_hz = 1000000000;
	// soft faults: the fault control Linux and macOS use (0xb), which
	// Globals has unless the lab's settings say otherwise (file.rs)
	params.features = fFaultControl == 0xb ? DRM_ASAHI_FEATURE_SOFT_FAULTS : 0;
	size_t size = min_c((size_t)args.size, sizeof(params));
	return copy_to_user(args.pointer, &params, size);
}


static size_t
argument_size(uint32 nr)
{
	switch (nr) {
		case APPLE_AGX_HAIKU_NR_VERSION:
			return sizeof(drm_version);
		case APPLE_AGX_HAIKU_NR_GEM_CLOSE:
			return sizeof(drm_gem_close);
		case APPLE_AGX_HAIKU_NR_GET_CAP:
			return sizeof(drm_get_cap);
		case APPLE_AGX_HAIKU_NR_SYNCOBJ_CREATE:
			return sizeof(drm_syncobj_create);
		case APPLE_AGX_HAIKU_NR_SYNCOBJ_DESTROY:
			return sizeof(drm_syncobj_destroy);
		case APPLE_AGX_HAIKU_NR_SYNCOBJ_WAIT:
			return sizeof(drm_syncobj_wait);
		case APPLE_AGX_HAIKU_NR_SYNCOBJ_TIMELINE_WAIT:
			return sizeof(drm_syncobj_timeline_wait);
		case APPLE_AGX_HAIKU_NR_SYNCOBJ_RESET:
		case APPLE_AGX_HAIKU_NR_SYNCOBJ_SIGNAL:
			return sizeof(drm_syncobj_array);
		case APPLE_AGX_HAIKU_NR_SYNCOBJ_QUERY:
		case APPLE_AGX_HAIKU_NR_SYNCOBJ_TIMELINE_SIGNAL:
			return sizeof(drm_syncobj_timeline_array);
		case APPLE_AGX_HAIKU_NR_SYNCOBJ_TRANSFER:
			return sizeof(drm_syncobj_transfer);
		case DRM_COMMAND_BASE + DRM_ASAHI_GET_PARAMS:
			return sizeof(drm_asahi_get_params);
		case DRM_COMMAND_BASE + DRM_ASAHI_GET_TIME:
			return sizeof(drm_asahi_get_time);
		case DRM_COMMAND_BASE + DRM_ASAHI_VM_CREATE:
			return sizeof(drm_asahi_vm_create);
		case DRM_COMMAND_BASE + DRM_ASAHI_VM_DESTROY:
			return sizeof(drm_asahi_vm_destroy);
		case DRM_COMMAND_BASE + DRM_ASAHI_VM_BIND:
			return sizeof(drm_asahi_vm_bind);
		case DRM_COMMAND_BASE + DRM_ASAHI_GEM_CREATE:
			return sizeof(drm_asahi_gem_create);
		case DRM_COMMAND_BASE + DRM_ASAHI_GEM_MMAP_OFFSET:
			return sizeof(drm_asahi_gem_mmap_offset);
		case DRM_COMMAND_BASE + DRM_ASAHI_GEM_BIND_OBJECT:
			return sizeof(drm_asahi_gem_bind_object);
		case DRM_COMMAND_BASE + DRM_ASAHI_QUEUE_CREATE:
			return sizeof(drm_asahi_queue_create);
		case DRM_COMMAND_BASE + DRM_ASAHI_QUEUE_DESTROY:
			return sizeof(drm_asahi_queue_destroy);
		case DRM_COMMAND_BASE + DRM_ASAHI_SUBMIT:
			return sizeof(drm_asahi_submit);
		case APPLE_AGX_HAIKU_NR_MAP_BO:
			return sizeof(apple_agx_haiku_map_bo);
		case APPLE_AGX_HAIKU_NR_STATS:
			return sizeof(apple_agx_haiku_stats);
		case APPLE_AGX_HAIKU_NR_FRAME_BUFFER:
			return sizeof(apple_agx_haiku_frame_buffer);
	}
	return 0;
}


/*!	One request of a file, its argument in the kernel. Called without the
	lock.
*/
status_t
AppleAGX::_Dispatch(AgxFile* file, uint32 nr, void* data)
{
	MutexLocker locker(fLock);
	if (nr == APPLE_AGX_HAIKU_NR_STATS) {
		apple_agx_haiku_stats& stats = *(apple_agx_haiku_stats*)data;
		memset(&stats, 0, sizeof(stats));
		for (AgxFile* f = fFiles; f != NULL; f = f->next) {
			stats.files++;
			for (uint32 i = 0; i < f->vm_count; i++)
				stats.vms += f->vms[i] != NULL;
			for (uint32 i = 0; i < f->queue_count; i++)
				stats.queues += f->queues[i] != NULL;
			for (uint32 i = 0; i < f->bo_count; i++) {
				if (f->bos[i] != NULL && f->bos[i]->frame_buffer)
					stats.frame_buffers++;
				else if (f->bos[i] != NULL) {
					stats.buffers++;
					stats.buffer_bytes += f->bos[i]->size;
				}
			}
			for (uint32 i = 0; i < f->syncobj_count; i++)
				stats.syncobjs += f->syncobjs[i] != NULL;
			for (AgxDeferredFree* d = f->deferred; d != NULL; d = d->next)
				stats.deferred_bytes += d->size;
		}
		stats.jobs_in_flight = fJobsInFlight;
		stats.jobs_submitted = fJobsSubmitted;
		stats.jobs_completed = fJobsCompleted;
		stats.gpu_objects = _LiveObjects();
		stats.uat_tables = fUatMemory.UsedTables();
		stats.faults = fFaults;
		stats.tvb_grows = fTvbGrows;
		for (uint32 i = 0; i < AGX_UAT_NUM_CONTEXTS; i++)
			stats.vm_slots += (fVmSlotsUsed[i / 32] >> (i % 32)) & 1;
		stats.vm_slots--;	// slot 0 is the kernel's
		return B_OK;
	}
	if (fState != STATE_INITIALIZED) {
		// A lost GPU (its firmware crashed or stopped): no new clients
		// (VERSION is Mesa's probe), no new contexts (QUEUE_CREATE: Mesa
		// then makes none, and a program that recreates its contexts after
		// a reset learns that the GPU is gone) and no work; what the
		// programs already drawing hold still answers, so that they go on
		// without the GPU instead of failing everywhere (Mesa asserts on
		// most errors: _DeviceLost())
		if (fState != STATE_CRASHED || nr == APPLE_AGX_HAIKU_NR_VERSION
			|| nr == DRM_COMMAND_BASE + DRM_ASAHI_QUEUE_CREATE)
			return ENODEV;
	}

	switch (nr) {
		case APPLE_AGX_HAIKU_NR_VERSION:
		{
			drm_version* version = (drm_version*)data;
			version->version_major = 1;
			version->version_minor = 0;
			version->version_patchlevel = 0;
			const char* strings[3] = { DRIVER_NAME, DRIVER_DATE,
				DRIVER_DESC };
			uint64 addresses[3] = { (addr_t)version->name,
				(addr_t)version->date, (addr_t)version->desc };
			__kernel_size_t* lengths[3] = { &version->name_len,
				&version->date_len, &version->desc_len };
			for (int i = 0; i < 3; i++) {
				size_t length = strlen(strings[i]);
				if (addresses[i] != 0 && *lengths[i] > 0) {
					status_t status = copy_to_user(addresses[i], strings[i],
						min_c((size_t)*lengths[i], length));
					if (status != B_OK)
						return status;
				}
				*lengths[i] = length;
			}
			return B_OK;
		}

		case APPLE_AGX_HAIKU_NR_GET_CAP:
		{
			drm_get_cap* cap = (drm_get_cap*)data;
			if (cap->capability == DRM_CAP_SYNCOBJ
				|| cap->capability == DRM_CAP_SYNCOBJ_TIMELINE) {
				cap->value = 1;
				return B_OK;
			}
			cap->value = 0;
			return EINVAL;
		}

		case DRM_COMMAND_BASE + DRM_ASAHI_GET_PARAMS:
			return _GetParams(*(drm_asahi_get_params*)data);

		case DRM_COMMAND_BASE + DRM_ASAHI_GET_TIME:
		{
			drm_asahi_get_time* time = (drm_asahi_get_time*)data;
			if (time->flags != 0)
				return EINVAL;
			uint64 ticks;
			__asm__ __volatile__("isb; mrs %0, cntpct_el0" : "=r"(ticks));
			time->gpu_timestamp = ticks_to_nanoseconds(ticks);
			return B_OK;
		}

		case DRM_COMMAND_BASE + DRM_ASAHI_GEM_CREATE:
		{
			drm_asahi_gem_create* args = (drm_asahi_gem_create*)data;
			if ((args->flags & ~(DRM_ASAHI_GEM_WRITEBACK
					| DRM_ASAHI_GEM_VM_PRIVATE)) != 0
				|| ((args->flags & DRM_ASAHI_GEM_VM_PRIVATE) == 0
					&& args->vm_id != 0)
				|| args->pad != 0 || args->size == 0
				|| args->size > MAX_BO_SIZE)
				return EINVAL;
			if ((args->flags & DRM_ASAHI_GEM_VM_PRIVATE) != 0
				&& lookup_handle(file->vms, file->vm_count, args->vm_id)
					== NULL)
				return ENOENT;
			uint64 size = ROUNDUP(args->size, AGX_UAT_PAGE_SIZE);
			AgxBo* bo = (AgxBo*)calloc(1, sizeof(AgxBo));
			if (bo == NULL)
				return ENOMEM;
			// not under the lock: the pages are cleared
			locker.Unlock();
			AgxMemory* memory;
			status_t status = agx_memory_allocate(size, &memory);
			locker.Lock();
			if (status != B_OK) {
				free(bo);
				TRACE_ALWAYS("no buffer of %" B_PRIu64 " bytes: %s\n", size,
					strerror(status));
				return ENOMEM;
			}
			bo->refs = 1;
			bo->memory = memory;
			bo->size = size;
			bo->flags = args->flags;
			bo->vm_id = args->vm_id;
			args->handle = add_handle(file->bos, file->bo_count, bo);
			if (args->handle == 0) {
				agx_memory_free(memory);
				free(bo);
				return ENOMEM;
			}
			args->size = size;
			return B_OK;
		}

		case APPLE_AGX_HAIKU_NR_GEM_CLOSE:
		{
			drm_gem_close* args = (drm_gem_close*)data;
			AgxBo* bo = lookup_handle(file->bos, file->bo_count, args->handle);
			if (bo == NULL)
				return EINVAL;
			file->bos[args->handle - 1] = NULL;
			_DropBoMappings(file, bo);
			_ReleaseBo(file, bo);
			return B_OK;
		}

		case DRM_COMMAND_BASE + DRM_ASAHI_GEM_MMAP_OFFSET:
		{
			drm_asahi_gem_mmap_offset* args
				= (drm_asahi_gem_mmap_offset*)data;
			if (args->flags != 0)
				return EINVAL;
			if (lookup_handle(file->bos, file->bo_count, args->handle) == NULL)
				return ENOENT;
			// no mmap() on Haiku: APPLE_AGX_HAIKU_NR_MAP_BO
			args->offset = 0;
			return B_OK;
		}

		case APPLE_AGX_HAIKU_NR_MAP_BO:
		{
			apple_agx_haiku_map_bo* args = (apple_agx_haiku_map_bo*)data;
			if (args->flags != 0 || args->reserved != 0)
				return EINVAL;
			AgxBo* bo = lookup_handle(file->bos, file->bo_count, args->handle);
			if (bo == NULL)
				return ENOENT;
			if (bo->frame_buffer || bo->memory == NULL)
				return EINVAL;
			void* address = (void*)(addr_t)args->address;
			bool exact = address != NULL;
			if (exact && !IS_USER_ADDRESS(address))
				return EFAULT;
			area_id area = vm_clone_area(team_get_current_team_id(),
				"apple_agx bo", &address,
				exact ? B_EXACT_ADDRESS : B_RANDOMIZED_ANY_ADDRESS,
				B_READ_AREA | B_WRITE_AREA, REGION_NO_PRIVATE_MAP,
				bo->memory->area,
				true);
			if (area < 0)
				return area;
			args->area = area;
			args->address = (addr_t)address;
			args->size = bo->size;
			return B_OK;
		}

		case APPLE_AGX_HAIKU_NR_FRAME_BUFFER:
		{
			apple_agx_haiku_frame_buffer* args
				= (apple_agx_haiku_frame_buffer*)data;
			if (args->flags != 0)
				return EINVAL;
			// the boot loader's frame buffer, which the "framebuffer"
			// driver hands the app_server: physically contiguous, and the
			// same for the whole boot (apple_dcp keeps it as its layer)
			frame_buffer_boot_info* info = (frame_buffer_boot_info*)
				get_boot_item(FRAME_BUFFER_BOOT_INFO, NULL);
			if (info == NULL || info->physical_frame_buffer == 0
				|| info->width <= 0 || info->height <= 0
				|| info->bytes_per_row <= 0)
				return ENODEV;
			phys_addr_t start = info->physical_frame_buffer;
			phys_addr_t base = ROUNDDOWN(start, AGX_UAT_PAGE_SIZE);
			uint64 end = (uint64)start
				+ (uint64)info->bytes_per_row * info->height;
			uint64 size = ROUNDUP(end, AGX_UAT_PAGE_SIZE) - base;
			AgxBo* bo = (AgxBo*)calloc(1, sizeof(AgxBo));
			if (bo == NULL)
				return ENOMEM;
			bo->refs = 1;
			bo->memory = NULL;
			bo->physical = base;
			bo->size = size;
			bo->frame_buffer = true;
			args->handle = add_handle(file->bos, file->bo_count, bo);
			if (args->handle == 0) {
				free(bo);
				return ENOMEM;
			}
			args->size = size;
			args->offset = start - base;
			args->physical = start;
			args->width = info->width;
			args->height = info->height;
			args->bytes_per_row = info->bytes_per_row;
			args->depth = info->depth;
			memset(args->reserved, 0, sizeof(args->reserved));
			if (fTrace) {
				TRACE_ALWAYS("frame buffer %#" B_PRIxPHYSADDR " (%" B_PRId32
					"x%" B_PRId32 ", %" B_PRId32 " bytes a row, depth %" B_PRId32 ") as "
					"handle %" B_PRIu32 "\n", start, info->width, info->height,
					info->bytes_per_row, info->depth, args->handle);
			}
			return B_OK;
		}

		case DRM_COMMAND_BASE + DRM_ASAHI_GEM_BIND_OBJECT:
		{
			drm_asahi_gem_bind_object* args
				= (drm_asahi_gem_bind_object*)data;
			if (args->pad != 0 || args->vm_id != 0)
				return EINVAL;
			if (args->op == DRM_ASAHI_BIND_OBJECT_OP_BIND) {
				if (((args->range | args->offset) & AGX_UAT_PAGE_MASK) != 0
					|| args->flags != DRM_ASAHI_BIND_OBJECT_USAGE_TIMESTAMPS)
					return EINVAL;
				AgxBo* bo = lookup_handle(file->bos, file->bo_count,
					args->handle);
				if (bo == NULL)
					return ENOENT;
				if (args->offset + args->range < args->offset
					|| args->offset + args->range > bo->size)
					return EINVAL;
				AgxTimestampObject* object = (AgxTimestampObject*)malloc(
					sizeof(AgxTimestampObject));
				if (object == NULL)
					return ENOMEM;
				object->refs = 1;
				object->bo = bo;
				object->offset = args->offset;
				object->size = args->range;
				uint32 handle = add_handle(file->objects, file->object_count,
					object);
				if (handle == 0) {
					free(object);
					return ENOMEM;
				}
				bo->refs++;
				args->object_handle = handle;
				return B_OK;
			}
			if (args->op == DRM_ASAHI_BIND_OBJECT_OP_UNBIND) {
				if (args->range != 0 || args->offset != 0 || args->flags != 0
					|| args->handle != 0)
					return EINVAL;
				AgxTimestampObject* object = lookup_handle(file->objects,
					file->object_count, args->object_handle);
				if (object == NULL)
					return ENOENT;
				file->objects[args->object_handle - 1] = NULL;
				_PutTimestampObject(file, object);
				return B_OK;
			}
			return EINVAL;
		}

		case DRM_COMMAND_BASE + DRM_ASAHI_VM_CREATE:
		{
			drm_asahi_vm_create* args = (drm_asahi_vm_create*)data;
			if (args->kernel_start < VM_USER_START
				|| args->kernel_end > VM_USER_END
				|| args->kernel_end <= args->kernel_start
				|| args->kernel_end - args->kernel_start < VM_KERNEL_MIN_SIZE
				|| ((args->kernel_start | args->kernel_end)
					& AGX_UAT_PAGE_MASK) != 0 || args->pad != 0)
				return EINVAL;
			AgxUserVm* vm = new(std::nothrow) AgxUserVm;
			if (vm == NULL)
				return ENOMEM;
			vm->queues = 0;
			vm->destroyed = false;
			vm->kernel_start = args->kernel_start;
			vm->kernel_end = args->kernel_end;
			status_t status = _CreateVm(vm->vm, args->kernel_start,
				args->kernel_end);
			if (status == B_OK) {
				vm->id = add_handle(file->vms, file->vm_count, vm);
				if (vm->id == 0)
					status = ENOMEM;
			}
			if (status != B_OK) {
				_DestroyVm(vm->vm);
				delete vm;
				return status == B_BAD_VALUE ? EINVAL : status;
			}
			args->vm_id = vm->id;
			return B_OK;
		}

		case DRM_COMMAND_BASE + DRM_ASAHI_VM_DESTROY:
		{
			drm_asahi_vm_destroy* args = (drm_asahi_vm_destroy*)data;
			AgxUserVm* vm = lookup_handle(file->vms, file->vm_count,
				args->vm_id);
			if (vm == NULL)
				return ENOENT;
			file->vms[args->vm_id - 1] = NULL;
			vm->destroyed = true;
			_PutUserVm(file, vm);
			return B_OK;
		}

		case DRM_COMMAND_BASE + DRM_ASAHI_VM_BIND:
		{
			drm_asahi_vm_bind* args = (drm_asahi_vm_bind*)data;
			if (args->stride == 0 || args->pad != 0
				|| args->num_binds > MAX_BINDS)
				return EINVAL;
			AgxUserVm* vm = lookup_handle(file->vms, file->vm_count,
				args->vm_id);
			if (vm == NULL)
				return ENOENT;
			bigtime_t bindStart = system_time();
			fBindOps += args->num_binds;
			struct BindTimer {
				bigtime_t& total; bigtime_t start;
				~BindTimer() { total += system_time() - start; }
			} bindTimer = { fBindTime, bindStart };
			for (uint32 i = 0; i < args->num_binds; i++) {
				drm_asahi_gem_bind_op op = {};
				status_t status = copy_from_user(&op,
					args->userptr + (uint64)i * args->stride,
					min_c((size_t)args->stride, sizeof(op)));
				if (status != B_OK)
					return status;
				if ((op.flags & DRM_ASAHI_BIND_UNBIND) != 0) {
					if (op.offset != 0 || op.flags != DRM_ASAHI_BIND_UNBIND
						|| op.handle != 0
						|| ((op.addr | op.range) & AGX_UAT_PAGE_MASK) != 0
						|| op.addr < VM_USER_START
						|| op.addr + op.range > VM_USER_END
						|| op.addr + op.range < op.addr
						|| (op.addr + op.range > vm->kernel_start
							&& op.addr < vm->kernel_end))
						return EINVAL;
					status = _UnbindRange(file, vm, op.addr, op.range);
				} else
					status = _BindRange(file, vm, op);
				if (status != B_OK)
					return status;
			}
			return B_OK;
		}

		case DRM_COMMAND_BASE + DRM_ASAHI_QUEUE_CREATE:
		{
			drm_asahi_queue_create* args = (drm_asahi_queue_create*)data;
			// file.rs: high and real time need privileges
			if (args->flags != 0
				|| args->priority >= DRM_ASAHI_PRIORITY_HIGH)
				return EINVAL;
			AgxUserVm* vm = lookup_handle(file->vms, file->vm_count,
				args->vm_id);
			if (vm == NULL)
				return ENOENT;
			status_t status = _InitEvents();
			if (status != B_OK)
				return status;
			AgxUserQueue* queue = new(std::nothrow) AgxUserQueue;
			AgxRenderQueue* rq = new(std::nothrow) AgxRenderQueue;
			if (queue == NULL || rq == NULL) {
				delete queue;
				delete rq;
				return ENOMEM;
			}
			memset(queue, 0, sizeof(*queue));
			memset(rq, 0, sizeof(*rq));
			queue->vm = vm;
			queue->rq = rq;
			status = _CreateRenderQueue(*rq, vm->vm, args->usc_exec_base);
			if (status == B_OK) {
				queue->id = add_handle(file->queues, file->queue_count,
					queue);
				if (queue->id == 0)
					status = ENOMEM;
			}
			if (status != B_OK) {
				_DestroyRenderQueue(*rq);
				delete rq;
				delete queue;
				return status == B_BUSY ? EBUSY : status;
			}
			vm->queues++;
			args->queue_id = queue->id;
			return B_OK;
		}

		case DRM_COMMAND_BASE + DRM_ASAHI_QUEUE_DESTROY:
		{
			drm_asahi_queue_destroy* args = (drm_asahi_queue_destroy*)data;
			AgxUserQueue* queue = lookup_handle(file->queues,
				file->queue_count, args->queue_id);
			if (queue == NULL)
				return ENOENT;
			// its jobs finish first (Linux' scheduler entity does the same)
			_WaitQueueIdle(queue, IDLE_TIMEOUT);
			file->queues[args->queue_id - 1] = NULL;
			_DestroyUserQueue(file, queue);
			return B_OK;
		}

		case DRM_COMMAND_BASE + DRM_ASAHI_SUBMIT:
			return _Submit(file, *(drm_asahi_submit*)data);

		case APPLE_AGX_HAIKU_NR_SYNCOBJ_CREATE:
		{
			drm_syncobj_create* args = (drm_syncobj_create*)data;
			if ((args->flags & ~DRM_SYNCOBJ_CREATE_SIGNALED) != 0)
				return EINVAL;
			AgxSyncobj* syncobj = (AgxSyncobj*)calloc(1, sizeof(AgxSyncobj));
			if (syncobj == NULL)
				return ENOMEM;
			if ((args->flags & DRM_SYNCOBJ_CREATE_SIGNALED) != 0)
				syncobj_replace(syncobj, NULL);
			args->handle = add_handle(file->syncobjs, file->syncobj_count,
				syncobj);
			if (args->handle == 0) {
				syncobj_free(syncobj);
				return ENOMEM;
			}
			return B_OK;
		}

		case APPLE_AGX_HAIKU_NR_SYNCOBJ_DESTROY:
		{
			drm_syncobj_destroy* args = (drm_syncobj_destroy*)data;
			AgxSyncobj* syncobj = lookup_handle(file->syncobjs,
				file->syncobj_count, args->handle);
			if (syncobj == NULL)
				return EINVAL;
			file->syncobjs[args->handle - 1] = NULL;
			syncobj_free(syncobj);
			fChanged.NotifyAll();
			return B_OK;
		}

		case APPLE_AGX_HAIKU_NR_SYNCOBJ_WAIT:
		case APPLE_AGX_HAIKU_NR_SYNCOBJ_TIMELINE_WAIT:
		{
			bool timeline = nr == APPLE_AGX_HAIKU_NR_SYNCOBJ_TIMELINE_WAIT;
			drm_syncobj_wait* args = (drm_syncobj_wait*)data;
			drm_syncobj_timeline_wait* timelineArgs
				= (drm_syncobj_timeline_wait*)data;
			uint64 handlesAddress = timeline ? timelineArgs->handles
				: args->handles;
			uint32 count = timeline ? timelineArgs->count_handles
				: args->count_handles;
			uint32 flags = timeline ? timelineArgs->flags : args->flags;
			int64 timeout = timeline ? timelineArgs->timeout_nsec
				: args->timeout_nsec;
			if (count == 0 || count > MAX_SYNCOBJ_HANDLES)
				return EINVAL;
			uint32* handles;
			uint64* points = NULL;
			status_t status = copy_array(handles, handlesAddress, count);
			if (status != B_OK)
				return status;
			MemoryDeleter handlesDeleter(handles);
			if (timeline) {
				status = copy_array(points, timelineArgs->points, count);
				if (status != B_OK)
					return status;
			}
			MemoryDeleter pointsDeleter(points);
			uint32 first = 0;
			status = _SyncobjWait(file, handles, points, count, flags,
				deadline_from_nanoseconds(timeout), &first);
			if (timeline)
				timelineArgs->first_signaled = first;
			else
				args->first_signaled = first;
			return status;
		}

		case APPLE_AGX_HAIKU_NR_SYNCOBJ_RESET:
		case APPLE_AGX_HAIKU_NR_SYNCOBJ_SIGNAL:
		case APPLE_AGX_HAIKU_NR_SYNCOBJ_TIMELINE_SIGNAL:
		case APPLE_AGX_HAIKU_NR_SYNCOBJ_QUERY:
		{
			uint64 handlesAddress, pointsAddress = 0;
			uint32 count;
			if (nr == APPLE_AGX_HAIKU_NR_SYNCOBJ_RESET
				|| nr == APPLE_AGX_HAIKU_NR_SYNCOBJ_SIGNAL) {
				drm_syncobj_array* args = (drm_syncobj_array*)data;
				if (args->pad != 0)
					return EINVAL;
				handlesAddress = args->handles;
				count = args->count_handles;
			} else {
				drm_syncobj_timeline_array* args
					= (drm_syncobj_timeline_array*)data;
				handlesAddress = args->handles;
				pointsAddress = args->points;
				count = args->count_handles;
			}
			if (count == 0 || count > MAX_SYNCOBJ_HANDLES)
				return EINVAL;
			uint32* handles;
			uint64* points = NULL;
			status_t status = copy_array(handles, handlesAddress, count);
			if (status != B_OK)
				return status;
			MemoryDeleter handlesDeleter(handles);
			if (pointsAddress != 0) {
				status = copy_array(points, pointsAddress, count);
				if (status != B_OK)
					return status;
			}
			MemoryDeleter pointsDeleter(points);
			_RetireJobs();
			for (uint32 i = 0; status == B_OK && i < count; i++) {
				AgxSyncobj* syncobj = lookup_handle(file->syncobjs,
					file->syncobj_count, handles[i]);
				if (syncobj == NULL) {
					status = EINVAL;
					break;
				}
				switch (nr) {
					case APPLE_AGX_HAIKU_NR_SYNCOBJ_RESET:
						for (uint32 p = 0; p < syncobj->count; p++)
							fence_put(syncobj->points[p].fence);
						syncobj->count = 0;
						syncobj->has_fence = false;
						break;
					case APPLE_AGX_HAIKU_NR_SYNCOBJ_SIGNAL:
						syncobj_replace(syncobj, NULL);
						break;
					case APPLE_AGX_HAIKU_NR_SYNCOBJ_TIMELINE_SIGNAL:
						if (points == NULL)
							status = EINVAL;
						else
							status = syncobj_add_point(syncobj, points[i], NULL);
						break;
					case APPLE_AGX_HAIKU_NR_SYNCOBJ_QUERY:
						if (points == NULL) {
							status = EINVAL;
							break;
						}
						syncobj_collect(syncobj);
						points[i] = syncobj->completed;
						break;
				}
			}
			fChanged.NotifyAll();
			if (status == B_OK && nr == APPLE_AGX_HAIKU_NR_SYNCOBJ_QUERY)
				status = copy_to_user(pointsAddress, points,
					count * sizeof(uint64));
			return status;
		}

		case APPLE_AGX_HAIKU_NR_SYNCOBJ_TRANSFER:
		{
			drm_syncobj_transfer* args = (drm_syncobj_transfer*)data;
			AgxSyncobj* source = lookup_handle(file->syncobjs,
				file->syncobj_count, args->src_handle);
			AgxSyncobj* destination = lookup_handle(file->syncobjs,
				file->syncobj_count, args->dst_handle);
			if (source == NULL || destination == NULL)
				return EINVAL;
			bool submitted, signaled;
			AgxFence* fence;
			syncobj_state(source, args->src_point, submitted, signaled, fence);
			if (!submitted)
				return EINVAL;
			status_t status = syncobj_add_point(destination, args->dst_point,
				signaled ? NULL : fence);
			fChanged.NotifyAll();
			return status;
		}
	}
	return EINVAL;
}


//	#pragma mark - files


status_t
AppleAGX::OpenFile(AgxFile** _file)
{
	AgxFile* file = (AgxFile*)calloc(1, sizeof(AgxFile));
	if (file == NULL)
		return B_NO_MEMORY;
	file->team = team_get_current_team_id();
	file->next_seq = 1;
	MutexLocker locker(fLock);
	file->id = ++fNextFileId;
	file->next = fFiles;
	fFiles = file;
	*_file = file;
	return B_OK;
}


/*!	The file is closed (its team may be dying): its jobs are finished by
	the GPU, then everything it made is taken down.
*/
void
AppleAGX::CloseFile(AgxFile* file)
{
	MutexLocker locker(fLock);
	file->closing = true;
	bigtime_t start = system_time();
	uint32 jobs = 0, leaked = 0;
	for (uint32 i = 0; i < file->queue_count; i++) {
		AgxUserQueue* queue = file->queues[i];
		if (queue == NULL)
			continue;
		jobs += queue->in_flight;
		_WaitQueueIdle(queue, IDLE_TIMEOUT);
		file->queues[i] = NULL;
		if (queue->in_flight > 0)
			leaked++;
		_DestroyUserQueue(file, queue);
	}
	uint32 buffers = 0;
	for (uint32 i = 0; i < file->object_count; i++) {
		if (file->objects[i] != NULL)
			_PutTimestampObject(file, file->objects[i]);
	}
	for (uint32 i = 0; i < file->vm_count; i++) {
		AgxUserVm* vm = file->vms[i];
		if (vm == NULL)
			continue;
		file->vms[i] = NULL;
		vm->destroyed = true;
		_PutUserVm(file, vm);
	}
	for (uint32 i = 0; i < file->bo_count; i++) {
		if (file->bos[i] == NULL)
			continue;
		buffers++;
		_ReleaseBo(file, file->bos[i]);
	}
	if (leaked == 0)
		_FreeDeferred(file, true);
	else {
		// memory of leaked queues' VMs stays with the GPU
		while (file->deferred != NULL) {
			AgxDeferredFree* entry = file->deferred;
			file->deferred = entry->next;
			free(entry);
		}
	}
	for (uint32 i = 0; i < file->syncobj_count; i++) {
		if (file->syncobjs[i] != NULL)
			syncobj_free(file->syncobjs[i]);
	}
	free(file->bos);
	free(file->syncobjs);
	free(file->vms);
	free(file->queues);
	free(file->objects);

	AgxFile** link = &fFiles;
	while (*link != NULL && *link != file)
		link = &(*link)->next;
	if (*link == file)
		*link = file->next;

	// what the firmware caches of it may go now, so that nothing of the
	// file is left (the GPU objects count as before it)
	if (fJobsInFlight == 0 && fState == STATE_INITIALIZED
		&& fPrivate.GarbageCount() + fGpuRO.GarbageCount() > 0) {
		_FlushFirmwareCache(0, NULL);
		fRetiredSinceFlush = 0;
	}
	if (jobs > 0 || leaked > 0 || fTrace) {
		TRACE_ALWAYS("file %" B_PRIu32 " (team %" B_PRId32 ") closed: %"
			B_PRIu32 " jobs were in flight, %" B_PRIu32 " buffers; %" B_PRId64
			" us%s\n", file->id, file->team, jobs, buffers,
			system_time() - start, leaked > 0 ? "; queues leaked" : "");
	}
	fChanged.NotifyAll();
	free(file);
}


status_t
AppleAGX::FileControl(AgxFile* file, uint32 op, void* buffer, size_t length)
{
	if (!APPLE_AGX_HAIKU_IS_OP(op))
		return Control(op, buffer, length);
	uint32 nr = APPLE_AGX_HAIKU_OP_NR(op);
	size_t size = argument_size(nr);
	if (size == 0)
		return EINVAL;
	if (buffer == NULL || !IS_USER_ADDRESS(buffer))
		return EFAULT;
	union {
		drm_version version;
		drm_asahi_params_global params;	// the largest
		apple_agx_haiku_stats stats;
		uint8 raw[256];
	} data;
	static_assert(sizeof(data) >= sizeof(drm_asahi_get_params), "data");
	if (size > sizeof(data))
		return EINVAL;
	memset(&data, 0, sizeof(data));
	size_t copy = min_c(length, size);
	if (user_memcpy(&data, buffer, copy) != B_OK)
		return EFAULT;
	status_t status = _Dispatch(file, nr, &data);
	if (user_memcpy(buffer, &data, copy) != B_OK)
		return EFAULT;
	return status;
}


}	// namespace agx
