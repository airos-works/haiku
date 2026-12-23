/*
 * Copyright 2023, Haiku, Inc. All rights reserved.
 * Copyright 2018, Jérôme Duval, jerome.duval@gmail.com.
 * Copyright 2015, Hamish Morrison, hamishm53@gmail.com.
 * Copyright 2010, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Distributed under the terms of the MIT License.
 */


#include <user_mutex.h>
#include <user_mutex_defs.h>

#include <condition_variable.h>
#include <kernel.h>
#include <lock.h>
#include <smp.h>
#include <syscall_restart.h>
#include <util/AutoLock.h>
#include <util/ThreadAutoLock.h>
#include <vm/vm.h>
#include <vm/VMArea.h>
#include <arch/cpu.h>
#include <arch/generic/user_memory.h>


/*! One UserMutexEntry corresponds to one mutex address. It exists as long as
 * somebody waits (or is about to) and is protected by its bucket's lock.
 */
struct UserMutexEntry {
	generic_addr_t		address;
	UserMutexEntry*		hash_next;
	int32				ref_count;
		// the threads in user_mutex_lock() and the like, not the unblockers

	ConditionVariable	condition;
	int32				starving;
		// waiters that lost the released mutex kMaxCompeteLosses times; as
		// long as there are any, unlocking hands the mutex over again
};

/*! The entries of a team (or of all process-shared mutexes), by address.
 *
 * An ordinary pthread_cond_wait() inserts an entry and removes it again. With
 * one lock for the whole table, all threads of a team that wait for unrelated
 * things met there; now they only do if their addresses share a bucket.
 *
 * The lock also controls the "waiting" state of the bucket's mutexes: waiters
 * hold it from looking at the mutex until they have been added to the
 * condition, unblockers while they notify it. That way, unblockers can be
 * sure that no waiters will start waiting during unblock, and they can thus
 * safely (without races) unset WAITING.
 *
 * It is a mutex and not an rw_lock, as it is held for a few instructions only:
 * an rw_lock is handed over to a sleeping writer, which then keeps everybody
 * else waiting until it has been scheduled.
 *
 * No thread ever holds the locks of two buckets.
 */
struct UserMutexBucket {
	mutex				lock;
	UserMutexEntry*		entries;

	UserMutexEntry* Lookup(generic_addr_t address) const
	{
		UserMutexEntry* entry = entries;
		while (entry != NULL && entry->address != address)
			entry = entry->hash_next;
		return entry;
	}

	void Insert(UserMutexEntry* entry)
	{
		entry->hash_next = entries;
		entries = entry;
	}

	void Remove(UserMutexEntry* entry)
	{
		UserMutexEntry** link = &entries;
		while (*link != entry)
			link = &(*link)->hash_next;
		*link = entry->hash_next;
	}
} CACHE_LINE_ALIGN;


struct user_mutex_context {
	static const uint32 kBucketBits = 6;
	static const uint32 kBucketCount = 1 << kBucketBits;

	UserMutexBucket buckets[kBucketCount];

	void Init(const char* name)
	{
		for (uint32 i = 0; i < kBucketCount; i++) {
			mutex_init(&buckets[i].lock, name);
			buckets[i].entries = NULL;
		}
	}

	~user_mutex_context()
	{
		for (uint32 i = 0; i < kBucketCount; i++) {
			// This should be empty at this point in team destruction.
			ASSERT(buckets[i].entries == NULL);
			mutex_destroy(&buckets[i].lock);
		}
	}

	UserMutexBucket& BucketFor(generic_addr_t address)
	{
		// Mutexes are often at the same offset of equally spaced objects, so
		// all bits of the address have to count (Fibonacci hashing).
		const uint64 hash = (uint64)(address >> 2) * 0x9e3779b97f4a7c15ULL;
		return buckets[hash >> (64 - kBucketBits)];
	}
};
static char sSharedUserMutexContextStorage[sizeof(user_mutex_context)]
	CACHE_LINE_ALIGN;
static user_mutex_context& sSharedUserMutexContext
	= *(user_mutex_context*)sSharedUserMutexContextStorage;
static const char* kUserMutexEntryType = "umtx entry";

// The wait status of a waiter woken because the mutex was released rather
// than handed to it (B_USER_MUTEX_UNBLOCK_RELEASED): it competes for the mutex
// with the threads that are running. It never leaves the kernel.
static const status_t kUserMutexCompete = B_GENERAL_ERROR_BASE + 0xfff0;

// A waiter that found the mutex taken this many times after being woken to
// compete for it is handed the mutex, so that it cannot starve.
static const int32 kMaxCompeteLosses = 2;


// #pragma mark - user atomics


static int32
user_atomic_or(int32* value, int32 orValue, bool isWired)
{
	int32 result;
	if (isWired) {
		arch_cpu_enable_user_access();
		result = atomic_or(value, orValue);
		arch_cpu_disable_user_access();
		return result;
	}

	return user_access([=, &result] {
		result = atomic_or(value, orValue);
	}) ? result : INT32_MIN;
}


static int32
user_atomic_and(int32* value, int32 andValue, bool isWired)
{
	int32 result;
	if (isWired) {
		arch_cpu_enable_user_access();
		result = atomic_and(value, andValue);
		arch_cpu_disable_user_access();
		return result;
	}

	return user_access([=, &result] {
		result = atomic_and(value, andValue);
	}) ? result : INT32_MIN;
}


static int32
user_atomic_get(int32* value, bool isWired)
{
	int32 result;
	if (isWired) {
		arch_cpu_enable_user_access();
		result = atomic_get(value);
		arch_cpu_disable_user_access();
		return result;
	}

	return user_access([=, &result] {
		result = atomic_get(value);
	}) ? result : INT32_MIN;
}


static int32
user_atomic_test_and_set(int32* value, int32 newValue, int32 testAgainst,
	bool isWired)
{
	int32 result;
	if (isWired) {
		arch_cpu_enable_user_access();
		result = atomic_test_and_set(value, newValue, testAgainst);
		arch_cpu_disable_user_access();
		return result;
	}

	return user_access([=, &result] {
		result = atomic_test_and_set(value, newValue, testAgainst);
	}) ? result : INT32_MIN;
}


// #pragma mark - user mutex context


static int
dump_user_mutex(int argc, char** argv)
{
	if (argc != 2) {
		print_debugger_command_usage(argv[0]);
		return 0;
	}

	addr_t threadID = parse_expression(argv[1]);
	if (threadID == 0)
		return 0;

	Thread* thread = Thread::GetDebug(threadID);
	if (thread == NULL) {
		kprintf("no such thread\n");
		return 0;
	}

	if (thread->wait.type != THREAD_BLOCK_TYPE_CONDITION_VARIABLE) {
		kprintf("thread is not blocked on cvar (thus not user_mutex)\n");
		return 0;
	}

	ConditionVariable* variable = (ConditionVariable*)thread->wait.object;
	if (variable->ObjectType() != kUserMutexEntryType) {
		kprintf("thread is not blocked on user_mutex\n");
		return 0;
	}

	UserMutexEntry* entry = (UserMutexEntry*)variable->Object();

	const bool physical = sSharedUserMutexContext
		.BucketFor(entry->address).Lookup(entry->address) == entry;
	kprintf("user mutex entry %p\n", entry);
	kprintf("  address:  0x%" B_PRIxPHYSADDR " (%s)\n", entry->address,
		physical ? "physical" : "virtual");
	kprintf("  refcount: %" B_PRId32 "\n", entry->ref_count);

	int32 mutex = 0;
	status_t status = B_ERROR;
	if (!physical) {
		status = debug_memcpy(thread->team->id, &mutex,
			(void*)entry->address, sizeof(mutex));
	}

	if (status == B_OK)
		kprintf("  mutex:    0x%" B_PRIx32 "\n", mutex);

	entry->condition.Dump();

	return 0;
}


void
user_mutex_init()
{
	new(&sSharedUserMutexContext) user_mutex_context;
	sSharedUserMutexContext.Init("shared user mutex table");

	add_debugger_command_etc("user_mutex", &dump_user_mutex,
		"Dump user-mutex info",
		"<thread>\n"
		"Prints info about the user-mutex a thread is blocked on.\n"
		"  <thread>  - Thread ID that is blocked on a user mutex\n", 0);
}


status_t
allocate_team_user_mutex_context(Team* team)
{
	team->AssertLocked();
	if (team->user_mutex_context != NULL)
		return B_OK;

	struct user_mutex_context* context = new(std::nothrow) user_mutex_context;
	if (context == NULL)
		return B_NO_MEMORY;

	context->Init("user mutex table");

	team->user_mutex_context = context;
	return B_OK;
}


void
delete_user_mutex_context(struct user_mutex_context* context)
{
	delete context;
}


/*! Returns the entry for \a address with a reference for the caller, creating
 * it if there is none. The bucket must be locked.
 */
static UserMutexEntry*
get_user_mutex_entry(UserMutexBucket& bucket, generic_addr_t address)
{
	ASSERT_LOCKED_MUTEX(&bucket.lock);

	UserMutexEntry* entry = bucket.Lookup(address);
	if (entry != NULL) {
		entry->ref_count++;
		return entry;
	}

	entry = new(std::nothrow) UserMutexEntry;
	if (entry == NULL) {
		panic("UserMutexEntry allocation failed!");
		return NULL;
	}

	entry->address = address;
	entry->ref_count = 1;
	entry->starving = 0;
	entry->condition.Init(entry, kUserMutexEntryType);

	bucket.Insert(entry);
	return entry;
}


/*! Drops a reference; unlocks the bucket. */
static void
put_user_mutex_entry(UserMutexBucket& bucket, UserMutexEntry* entry,
	MutexLocker& locker)
{
	ASSERT_LOCKED_MUTEX(&bucket.lock);

	const bool unused = --entry->ref_count == 0;
	if (unused)
		bucket.Remove(entry);
	locker.Unlock();

	if (unused)
		delete entry;
}


/*! Waits with the bucket unlocked; it is locked again on return. */
static status_t
user_mutex_wait_locked(UserMutexEntry* entry,
	uint32 flags, bigtime_t timeout, MutexLocker& locker)
{
	ConditionVariableEntry waiter;
	entry->condition.Add(&waiter);
	locker.Unlock();

	const status_t status = waiter.Wait(flags, timeout);

	locker.Lock();
	return status;
}


static bool
user_mutex_prepare_to_lock(UserMutexEntry* entry, int32* mutex, bool isWired)
{
	int32 oldValue = user_atomic_or(mutex,
		B_USER_MUTEX_LOCKED | B_USER_MUTEX_WAITING, isWired);
	if ((oldValue & B_USER_MUTEX_LOCKED) == 0
			|| (oldValue & B_USER_MUTEX_DISABLED) != 0) {
		// possibly unset waiting flag
		if ((oldValue & B_USER_MUTEX_WAITING) == 0
			&& entry->condition.EntriesCount() == 0) {
			user_atomic_and(mutex, ~(int32)B_USER_MUTEX_WAITING, isWired);
		}
		return true;
	}

	return false;
}


static status_t
user_mutex_lock_locked(UserMutexEntry* entry, int32* mutex,
	uint32 flags, bigtime_t timeout, MutexLocker& locker, bool isWired)
{
	if (user_mutex_prepare_to_lock(entry, mutex, isWired))
		return B_OK;

	int32 losses = 0;
	status_t error;
	while (true) {
		error = user_mutex_wait_locked(entry, flags, timeout, locker);
		if (error != kUserMutexCompete)
			break;

		// The mutex was released, not handed to us: try to take it. If a
		// running thread was faster, the attempt has set WAITING again, so
		// that thread's unlock will wake a waiter; wait again.
		if (user_mutex_prepare_to_lock(entry, mutex, isWired)) {
			error = B_OK;
			break;
		}

		if (++losses == kMaxCompeteLosses)
			entry->starving++;
	}

	if (losses >= kMaxCompeteLosses)
		entry->starving--;

	// possibly unset waiting flag
	if (error != B_OK && entry->condition.EntriesCount() == 0)
		user_atomic_and(mutex, ~(int32)B_USER_MUTEX_WAITING, isWired);

	return error;
}


static void
user_mutex_unblock(UserMutexEntry* entry, int32* mutex, uint32 flags, bool isWired)
{
	if (entry->condition.EntriesCount() == 0) {
		// Nobody is actually waiting at present.
		user_atomic_and(mutex, ~(int32)B_USER_MUTEX_WAITING, isWired);
		return;
	}

	if ((flags & (B_USER_MUTEX_UNBLOCK_ALL | B_USER_MUTEX_UNBLOCK_RELEASED))
			== B_USER_MUTEX_UNBLOCK_RELEASED
		&& entry->starving == 0) {
		// The caller has released the mutex. Wake one waiter to compete for
		// it rather than handing it the mutex: handing it over makes every
		// other locker wait until that thread has been scheduled, and so
		// separates all critical sections by a wake-up (a lock convoy). If a
		// running thread has taken the mutex in the meantime, there is no
		// need to wake anyone: WAITING is still set, so its unlock comes here.
		const int32 value = user_atomic_get(mutex, isWired);
		if ((value & B_USER_MUTEX_DISABLED) != 0)
			entry->condition.NotifyAll(B_OK);
		else if ((value & B_USER_MUTEX_LOCKED) == 0)
			entry->condition.NotifyOne(kUserMutexCompete);

		if (entry->condition.EntriesCount() == 0)
			user_atomic_and(mutex, ~(int32)B_USER_MUTEX_WAITING, isWired);
		return;
	}

	int32 oldValue = 0;
	if ((flags & B_USER_MUTEX_UNBLOCK_ALL) == 0) {
		// This is not merely an unblock, but a hand-off.
		oldValue = user_atomic_or(mutex, B_USER_MUTEX_LOCKED, isWired);
		if ((oldValue & B_USER_MUTEX_LOCKED) != 0)
			return;
	}

	if ((flags & B_USER_MUTEX_UNBLOCK_ALL) != 0
			|| (oldValue & B_USER_MUTEX_DISABLED) != 0) {
		// unblock all waiting threads
		entry->condition.NotifyAll(B_OK);
	} else {
		if (!entry->condition.NotifyOne(B_OK))
			user_atomic_and(mutex, ~(int32)B_USER_MUTEX_LOCKED, isWired);
	}

	if (entry->condition.EntriesCount() == 0)
		user_atomic_and(mutex, ~(int32)B_USER_MUTEX_WAITING, isWired);
}


static status_t
user_mutex_sem_acquire_locked(UserMutexEntry* entry, int32* sem,
	uint32 flags, bigtime_t timeout, MutexLocker& locker, bool isWired)
{
	// The semaphore may have been released in the meantime, and we also
	// need to mark it as contended if it isn't already.
	int32 oldValue = user_atomic_get(sem, isWired);
	while (oldValue > -1) {
		int32 value = user_atomic_test_and_set(sem, oldValue - 1, oldValue, isWired);
		if (value == oldValue && value > 0)
			return B_OK;
		oldValue = value;
	}

	return user_mutex_wait_locked(entry, flags,
		timeout, locker);
}


static void
user_mutex_sem_release(UserMutexEntry* entry, int32* sem, bool isWired)
{
	// The woken thread may reuse the semaphore's memory at once, so we must
	// not touch *sem after waking it. No waiter can be added while we hold
	// the bucket's lock: if there is just one, mark the semaphore uncontended.
	if (entry != NULL && entry->condition.EntriesCount() == 1)
		user_atomic_test_and_set(sem, 0, -1, isWired);

	if (entry == NULL || entry->condition.NotifyOne(B_OK) == 0) {
		// no waiters - mark as uncontended and release
		int32 oldValue = user_atomic_get(sem, isWired);
		while (true) {
			int32 inc = oldValue < 0 ? 2 : 1;
			int32 value = user_atomic_test_and_set(sem, oldValue + inc, oldValue, isWired);
			if (value == oldValue)
				return;
			oldValue = value;
		}
	}
}


// #pragma mark - syscalls


struct UserMutexContextFetcher {
	UserMutexContextFetcher(int32* mutex, uint32 flags)
		:
		fInitStatus(B_OK),
		fShared((flags & B_USER_MUTEX_SHARED) != 0),
		fAddress(0)
	{
		if (!fShared) {
			fContext = thread_get_current_thread()->team->user_mutex_context;
			if (fContext == NULL) {
				// This should only happen for single-threaded applications (some
				// appear to use mutexes as a sleep mechanism), as the context gets
				// allocated on the creation of a second thread.
				Team* team = thread_get_current_thread()->team;
				team->Lock();
				fInitStatus = allocate_team_user_mutex_context(team);
				fContext = team->user_mutex_context;
				team->Unlock();
				if (fInitStatus != B_OK)
					return;
			}

			fAddress = (addr_t)mutex;
		} else {
			fContext = &sSharedUserMutexContext;

			// wire the page and get the physical address
			fInitStatus = vm_wire_page(B_CURRENT_TEAM, (addr_t)mutex, true,
				&fWiringInfo);
			if (fInitStatus != B_OK)
				return;
			fAddress = fWiringInfo.physicalAddress;
		}
	}

	~UserMutexContextFetcher()
	{
		if (fInitStatus != B_OK)
			return;

		if (fShared)
			vm_unwire_page(&fWiringInfo);
	}

	status_t InitCheck() const
		{ return fInitStatus; }

	UserMutexBucket& Bucket() const
		{ return fContext->BucketFor(fAddress); }

	generic_addr_t Address() const
		{ return fAddress; }

	bool IsWired() const
		{ return fShared; }

private:
	status_t fInitStatus;
	bool fShared;
	struct user_mutex_context* fContext;
	VMPageWiringInfo fWiringInfo;
	generic_addr_t fAddress;
};


static status_t
user_mutex_lock(int32* mutex, const char* name, uint32 flags, bigtime_t timeout)
{
	UserMutexContextFetcher contextFetcher(mutex, flags);
	if (contextFetcher.InitCheck() != B_OK)
		return contextFetcher.InitCheck();

	// get the lock
	UserMutexBucket& bucket = contextFetcher.Bucket();
	MutexLocker locker(bucket.lock);
	UserMutexEntry* entry = get_user_mutex_entry(bucket,
		contextFetcher.Address());
	if (entry == NULL)
		return B_NO_MEMORY;
	status_t error = user_mutex_lock_locked(entry, mutex, flags, timeout,
		locker, contextFetcher.IsWired());
	put_user_mutex_entry(bucket, entry, locker);

	return error;
}


static status_t
user_mutex_switch_lock(int32* fromMutex, uint32 fromFlags,
	int32* toMutex, const char* name, uint32 toFlags, bigtime_t timeout)
{
	UserMutexContextFetcher fromFetcher(fromMutex, fromFlags);
	if (fromFetcher.InitCheck() != B_OK)
		return fromFetcher.InitCheck();

	UserMutexContextFetcher toFetcher(toMutex, toFlags);
	if (toFetcher.InitCheck() != B_OK)
		return toFetcher.InitCheck();

	// unlock the first mutex and lock the second one
	UserMutexBucket& toBucket = toFetcher.Bucket();
	MutexLocker toLocker(toBucket.lock);
	UserMutexEntry* toEntry = get_user_mutex_entry(toBucket,
		toFetcher.Address());
	if (toEntry == NULL)
		return B_NO_MEMORY;

	ConditionVariableEntry waiter;
	const bool alreadyLocked = user_mutex_prepare_to_lock(toEntry, toMutex,
		toFetcher.IsWired());
	if (!alreadyLocked)
		toEntry->condition.Add(&waiter);
	toLocker.Unlock();

	const int32 oldValue = user_atomic_and(fromMutex,
		~(int32)B_USER_MUTEX_LOCKED, fromFetcher.IsWired());
	if ((oldValue & B_USER_MUTEX_WAITING) != 0) {
		UserMutexBucket& fromBucket = fromFetcher.Bucket();
		MutexLocker fromLocker(fromBucket.lock);
		UserMutexEntry* fromEntry = fromBucket.Lookup(fromFetcher.Address());
		if (fromEntry != NULL) {
			user_mutex_unblock(fromEntry, fromMutex, fromFlags,
				fromFetcher.IsWired());
		}
	}

	status_t error = B_OK;
	if (!alreadyLocked)
		error = waiter.Wait(toFlags, timeout);

	toLocker.Lock();
	if (error == kUserMutexCompete) {
		// Only if someone unlocked the second mutex with
		// B_USER_MUTEX_UNBLOCK_RELEASED: compete for it like a locker.
		error = user_mutex_lock_locked(toEntry, toMutex, toFlags, timeout,
			toLocker, toFetcher.IsWired());
	}
	put_user_mutex_entry(toBucket, toEntry, toLocker);

	return error;
}


status_t
_user_mutex_lock(int32* mutex, const char* name, uint32 flags,
	bigtime_t timeout)
{
	if (mutex == NULL || !IS_USER_ADDRESS(mutex) || (addr_t)mutex % 4 != 0)
		return B_BAD_ADDRESS;

	syscall_restart_handle_timeout_pre(flags, timeout);

	status_t error = user_mutex_lock(mutex, name, flags | B_CAN_INTERRUPT,
		timeout);

	return syscall_restart_handle_timeout_post(error, timeout);
}


status_t
_user_mutex_unblock(int32* mutex, uint32 flags)
{
	if (mutex == NULL || !IS_USER_ADDRESS(mutex) || (addr_t)mutex % 4 != 0)
		return B_BAD_ADDRESS;

	UserMutexContextFetcher contextFetcher(mutex, flags);
	if (contextFetcher.InitCheck() != B_OK)
		return contextFetcher.InitCheck();

	// In the case where there is no entry, we must hold the bucket's lock until
	// we unset WAITING, because otherwise some other thread could initiate a wait.
	UserMutexBucket& bucket = contextFetcher.Bucket();
	MutexLocker locker(bucket.lock);
	UserMutexEntry* entry = bucket.Lookup(contextFetcher.Address());
	if (entry == NULL)
		user_atomic_and(mutex, ~(int32)B_USER_MUTEX_WAITING, contextFetcher.IsWired());
	else
		user_mutex_unblock(entry, mutex, flags, contextFetcher.IsWired());

	return B_OK;
}


status_t
_user_mutex_switch_lock(int32* fromMutex, uint32 fromFlags,
	int32* toMutex, const char* name, uint32 toFlags, bigtime_t timeout)
{
	if (fromMutex == NULL || !IS_USER_ADDRESS(fromMutex)
			|| (addr_t)fromMutex % 4 != 0 || toMutex == NULL
			|| !IS_USER_ADDRESS(toMutex) || (addr_t)toMutex % 4 != 0) {
		return B_BAD_ADDRESS;
	}

	return user_mutex_switch_lock(fromMutex, fromFlags, toMutex, name,
		toFlags | B_CAN_INTERRUPT, timeout);
}


status_t
_user_mutex_sem_acquire(int32* sem, const char* name, uint32 flags,
	bigtime_t timeout)
{
	if (sem == NULL || !IS_USER_ADDRESS(sem) || (addr_t)sem % 4 != 0)
		return B_BAD_ADDRESS;

	syscall_restart_handle_timeout_pre(flags, timeout);

	UserMutexContextFetcher contextFetcher(sem, flags);
	if (contextFetcher.InitCheck() != B_OK)
		return contextFetcher.InitCheck();

	UserMutexBucket& bucket = contextFetcher.Bucket();
	MutexLocker locker(bucket.lock);
	UserMutexEntry* entry = get_user_mutex_entry(bucket,
		contextFetcher.Address());
	if (entry == NULL)
		return B_NO_MEMORY;
	status_t error = user_mutex_sem_acquire_locked(entry, sem,
		flags | B_CAN_INTERRUPT, timeout, locker, contextFetcher.IsWired());
	put_user_mutex_entry(bucket, entry, locker);

	return syscall_restart_handle_timeout_post(error, timeout);
}


status_t
_user_mutex_sem_release(int32* sem, uint32 flags)
{
	if (sem == NULL || !IS_USER_ADDRESS(sem) || (addr_t)sem % 4 != 0)
		return B_BAD_ADDRESS;

	UserMutexContextFetcher contextFetcher(sem, flags);
	if (contextFetcher.InitCheck() != B_OK)
		return contextFetcher.InitCheck();

	UserMutexBucket& bucket = contextFetcher.Bucket();
	MutexLocker locker(bucket.lock);
	user_mutex_sem_release(bucket.Lookup(contextFetcher.Address()), sem,
		contextFetcher.IsWired());

	return B_OK;
}
