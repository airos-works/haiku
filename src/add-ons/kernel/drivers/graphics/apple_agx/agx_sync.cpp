/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Fences, sync objects, buffer reservations (agx_sync.h). The sync objects
 * were written after the Adreno driver's (adreno_drm.cpp), merges and
 * reservations after Linux' sync_file and dma_resv: what they do, not how.
 */


#include "agx_sync.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>


namespace agx {


//	#pragma mark - fences


AgxFence*
fence_create(uint64 context, uint64 seqno)
{
	AgxFence* fence = (AgxFence*)calloc(1, sizeof(AgxFence));
	if (fence != NULL) {
		fence->refs = 1;
		fence->context = context;
		fence->seqno = seqno;
	}
	return fence;
}


AgxFence*
fence_get(AgxFence* fence)
{
	if (fence != NULL)
		fence->refs++;
	return fence;
}


static void
fence_drop_children(AgxFence* fence)
{
	for (uint32 i = 0; i < fence->child_count; i++)
		fence_put(fence->children[i]);
	free(fence->children);
	fence->children = NULL;
	fence->child_count = 0;
}


void
fence_put(AgxFence* fence)
{
	if (fence == NULL || --fence->refs > 0)
		return;
	fence_drop_children(fence);
	free(fence);
}


void
fence_signal(AgxFence* fence, status_t error)
{
	if (fence->error == B_OK)
		fence->error = error;
	fence->signaled = true;
}


bool
fence_done(AgxFence* fence)
{
	if (fence == NULL || fence->signaled)
		return true;
	if (fence->child_count == 0)
		return false;
	for (uint32 i = 0; i < fence->child_count; i++) {
		if (!fence->children[i]->signaled)
			return false;
	}
	for (uint32 i = 0; i < fence->child_count; i++) {
		if (fence->children[i]->error != B_OK) {
			fence->error = fence->children[i]->error;
			break;
		}
	}
	fence->signaled = true;
	fence_drop_children(fence);
	return true;
}


status_t
fence_error(const AgxFence* fence)
{
	return fence != NULL && fence->signaled ? fence->error : B_OK;
}


uint32
fence_count(const AgxFence* fence)
{
	return fence != NULL && fence->child_count > 0 ? fence->child_count : 1;
}


status_t
fence_merge(AgxFence* const* fences, uint32 count, AgxFence** _merged)
{
	*_merged = NULL;
	// the leaves still pending (a composite stands for its children), per
	// context only the latest
	AgxFence* stack[16];
	AgxFence** pending = stack;
	uint32 capacity = B_COUNT_OF(stack), pendingCount = 0;
	AgxFence* failed = NULL;
	status_t status = B_OK;

	for (uint32 i = 0; status == B_OK && i < count; i++) {
		AgxFence* fence = fences[i];
		if (fence_done(fence)) {
			if (fence != NULL && fence->error != B_OK && failed == NULL)
				failed = fence;
			continue;
		}
		uint32 leafCount = fence->child_count > 0 ? fence->child_count : 1;
		for (uint32 l = 0; l < leafCount; l++) {
			AgxFence* leaf = fence->child_count > 0 ? fence->children[l]
				: fence;
			if (leaf->signaled) {
				if (leaf->error != B_OK && failed == NULL)
					failed = leaf;
				continue;
			}
			bool merged = false;
			for (uint32 p = 0; leaf->context != 0 && p < pendingCount; p++) {
				if (pending[p]->context != leaf->context)
					continue;
				if (leaf->seqno > pending[p]->seqno)
					pending[p] = leaf;
				merged = true;
				break;
			}
			if (merged)
				continue;
			for (uint32 p = 0; !merged && p < pendingCount; p++)
				merged = pending[p] == leaf;
			if (merged)
				continue;
			if (pendingCount == AGX_MAX_FENCE_CHILDREN) {
				status = E2BIG;
				break;
			}
			if (pendingCount == capacity) {
				uint32 newCapacity = capacity * 2;
				AgxFence** grown = (AgxFence**)malloc(
					newCapacity * sizeof(AgxFence*));
				if (grown == NULL) {
					status = ENOMEM;
					break;
				}
				memcpy(grown, pending, pendingCount * sizeof(AgxFence*));
				if (pending != stack)
					free(pending);
				pending = grown;
				capacity = newCapacity;
			}
			pending[pendingCount++] = leaf;
		}
	}

	AgxFence* result = NULL;
	if (status == B_OK) {
		if (pendingCount == 0) {
			if (failed != NULL) {
				// signaled, with the error
				result = fence_create();
				if (result == NULL)
					status = ENOMEM;
				else
					fence_signal(result, failed->error);
			}
		} else if (pendingCount == 1 && failed == NULL) {
			result = fence_get(pending[0]);
		} else {
			uint32 children = pendingCount + (failed != NULL ? 1 : 0);
			result = fence_create();
			AgxFence** list = (AgxFence**)malloc(children * sizeof(AgxFence*));
			if (result == NULL || list == NULL) {
				free(result);
				free(list);
				result = NULL;
				status = ENOMEM;
			} else {
				for (uint32 i = 0; i < pendingCount; i++)
					list[i] = fence_get(pending[i]);
				if (failed != NULL) {
					// a signaled leaf that keeps the error for the composite
					// (a failed composite was already let go of its children)
					AgxFence* error = fence_create();
					if (error == NULL) {
						for (uint32 i = 0; i < pendingCount; i++)
							fence_put(list[i]);
						free(list);
						free(result);
						result = NULL;
						status = ENOMEM;
					} else {
						fence_signal(error, failed->error);
						list[pendingCount] = error;
					}
				}
				if (result != NULL) {
					result->children = list;
					result->child_count = children;
				}
			}
		}
	}
	if (pending != stack)
		free(pending);
	*_merged = result;
	return status;
}


//	#pragma mark - sync objects


AgxSyncobj*
syncobj_create(bool signaled)
{
	AgxSyncobj* syncobj = (AgxSyncobj*)calloc(1, sizeof(AgxSyncobj));
	if (syncobj == NULL)
		return NULL;
	syncobj->refs = 1;
	if (signaled)
		syncobj_replace(syncobj, NULL);
	return syncobj;
}


AgxSyncobj*
syncobj_get(AgxSyncobj* syncobj)
{
	syncobj->refs++;
	return syncobj;
}


void
syncobj_reset(AgxSyncobj* syncobj)
{
	for (uint32 i = 0; i < syncobj->count; i++)
		fence_put(syncobj->points[i].fence);
	syncobj->count = 0;
	syncobj->has_fence = false;
}


void
syncobj_put(AgxSyncobj* syncobj)
{
	if (syncobj == NULL || --syncobj->refs > 0)
		return;
	syncobj_reset(syncobj);
	free(syncobj->points);
	free(syncobj);
}


//!	Drops the signaled points at the start; a binary one keeps its last.
void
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


uint64
syncobj_last_point(AgxSyncobj* syncobj)
{
	return syncobj->count > 0 ? syncobj->points[syncobj->count - 1].point
		: syncobj->completed;
}


/*!	Whether \a point has a fence (\a submitted) and whether it is
	signaled; \a _fence is the fence to wait for. Point 0: the current
	fence.
*/
void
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
void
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
status_t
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
		if (syncobj->capacity >= AGX_MAX_TIMELINE_POINTS)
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


status_t
syncobj_fence(AgxSyncobj* syncobj, uint64 point, AgxFence** _fence)
{
	*_fence = NULL;
	syncobj_collect(syncobj);
	if (point == 0) {
		if (!syncobj->has_fence)
			return EINVAL;
		// a timeline's latest point: it and everything before it
		AgxFence* fences[AGX_MAX_FENCE_CHILDREN];
		uint32 count = 0;
		for (uint32 i = 0; i < syncobj->count; i++) {
			if (count == B_COUNT_OF(fences))
				return E2BIG;
			fences[count++] = syncobj->points[i].fence;
		}
		return fence_merge(fences, count, _fence);
	}
	if (syncobj_last_point(syncobj) < point)
		return EINVAL;
	if (syncobj->completed >= point)
		return B_OK;
	AgxFence* fences[AGX_MAX_FENCE_CHILDREN];
	uint32 count = 0;
	for (uint32 i = 0; i < syncobj->count; i++) {
		if (count == B_COUNT_OF(fences))
			return E2BIG;
		fences[count++] = syncobj->points[i].fence;
		if (syncobj->points[i].point >= point)
			break;
	}
	return fence_merge(fences, count, _fence);
}


//	#pragma mark - reservations


static void
resv_prune(AgxResv& resv)
{
	uint32 kept = 0;
	for (uint32 i = 0; i < resv.count; i++) {
		if (fence_done(resv.entries[i].fence)) {
			fence_put(resv.entries[i].fence);
			continue;
		}
		resv.entries[kept++] = resv.entries[i];
	}
	resv.count = kept;
}


status_t
resv_add(AgxResv& resv, AgxFence* fence, bool write)
{
	resv_prune(resv);
	if (fence_done(fence))
		return B_OK;
	if (resv.count == AGX_RESV_ENTRIES) {
		// one fence for them all, a writer's if any was (who reads then
		// waits for more than it must, never for less)
		AgxFence* fences[AGX_RESV_ENTRIES + 1];
		bool anyWrite = write;
		for (uint32 i = 0; i < resv.count; i++) {
			fences[i] = resv.entries[i].fence;
			anyWrite |= resv.entries[i].write;
		}
		fences[resv.count] = fence;
		AgxFence* merged;
		status_t status = fence_merge(fences, resv.count + 1, &merged);
		if (status != B_OK)
			return status;
		resv_clear(resv);
		if (merged == NULL)
			return B_OK;
		resv.entries[0].fence = merged;
		resv.entries[0].write = anyWrite;
		resv.count = 1;
		return B_OK;
	}
	resv.entries[resv.count].fence = fence_get(fence);
	resv.entries[resv.count].write = write;
	resv.count++;
	return B_OK;
}


status_t
resv_fence(AgxResv& resv, bool write, AgxFence** _fence)
{
	resv_prune(resv);
	AgxFence* fences[AGX_RESV_ENTRIES];
	uint32 count = 0;
	for (uint32 i = 0; i < resv.count; i++) {
		if (write || resv.entries[i].write)
			fences[count++] = resv.entries[i].fence;
	}
	return fence_merge(fences, count, _fence);
}


bool
resv_idle(AgxResv& resv, bool write)
{
	resv_prune(resv);
	for (uint32 i = 0; i < resv.count; i++) {
		if (write || resv.entries[i].write)
			return false;
	}
	return true;
}


void
resv_clear(AgxResv& resv)
{
	for (uint32 i = 0; i < resv.count; i++)
		fence_put(resv.entries[i].fence);
	resv.count = 0;
}


//	#pragma mark - buffer references


AgxRelease
buffer_release(bool shared, int32 refsBefore, bool fileBusy)
{
	if (shared && fileBusy)
		return AGX_RELEASE_DEFER_REFERENCE;
	if (refsBefore > 1)
		return AGX_RELEASE_KEEP;
	if (!shared && fileBusy)
		return AGX_RELEASE_DEFER_MEMORY;
	return AGX_RELEASE_FREE;
}


}	// namespace agx
