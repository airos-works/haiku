/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	malloc() gives threads that wait for each other a pool of their own. More
	threads than there are pools at first allocate here, and free what others
	have allocated, while the process forks: every block has to keep its
	content, and the heap has to work in the child processes, too.
*/


#include <errno.h>
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <OS.h>


static const int kThreadCount = 24;
static const int kSlotCount = 512;
static const int kForkCount = 40;
static const bigtime_t kDuration = 3000000;
static const int kDeadline = 60;
	// seconds

static void* sSlots[kSlotCount];
static int32 sStop = 0;


struct Block {
	uint32	size;
	uint32	seed;
	uint8	data[0];
};


static void
fail(const char* what)
{
	fprintf(stderr, "FAILED: %s\n", what);
	_exit(1);
}


static Block*
create_block(uint32& seed)
{
	seed = seed * 1103515245 + 12345;
	uint32 size = (seed >> 8) % 600;
	if ((seed >> 24) % 64 == 0)
		size *= 40;
	Block* block = (Block*)malloc(sizeof(Block) + size);
	if (block == NULL)
		fail("malloc()");
	block->size = size;
	block->seed = seed;
	memset(block->data, (uint8)seed, size);
	return block;
}


static void
delete_block(Block* block)
{
	if (block == NULL)
		return;
	for (uint32 i = 0; i < block->size; i++) {
		if (block->data[i] != (uint8)block->seed)
			fail("a block was overwritten");
	}
	if (malloc_usable_size(block) < sizeof(Block) + block->size)
		fail("malloc_usable_size()");
	free(block);
}


static void*
run_allocations(void* data)
{
	uint32 seed = (uint32)(addr_t)data;
	Block* own[64] = {};
	while (atomic_get(&sStop) == 0) {
		for (int i = 0; i < 1000; i++) {
			Block* block = create_block(seed);
			int index = (seed >> 16) % 64;
			delete_block(own[index]);
			own[index] = block;
		}
		// blocks that another thread may free
		for (int i = 0; i < 20; i++) {
			Block* block = create_block(seed);
			delete_block((Block*)__sync_lock_test_and_set(
				&sSlots[(seed >> 16) % kSlotCount], (void*)block));
		}
	}
	for (int i = 0; i < 64; i++)
		delete_block(own[i]);
	return NULL;
}


static void*
run_child_allocations(void* data)
{
	uint32 seed = 4711;
	for (int i = 0; i < 1000; i++)
		delete_block(create_block(seed));
	return NULL;
}


static void
run_child()
{
	alarm(kDeadline);

	uint32 seed = 1;
	for (int i = 0; i < 1000; i++)
		delete_block(create_block(seed));
	for (int i = 0; i < kSlotCount; i++)
		delete_block((Block*)sSlots[i]);

	pthread_t thread;
	if (pthread_create(&thread, NULL, &run_child_allocations, NULL) != 0
		|| pthread_join(thread, NULL) != 0) {
		fail("thread in the child process");
	}
	_exit(0);
}


int
main()
{
	alarm(kDeadline);

	const bigtime_t end = system_time() + kDuration;
	pthread_t threads[kThreadCount];
	for (int i = 0; i < kThreadCount; i++) {
		if (pthread_create(&threads[i], NULL, &run_allocations,
				(void*)(addr_t)(i + 1)) != 0) {
			fail("pthread_create()");
		}
	}

	int forks = 0;
	while (forks < kForkCount || system_time() < end) {
		if (forks < kForkCount) {
			pid_t child = fork();
			if (child < 0)
				fail("fork()");
			if (child == 0)
				run_child();
			int status;
			while (waitpid(child, &status, 0) < 0) {
				if (errno != EINTR)
					fail("waitpid()");
			}
			if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
				fail("a child process");
			forks++;
		}
		snooze(10000);
	}

	atomic_set(&sStop, 1);
	for (int i = 0; i < kThreadCount; i++)
		pthread_join(threads[i], NULL);
	for (int i = 0; i < kSlotCount; i++)
		delete_block((Block*)sSlots[i]);

	printf("ok\n");
	return 0;
}
