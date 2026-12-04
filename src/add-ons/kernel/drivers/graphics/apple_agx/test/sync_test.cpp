/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Host test of agx_sync.cpp (run.sh, or alone: sync_test.sh): fences and
 * their merges, sync objects shared between files, buffer reservations,
 * and the rules for a shared buffer's references played through with two
 * files whose jobs end in either order. Built with the address and
 * undefined behaviour sanitizers, so that a reference too many or too few
 * shows as a leak or a use after free.
 */


#include "agx_sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


using namespace agx;


static int sFailures = 0;

#define CHECK(x) \
	do { \
		if (!(x)) { \
			fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #x); \
			sFailures++; \
		} \
	} while (false)


static void
test_fences()
{
	AgxFence* a = fence_create(1, 1);
	CHECK(!fence_done(a));
	CHECK(fence_done(NULL));
	CHECK(fence_count(NULL) == 1 && fence_count(a) == 1);
	fence_signal(a, B_OK);
	CHECK(fence_done(a) && fence_error(a) == B_OK);
	// an error stays the first one
	AgxFence* b = fence_create(2, 1);
	fence_signal(b, ECANCELED);
	fence_signal(b, EIO);
	CHECK(fence_error(b) == ECANCELED);
	fence_put(a);
	fence_put(b);
}


static void
test_merge()
{
	// all signaled, no error: NULL
	AgxFence* done = fence_create(1, 1);
	fence_signal(done, B_OK);
	AgxFence* list[4] = { done, NULL };
	AgxFence* merged = (AgxFence*)1;
	CHECK(fence_merge(list, 2, &merged) == B_OK && merged == NULL);

	// one pending: that fence itself
	AgxFence* p1 = fence_create(1, 2);
	list[1] = p1;
	CHECK(fence_merge(list, 2, &merged) == B_OK && merged == p1);
	CHECK(p1->refs == 2);
	fence_put(merged);

	// two of one queue: only the later one
	AgxFence* p2 = fence_create(1, 3);
	list[0] = p2;
	list[1] = p1;
	CHECK(fence_merge(list, 2, &merged) == B_OK && merged == p2);
	fence_put(merged);

	// two queues: a composite, done when both are
	AgxFence* q1 = fence_create(2, 1);
	list[0] = p1;
	list[1] = q1;
	CHECK(fence_merge(list, 2, &merged) == B_OK && merged != NULL);
	CHECK(merged != p1 && merged != q1 && merged->child_count == 2);
	CHECK(fence_count(merged) == 2);
	CHECK(!fence_done(merged));

	// a composite merged again: its children, not itself (one level only)
	AgxFence* q2 = fence_create(2, 2);
	AgxFence* again;
	list[0] = merged;
	list[1] = q2;
	CHECK(fence_merge(list, 2, &again) == B_OK && again != NULL);
	CHECK(again->child_count == 2);
	for (uint32 i = 0; i < again->child_count; i++)
		CHECK(again->children[i]->child_count == 0);
	// queue 2's later fence replaced its earlier one
	CHECK((again->children[0] == p1 && again->children[1] == q2)
		|| (again->children[0] == q2 && again->children[1] == p1));

	fence_signal(p1, B_OK);
	CHECK(!fence_done(merged));
	fence_signal(q1, EIO);
	CHECK(fence_done(merged) && fence_error(merged) == EIO);
	CHECK(merged->child_count == 0 && merged->children == NULL);
	CHECK(!fence_done(again));
	fence_signal(q2, B_OK);
	CHECK(fence_done(again) && fence_error(again) == B_OK);

	// all signaled, one failed: a signaled fence with the error
	AgxFence* failedMerge;
	AgxFence* pq = merged;
	list[0] = merged;
	list[1] = p1;
	CHECK(fence_merge(list, 2, &failedMerge) == B_OK && failedMerge != NULL);
	CHECK(fence_done(failedMerge) && fence_error(failedMerge) == EIO);
	fence_put(failedMerge);

	// a failed one and a pending one: pending, then the error
	AgxFence* r1 = fence_create(3, 1);
	AgxFence* failed = fence_create(4, 1);
	fence_signal(failed, ECANCELED);
	list[0] = failed;
	list[1] = r1;
	AgxFence* mixed;
	CHECK(fence_merge(list, 2, &mixed) == B_OK && mixed != NULL);
	CHECK(!fence_done(mixed));
	fence_signal(r1, B_OK);
	CHECK(fence_done(mixed) && fence_error(mixed) == ECANCELED);
	fence_put(mixed);

	merged = pq;

	// the same fence twice, no context: once
	AgxFence* c0 = fence_create();
	list[0] = c0;
	list[1] = c0;
	AgxFence* same;
	CHECK(fence_merge(list, 2, &same) == B_OK && same == c0);
	fence_put(same);

	// too many queues
	AgxFence* many[AGX_MAX_FENCE_CHILDREN + 1];
	for (uint32 i = 0; i < B_COUNT_OF(many); i++)
		many[i] = fence_create(100 + i, 1);
	AgxFence* tooMany = NULL;
	CHECK(fence_merge(many, AGX_MAX_FENCE_CHILDREN, &tooMany) == B_OK);
	CHECK(tooMany != NULL
		&& tooMany->child_count == AGX_MAX_FENCE_CHILDREN);
	fence_put(tooMany);
	CHECK(fence_merge(many, B_COUNT_OF(many), &tooMany) == E2BIG
		&& tooMany == NULL);
	for (uint32 i = 0; i < B_COUNT_OF(many); i++)
		fence_put(many[i]);

	fence_put(done);
	fence_put(p1);
	fence_put(p2);
	fence_put(q1);
	fence_put(q2);
	fence_put(again);
	fence_put(failed);
	fence_put(r1);
	fence_put(c0);
	fence_put(merged);
}


static void
test_syncobjs()
{
	// a binary sync object shared by two files (FD_TO_HANDLE): one object,
	// a reference each, gone with the last
	AgxSyncobj* syncobj = syncobj_create(false);
	AgxSyncobj* other = syncobj_get(syncobj);
	CHECK(other == syncobj && syncobj->refs == 2);

	AgxFence* fence;
	CHECK(syncobj_fence(syncobj, 0, &fence) == EINVAL);

	AgxFence* job = fence_create(1, 1);
	syncobj_replace(syncobj, job);
	bool submitted, signaled;
	AgxFence* waited;
	syncobj_state(other, 0, submitted, signaled, waited);
	CHECK(submitted && !signaled && waited == job);
	CHECK(syncobj_fence(other, 0, &fence) == B_OK && fence == job);
	fence_put(fence);
	fence_signal(job, B_OK);
	syncobj_state(other, 0, submitted, signaled, waited);
	CHECK(submitted && signaled);
	CHECK(syncobj_fence(syncobj, 0, &fence) == B_OK && fence == NULL);
	syncobj_put(syncobj);
	syncobj_put(other);
	fence_put(job);

	// signaled at creation
	syncobj = syncobj_create(true);
	CHECK(syncobj_fence(syncobj, 0, &fence) == B_OK && fence == NULL);
	syncobj_put(syncobj);

	// a timeline: point n waits for n and everything before it
	syncobj = syncobj_create(false);
	AgxFence* f1 = fence_create(1, 1);
	AgxFence* f2 = fence_create(2, 1);
	AgxFence* f3 = fence_create(1, 2);
	CHECK(syncobj_add_point(syncobj, 1, f1) == B_OK);
	CHECK(syncobj_add_point(syncobj, 2, f2) == B_OK);
	CHECK(syncobj_add_point(syncobj, 3, f3) == B_OK);
	CHECK(syncobj_fence(syncobj, 4, &fence) == EINVAL);
	CHECK(syncobj_fence(syncobj, 2, &fence) == B_OK && fence != NULL
		&& fence->child_count == 2);
	fence_put(fence);
	// point 3: f3 replaces f1 (same queue), f2 stays
	CHECK(syncobj_fence(syncobj, 3, &fence) == B_OK && fence != NULL
		&& fence->child_count == 2);
	fence_put(fence);
	fence_signal(f1, B_OK);
	fence_signal(f2, B_OK);
	CHECK(syncobj_fence(syncobj, 2, &fence) == B_OK && fence == NULL);
	CHECK(syncobj_fence(syncobj, 0, &fence) == B_OK && fence == f3);
	fence_put(fence);
	syncobj_reset(syncobj);
	CHECK(syncobj_fence(syncobj, 0, &fence) == EINVAL);
	syncobj_put(syncobj);
	fence_put(f1);
	fence_put(f2);
	fence_put(f3);
}


static void
test_resv()
{
	AgxResv resv = {};
	AgxFence* writer = fence_create(1, 1);
	AgxFence* reader = fence_create(2, 1);
	CHECK(resv_add(resv, writer, true) == B_OK);
	CHECK(resv_add(resv, reader, false) == B_OK);
	CHECK(resv_add(resv, NULL, true) == B_OK);
	CHECK(resv.count == 2);
	CHECK(!resv_idle(resv, false) && !resv_idle(resv, true));

	AgxFence* fence;
	// a read waits for the writer only
	CHECK(resv_fence(resv, false, &fence) == B_OK && fence == writer);
	fence_put(fence);
	// a write for both
	CHECK(resv_fence(resv, true, &fence) == B_OK && fence != NULL
		&& fence->child_count == 2);
	fence_put(fence);

	fence_signal(writer, B_OK);
	CHECK(resv_idle(resv, false) && !resv_idle(resv, true));
	CHECK(resv.count == 1);
	CHECK(resv_fence(resv, false, &fence) == B_OK && fence == NULL);
	fence_signal(reader, B_OK);
	CHECK(resv_idle(resv, true) && resv.count == 0);

	// full: one merged writer's fence
	AgxFence* fences[AGX_RESV_ENTRIES + 1];
	for (uint32 i = 0; i < B_COUNT_OF(fences); i++) {
		fences[i] = fence_create(10 + i, 1);
		CHECK(resv_add(resv, fences[i], i == 3) == B_OK);
	}
	CHECK(resv.count == 1 && resv.entries[0].write);
	CHECK(fence_count(resv.entries[0].fence) == B_COUNT_OF(fences));
	CHECK(!resv_idle(resv, false));
	for (uint32 i = 0; i < B_COUNT_OF(fences); i++)
		fence_signal(fences[i], B_OK);
	CHECK(resv_idle(resv, true) && resv.count == 0);
	for (uint32 i = 0; i < B_COUNT_OF(fences); i++)
		fence_put(fences[i]);

	resv_add(resv, reader, false);
	resv_clear(resv);
	fence_put(writer);
	fence_put(reader);
}


//	#pragma mark - a shared buffer between two files


/*	A model of agx_uapi.cpp's _ReleaseBo() and _FreeDeferred(): files with
	jobs in flight (by sequence number, retired in order), deferred
	entries, and a buffer whose memory is "freed" (a flag) by the last
	reference. The model asks buffer_release() what to do, as the driver
	does.
*/
struct Buffer {
	int32	refs;
	bool	shared;
	bool	freed;		// the memory
	bool	deleted;	// the object
};

struct Deferred {
	Deferred*	next;
	Buffer*		buffer;	// a reference, or NULL: memory
	Buffer*		memory;
	uint64		before;
};

struct File {
	uint64		next_seq;
	uint64		oldest;	// the oldest job in flight, or next_seq
	Deferred*	deferred;

	bool Busy() const { return oldest < next_seq; }
};

static uint32 sUsedAfterFree = 0;

static void release(File* file, Buffer* buffer);

static void
free_deferred(File* file)
{
	Deferred** link = &file->deferred;
	while (*link != NULL) {
		Deferred* entry = *link;
		if (entry->before <= file->oldest) {
			*link = entry->next;
			if (entry->buffer != NULL)
				release(NULL, entry->buffer);
			else
				entry->memory->freed = true;
			delete entry;
		} else
			link = &entry->next;
	}
}

static void
release(File* file, Buffer* buffer)
{
	bool busy = file != NULL && file->Busy();
	switch (buffer_release(buffer->shared, buffer->refs, busy)) {
		case AGX_RELEASE_KEEP:
			buffer->refs--;
			break;
		case AGX_RELEASE_DEFER_REFERENCE:
			file->deferred = new Deferred{file->deferred, buffer, NULL,
				file->next_seq};
			break;
		case AGX_RELEASE_DEFER_MEMORY:
			buffer->refs--;
			file->deferred = new Deferred{file->deferred, NULL, buffer,
				file->next_seq};
			buffer->deleted = true;
			break;
		case AGX_RELEASE_FREE:
			buffer->refs--;
			buffer->freed = true;
			buffer->deleted = true;
			break;
	}
}

//!	A job of \a file (that reads the buffer) runs from now until
//!	retire_all().
static void
submit(File& file)
{
	file.next_seq++;
}

static void
retire_all(File& file, Buffer& buffer, bool jobsUseIt)
{
	// what the GPU would read while jobs are in flight
	if (jobsUseIt && file.Busy() && buffer.freed)
		sUsedAfterFree++;
	file.oldest = file.next_seq;
	free_deferred(&file);
}


static void
test_shared_buffer()
{
	CHECK(buffer_release(false, 2, true) == AGX_RELEASE_KEEP);
	CHECK(buffer_release(false, 1, true) == AGX_RELEASE_DEFER_MEMORY);
	CHECK(buffer_release(false, 1, false) == AGX_RELEASE_FREE);
	CHECK(buffer_release(true, 1, true) == AGX_RELEASE_DEFER_REFERENCE);
	CHECK(buffer_release(true, 3, true) == AGX_RELEASE_DEFER_REFERENCE);
	CHECK(buffer_release(true, 2, false) == AGX_RELEASE_KEEP);
	CHECK(buffer_release(true, 1, false) == AGX_RELEASE_FREE);

	for (int order = 0; order < 4; order++) {
		// A made the buffer, exported it (a descriptor), B imported it;
		// both bound it and submitted jobs that read it
		File a = { 1, 1, NULL };
		File b = { 1, 1, NULL };
		Buffer buffer = { 1, false, false, false };	// A's handle
		buffer.refs++;		// A's mapping
		submit(a);			// a job of A, before the export
		// the export: shared; A's own reference waits for A's jobs
		buffer.shared = true;
		buffer.refs++;
		release(&a, &buffer);
		buffer.refs++;		// the descriptor
		buffer.refs++;		// B's handle
		buffer.refs++;		// B's mapping
		submit(b);

		// everyone lets go while the jobs run: A unmaps and closes, the
		// descriptor is closed, B unmaps and closes
		release(&a, &buffer);
		release(&a, &buffer);
		release(NULL, &buffer);
		release(&b, &buffer);
		release(&b, &buffer);
		CHECK(!buffer.freed);

		// the jobs end in either order (and the files' later, unrelated
		// jobs do not hold it back)
		if (order & 1) {
			retire_all(a, buffer, true);
			CHECK(!buffer.freed);
			retire_all(b, buffer, true);
		} else {
			retire_all(b, buffer, true);
			CHECK(!buffer.freed);
			retire_all(a, buffer, true);
		}
		CHECK(buffer.freed && buffer.refs == 0);
		CHECK(a.deferred == NULL && b.deferred == NULL);
		(void)order;
	}
	CHECK(sUsedAfterFree == 0);

	// a buffer never shared: freed after its own file's jobs, as before
	File c = { 1, 1, NULL };
	Buffer own = { 2, false, false, false };
	submit(c);
	release(&c, &own);
	release(&c, &own);
	CHECK(!own.freed && own.deleted);
	retire_all(c, own, true);
	CHECK(own.freed);

	// the case the export reference is for: A unmaps it (jobs running),
	// exports it later, the importer lets go last while A's job runs
	File d = { 1, 1, NULL };
	File e = { 1, 1, NULL };
	Buffer late = { 2, false, false, false };	// handle + mapping
	submit(d);
	release(&d, &late);				// unmapped while the job runs
	late.shared = true;				// exported now
	late.refs++;
	release(&d, &late);				// _ShareBo(): deferred
	late.refs++;					// the descriptor
	late.refs++;					// E's handle
	release(&d, &late);				// A closes its handle (deferred)
	release(NULL, &late);			// the descriptor is closed
	release(&e, &late);				// E closes (E idle: no deferral)
	CHECK(!late.freed);				// A's job still reads it
	retire_all(d, late, true);
	CHECK(late.freed && late.refs == 0);
}


int
main()
{
	test_fences();
	test_merge();
	test_syncobjs();
	test_resv();
	test_shared_buffer();
	if (sFailures != 0) {
		fprintf(stderr, "sync_test: %d checks failed\n", sFailures);
		return 1;
	}
	printf("sync_test: all passed\n");
	return 0;
}
