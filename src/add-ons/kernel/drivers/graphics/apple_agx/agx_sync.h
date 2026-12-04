/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Fences, sync objects, buffer reservations and the rules for a shared
 * buffer's references: what the driver's interface for applications
 * (agx_uapi.cpp) and its object file descriptors (agx_share.cpp) keep of
 * the GPU's progress. No kernel calls (malloc() and free() only), so that
 * a host test can run them (test/sync_test.cpp). Everything here is used
 * under the driver's lock.
 */
#ifndef AGX_SYNC_H
#define AGX_SYNC_H


#include <SupportDefs.h>


namespace agx {


/*!	The end of a job (a dma_fence's part), or the end of several together
	(a "composite": a merged sync file's or a buffer reservation's fence),
	which is signaled when all of its children are. Children are never
	composites themselves, so that nothing nests deeper than one level.
*/
struct AgxFence {
	int32		refs;
	bool		signaled;
	status_t	error;			// of a signaled fence: B_OK, or why the job
								// did not do its work
	uint64		context;		// the queue's (0: none); within a context a
	uint64		seqno;			// fence with a higher seqno signals later
	uint32		child_count;	// a composite's children, referenced
	AgxFence**	children;
};

// the most fences of different queues one composite holds (merges of more
// fail with E2BIG: sync_file merges of a program's own queues never get there)
#define AGX_MAX_FENCE_CHILDREN		256

AgxFence*	fence_create(uint64 context = 0, uint64 seqno = 0);
AgxFence*	fence_get(AgxFence* fence);
void		fence_put(AgxFence* fence);
void		fence_signal(AgxFence* fence, status_t error);

/*!	Whether the fence is signaled (NULL is). A composite becomes signaled
	(and lets go of its children) once all its children are.
*/
bool		fence_done(AgxFence* fence);

//!	The error of a signaled fence (a composite's: the first of its children's).
status_t	fence_error(const AgxFence* fence);

/*!	One fence for all of \a fences (NULL entries are signaled ones):
	\a *_merged is NULL when they are all signaled without an error, a
	signaled fence with the error when they are all signaled and one failed,
	the one fence left when only one is not signaled, else a composite of
	the unsignaled ones (per context only the latest). Errors: ENOMEM,
	E2BIG.
*/
status_t	fence_merge(AgxFence* const* fences, uint32 count,
				AgxFence** _merged);

//!	How many fences a fence stands for (a sync file's "num_fences").
uint32		fence_count(const AgxFence* fence);


struct AgxSyncPoint {
	uint64		point;
	AgxFence*	fence;			// NULL: signaled
};

/*!	A DRM sync object: points of a timeline, each with the fence that
	signals it; a binary one holds point 0 only. A timeline point is
	signaled when it and all earlier ones are; "completed" is the highest
	such point. Referenced by the handles of every file that has one (a
	sync object's file descriptor imports it into another) and by those
	descriptors.
*/
struct AgxSyncobj {
	int32		refs;
	AgxSyncPoint* points;
	uint32		count;
	uint32		capacity;
	uint64		completed;
	bool		has_fence;
};

#define AGX_MAX_TIMELINE_POINTS		4096

AgxSyncobj*	syncobj_create(bool signaled);
AgxSyncobj*	syncobj_get(AgxSyncobj* syncobj);
void		syncobj_put(AgxSyncobj* syncobj);
void		syncobj_collect(AgxSyncobj* syncobj);
uint64		syncobj_last_point(AgxSyncobj* syncobj);
void		syncobj_state(AgxSyncobj* syncobj, uint64 point, bool& submitted,
				bool& signaled, AgxFence*& _fence);
void		syncobj_replace(AgxSyncobj* syncobj, AgxFence* fence);
status_t	syncobj_add_point(AgxSyncobj* syncobj, uint64 point,
				AgxFence* fence);
void		syncobj_reset(AgxSyncobj* syncobj);

/*!	What a wait for \a point (0: the current fence) of the sync object
	waits for, as one fence (fence_merge()): EINVAL when nothing was
	submitted for it (no fence yet), as Linux' drm_syncobj_find_fence().
*/
status_t	syncobj_fence(AgxSyncobj* syncobj, uint64 point,
				AgxFence** _fence);


/*!	A shared buffer's reservation (a dma-buf's dma_resv): the fences of
	work on it that programs told about (DMA_BUF_IOCTL_IMPORT_SYNC_FILE),
	for others to wait for (DMA_BUF_IOCTL_EXPORT_SYNC_FILE). The driver
	adds none of its own: Mesa's asahi drivers synchronize explicitly and
	hand their fences in themselves, as on Linux.
*/
#define AGX_RESV_ENTRIES			16

struct AgxResv {
	struct {
		AgxFence*	fence;		// referenced, not signaled when added
		bool		write;
	}			entries[AGX_RESV_ENTRIES];
	uint32		count;
};

//!	Signaled fences are dropped; a full reservation merges what it has.
status_t	resv_add(AgxResv& resv, AgxFence* fence, bool write);

/*!	What an access waits for: a write for every fence, a read for the
	writers' (fence_merge()'s rules for \a *_fence).
*/
status_t	resv_fence(AgxResv& resv, bool write, AgxFence** _fence);

//!	Whether an access would not wait (no fence it waits for is pending).
bool		resv_idle(AgxResv& resv, bool write);
void		resv_clear(AgxResv& resv);


/*!	What becomes of a buffer reference that a file lets go of (its handle,
	a mapping, a time stamp object), or that no file holds (an object file
	descriptor's: \a fileBusy false).

	A buffer that only its file knows is used by the GPU only through that
	file's VMs: its memory is freed when the last reference goes, after the
	file's jobs submitted until then are done (AGX_RELEASE_DEFER_MEMORY).

	A shared buffer (exported or imported: ABI 3) is in the VMs of several
	files, whose jobs end in no common order: each file's reference is let
	go only once the jobs it submitted until then are done
	(AGX_RELEASE_DEFER_REFERENCE), so that the last reference, whichever
	file or descriptor drops it, frees memory no job can use any more.
*/
enum AgxRelease {
	AGX_RELEASE_KEEP,				// references are left
	AGX_RELEASE_FREE,				// the last one: free it now
	AGX_RELEASE_DEFER_MEMORY,		// the last one: free the memory once the
									// file's jobs submitted until now are done
	AGX_RELEASE_DEFER_REFERENCE,	// keep the reference until the file's jobs
									// submitted until now are done, then let
									// go of it (with fileBusy false)
};

AgxRelease	buffer_release(bool shared, int32 refsBefore, bool fileBusy);


}	// namespace agx


#endif	// AGX_SYNC_H
