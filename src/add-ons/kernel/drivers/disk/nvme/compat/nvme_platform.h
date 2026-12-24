/*
 * Copyright 2019-2022, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Augustin Cavalier <waddlesplash>
 */
#ifndef __NVME_PLATFORM_H__
#define __NVME_PLATFORM_H__

#include <interrupts.h>
#include <lock.h>


#define pthread_mutex_t				recursive_lock
#undef PTHREAD_RECURSIVE_MUTEX_INITIALIZER
#define PTHREAD_RECURSIVE_MUTEX_INITIALIZER	RECURSIVE_LOCK_INITIALIZER(__FUNCTION__)
#define pthread_mutex_init(mtx, attr) recursive_lock_init(mtx, __FUNCTION__)
#define pthread_mutex_destroy		recursive_lock_destroy
#define pthread_mutex_lock			recursive_lock_lock
#define pthread_mutex_unlock		recursive_lock_unlock


// The lock of a queue pair. The interrupt handler takes it as well, to complete
// commands: nothing that waits or takes long may happen with it held.
typedef spinlock nvme_queue_lock;

static inline void
nvme_queue_lock_init(nvme_queue_lock* lock)
{
	B_INITIALIZE_SPINLOCK(lock);
}

static inline cpu_status
nvme_queue_lock_lock(nvme_queue_lock* lock)
{
	cpu_status state = disable_interrupts();
	acquire_spinlock(lock);
	return state;
}

static inline void
nvme_queue_lock_unlock(nvme_queue_lock* lock, cpu_status state)
{
	release_spinlock(lock);
	restore_interrupts(state);
}


#endif /* __NVME_PLATFORM_H__ */
