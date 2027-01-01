/*
 * Copyright 2010-2011, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Copyright 2002-2010, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 *
 * Copyright 2001-2002, Travis Geiselbrecht. All rights reserved.
 * Distributed under the terms of the NewOS License.
 */


#include <string.h>
#include <stdlib.h>

#include <algorithm>

#include <KernelExport.h>
#include <OS.h>

#include <AutoDeleter.h>
#include <BinarySemaphore.h>

#include <arch/cpu.h>
#include <arch/vm_translation_map.h>
#include <block_cache.h>
#include <boot/kernel_args.h>
#include <condition_variable.h>
#include <elf.h>
#include <heap.h>
#include <kernel.h>
#include <low_resource_manager.h>
#include <smp.h>
#include <thread.h>
#include <tracing.h>
#include <util/AutoLock.h>
#include <util/MaintenanceTimeout.h>
#include <vm/vm.h>
#include <vm/vm_priv.h>
#include <vm/vm_page.h>
#include <vm/VMAddressSpace.h>
#include <vm/VMArea.h>
#include <vm/VMCache.h>

#include "VMAnonymousCache.h"
#include "VMPageQueue.h"
#include "ModifiedPageQueue.h"


//#define TRACE_VM_PAGE
#ifdef TRACE_VM_PAGE
#	define TRACE(x) dprintf x
#else
#	define TRACE(x) ;
#endif

//#define TRACE_VM_DAEMONS
#ifdef TRACE_VM_DAEMONS
#define TRACE_DAEMON(x...) dprintf(x)
#else
#define TRACE_DAEMON(x...) do {} while (false)
#endif

//#define TRACK_PAGE_USAGE_STATS	1

#define PAGE_ASSERT(page, condition)	\
	ASSERT_PRINT((condition), "page: %p", (page))

#define SCRUB_SIZE 256
	// this many pages will be cleared at once in the page scrubber thread

#if B_HAIKU_64_BIT && !DEBUG_PAGE_QUEUE && !DEBUG_PAGE_ACCESS \
	&& !VM_PAGE_ALLOCATION_TRACKING_AVAILABLE
// There is one for every page of the physical address range.
STATIC_ASSERT(sizeof(vm_page) == 48);
#endif


// The page reserve an allocation of the certain priority must not touch.
static const size_t kPageReserveForPriority[] = {
	VM_PAGE_RESERVE_USER,		// user
	VM_PAGE_RESERVE_SYSTEM,		// system
	0							// VIP
};

// Minimum number of free pages the page daemon will try to achieve.
static uint32 sFreePagesTarget;
static uint32 sFreeOrCachedPagesTarget;
static uint32 sInactivePagesTarget;

// Wait interval between page daemon runs.
static const bigtime_t kIdleScanWaitInterval = 1000000LL;	// 1 sec

// While memory is short, the page daemon scans again at once as long as that
// gets it pages. Otherwise it waits: for pages being written, but not longer
// than the first interval (the page writer wakes it), or for the pages in use
// to be used, or not, before it looks at them again.
static const bigtime_t kBusyScanWriteWait = 100000LL;		// 0.1 sec
static const bigtime_t kBusyScanMinInterval = 10000LL;		// 10 ms
// What it backs off to when a scan finds nothing at all it can do.
static const bigtime_t kBusyScanMaxInterval = 250000LL;		// 0.25 sec

// Number of idle runs after which we want to have processed the full active
// queue, while memory is short (a fraction of free + cached pages below
// 1/16). With more free memory the idle scan slows down, up to 16 times
// (#100): the ageing information is only needed once memory gets short.
static const uint32 kIdleRunsForFullQueue = 20;
// Pages of one cache handled under one acquisition of its lock.
static const uint32 kIdleScanCacheRun = 32;

// Maximum limit for the vm_page::usage_count.
static const int32 kPageUsageMax = 64;
// vm_page::usage_count buff an accessed page receives in a scan.
static const int32 kPageUsageAdvance = 3;
// vm_page::usage_count debuff an unaccessed page receives in a scan.
static const int32 kPageUsageDecline = 1;

struct CACHE_LINE_ALIGN mapped_pages_counter {
	int32	count;
};
static mapped_pages_counter sMappedPagesCount[SMP_MAX_CPUS];



void
vm_page_add_mapped_pages(int32 count)
{
	// Atomic, as the thread may move to another CPU in between; the line
	// usually stays with this CPU.
	atomic_add(&sMappedPagesCount[smp_get_current_cpu()].count, count);
}


int32
vm_page_mapped_pages_count()
{
	int32 count = 0;
	for (int32 i = 0; i < smp_get_num_cpus(); i++)
		count += atomic_get(&sMappedPagesCount[i].count);
	return count;
}

static VMPageQueue sFreePageQueue;
static VMPageQueue sClearPageQueue;
static ModifiedPageQueue sDefaultModifiedPageQueue;
static VMPageQueue sCachedPageQueue;


/*!	The active and the inactive pages. Every page a program gets, unmaps or
	gives back goes into or out of one of these queues, so with one lock for
	each all processors would wait for each other. Therefore they are split into
	several queues with a lock each: which one a page belongs to depends on its
	number, pages next to each other mostly belong to the same one. (What a
	thread allocates in a row comes from a batch of pages, see page_stock.)
	Only the page daemon needs the pages in an order, and it goes through all
	queues at the same pace.
*/
struct SplitPageQueue {
	void Init()
	{
		for (uint32 i = 0; i < kMaxParts; i++)
			fParts[i].queue.Init();
		fScanStart = 0;
	}

	static void SetPartCount(uint32 count)
	{
		sPartCount = count;
	}

	static uint32 CountParts()
	{
		return sPartCount;
	}

	VMPageQueue& PartAt(uint32 index)
	{
		return fParts[index].queue;
	}

	inline VMPageQueue* QueueFor(const vm_page* page);

	// The part the next full scan begins with. Only for the page daemon.
	uint32 ScanStart() const
	{
		return fScanStart;
	}

	void SetScanStart(uint32 index)
	{
		fScanStart = index % sPartCount;
	}

	page_num_t Count() const
	{
		page_num_t count = 0;
		for (uint32 i = 0; i < sPartCount; i++)
			count += fParts[i].queue.Count();
		return count;
	}

public:
	static const uint32 kMaxParts = 32;

private:
	static const uint32 kPagesInARow = 32;

	struct CACHE_LINE_ALIGN Part {
		VMPageQueue	queue;
	};

	static	uint32	sPartCount;
						// a power of two
			Part	fParts[kMaxParts];
			uint32	fScanStart;
};

uint32 SplitPageQueue::sPartCount = 1;

static SplitPageQueue sInactivePageQueue;
static SplitPageQueue sActivePageQueue;

// cached pages freed, and the page daemon's verdict on the rate
static int32 sCachedPagesFreed;
static int32 sCachedPagesFreedChecked;
static bigtime_t sCacheChurnCheckTime;
static bool sCacheThrashing;


bool
vm_page_cache_thrashing()
{
	return sCacheThrashing;
}


static void
update_cache_churn()
{
	bigtime_t now = system_time();
	bigtime_t elapsed = now - sCacheChurnCheckTime;
	if (elapsed < 500000)
		return;

	int32 freed = atomic_get(&sCachedPagesFreed);
	int64 rate = (int64)(freed - sCachedPagesFreedChecked) * 1000000
		/ elapsed;
	sCachedPagesFreedChecked = freed;
	sCacheChurnCheckTime = now;

	// more than 1/16 of the cache (or 4 MiB) recycled per second
	int64 limit = std::max((int64)sCachedPageQueue.Count() / 16,
		(int64)(4 * 1024 * 1024 / B_PAGE_SIZE));
	sCacheThrashing = rate > limit;
}


static vm_page *sPages;

inline VMPageQueue*
SplitPageQueue::QueueFor(const vm_page* page)
{
	return &fParts[(page - sPages) / kPagesInARow & (sPartCount - 1)].queue;
}


static page_num_t sPhysicalPageOffset;
vm_page* gPageArrayOrigin;
vm_page* gPageLinkBase;
static page_num_t sNumPages;
static page_num_t sNonExistingPages;
	// pages in the sPages array that aren't backed by physical memory
static uint64 sIgnoredPages;
	// pages of physical memory ignored by the boot loader (and thus not
	// available here)
static int32 sUnreservedFreePages;
static int32 sUnsatisfiedPageReservations;
static int32 sModifiedTemporaryPages;
static bool sPageDaemonPaging = false;
	// the page daemon is in a run of full scans

// Queue markers are descriptors after the pages in the page array, so that
// the queues can link them (VMPageLink). The first ones are the page daemon's,
// for its full scans (one for each part of a queue); free_cached_pages(), which
// any thread reserving pages can call, takes one of the others.
static const uint32 kPageMarkerPoolSize = 32;
	// as many bits as sFreePageMarkers has
static const uint32 kPageDaemonMarkerCount = SplitPageQueue::kMaxParts;
static const uint32 kPageMarkerCount
	= kPageDaemonMarkerCount + kPageMarkerPoolSize;
static vm_page* sPageMarkers;
static int32 sFreePageMarkers = -1;
	// a bit for each marker of the pool that is free

// The page scrubber keeps a stock of clear pages: when fewer than half of it
// are left, it fills it up again and goes back to sleep. More would not help:
// a program that needs memory uses it far faster than it can be cleared ahead,
// and clearing all free memory kept the CPU from sleeping for hours after
// every start of the system.
static uint32 sClearPagesTarget;
static const uint32 kMaxClearPagesTarget = 64 * 1024 * 1024 / B_PAGE_SIZE;
static ConditionVariable sScrubberCondition;
static mutex sPageDeficitLock = MUTEX_INITIALIZER("page deficit");

// This lock must be used whenever the free or clear page queues are changed.
// If you need to work on both queues at the same time, you need to hold a write
// lock, otherwise, a read lock suffices (each queue still has a spinlock to
// guard against concurrent changes).
static rw_lock sFreePageQueuesLock
	= RW_LOCK_INITIALIZER("free/clear page queues");

// Per-CPU stocks of free and clear pages (#97): most allocations and frees
// take and put pages here, under the CPU's own spinlock, and move them to
// and from the global queues in batches. Pages in a stock keep their
// PAGE_STATE_FREE/CLEAR state, and are counted as free like the queued ones.
// Moving pages between a stock and the queues needs a read lock of
// sFreePageQueuesLock; whoever needs every free page in the queues (page
// runs) write-locks it, disables the stocks and drains them.
struct CACHE_LINE_ALIGN page_stock {
	spinlock				lock;
	VMPageQueue::PageList	freePages;
	VMPageQueue::PageList	clearPages;
	uint32					freeCount;
	uint32					clearCount;
};
static page_stock sPageStocks[SMP_MAX_CPUS];
static int32 sPageStocksDisabled = 1;
	// until the VM is up
static const uint32 kPageStockBatch = 32;
static const uint32 kPageStockMax = 64;

// A search for a page run looks at about this many pages of the page array
// with the free page queues write-locked, then lets the threads waiting for
// them go on before it looks further (#287): a search that fails walks the
// whole array, millions of pages, and the system's other page allocations
// wait for the queues meanwhile.
static const page_num_t kPageRunSearchStep = 8192;
// One search at a time: without the queues' lock held throughout, searches
// would otherwise take turns with it, and the stocks (which a search
// disables) would hardly ever work. A whole search held the lock before,
// so searches were one at a time anyway. Not held while a found run's
// cached pages are taken from their caches, which can wait.
static mutex sPageRunSearchLock = MUTEX_INITIALIZER("page run search");

#ifdef TRACK_PAGE_USAGE_STATS
static page_num_t sPageUsageArrays[512];
static page_num_t* sPageUsage = sPageUsageArrays;
static page_num_t sPageUsagePageCount;
static page_num_t* sNextPageUsage = sPageUsageArrays + 256;
static page_num_t sNextPageUsagePageCount;
#endif


#if VM_PAGE_ALLOCATION_TRACKING_AVAILABLE

struct caller_info {
	addr_t		caller;
	size_t		count;
};

static const int32 kCallerInfoTableSize = 1024;
static caller_info sCallerInfoTable[kCallerInfoTableSize];
static int32 sCallerInfoCount = 0;

static caller_info* get_caller_info(addr_t caller);


RANGE_MARKER_FUNCTION_PROTOTYPES(vm_page)

static const addr_t kVMPageCodeAddressRange[] = {
	RANGE_MARKER_FUNCTION_ADDRESS_RANGE(vm_page)
};

#endif


RANGE_MARKER_FUNCTION_BEGIN(vm_page)


struct page_stats {
	int32	totalFreePages;
	int32	unsatisfiedReservations;
	int32	cachedPages;
};


struct PageReservationWaiter
		: public DoublyLinkedListLinkImpl<PageReservationWaiter> {
	Thread*	thread;
	uint32	dontTouch;		// reserve not to touch
	uint32	requested;		// total pages requested
	uint32	reserved;		// pages reserved so far
	ConditionVariable condition;
		// Notified once the waiter has all its pages. Not thread_unblock():
		// the waiting thread may be in another wait when it is served (the
		// page daemon semaphore's mutex in WakeUp(), say), which a
		// thread_unblock() would end instead of ours.

	bool operator<(const PageReservationWaiter& other) const
	{
		// Implies an order by descending VM priority (ascending dontTouch)
		// and (secondarily) descending thread priority.
		if (dontTouch != other.dontTouch)
			return dontTouch < other.dontTouch;
		return thread->priority > other.thread->priority;
	}
};

typedef DoublyLinkedList<PageReservationWaiter> PageReservationWaiterList;
static PageReservationWaiterList sPageReservationWaiters;


static BinarySemaphore sPageDaemonCondition;


#if PAGE_ALLOCATION_TRACING

namespace PageAllocationTracing {

class ReservePages : public AbstractTraceEntry {
public:
	ReservePages(uint32 count)
		:
		fCount(count)
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("page reserve:   %" B_PRIu32, fCount);
	}

private:
	uint32		fCount;
};


class UnreservePages : public AbstractTraceEntry {
public:
	UnreservePages(uint32 count)
		:
		fCount(count)
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("page unreserve: %" B_PRId32, fCount);
	}

private:
	uint32		fCount;
};


class AllocatePage
	: public TRACE_ENTRY_SELECTOR(PAGE_ALLOCATION_TRACING_STACK_TRACE) {
public:
	AllocatePage(page_num_t pageNumber)
		:
		TraceEntryBase(PAGE_ALLOCATION_TRACING_STACK_TRACE, 0, true),
		fPageNumber(pageNumber)
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("page alloc: %#" B_PRIxPHYSADDR, fPageNumber);
	}

private:
	page_num_t	fPageNumber;
};


class AllocatePageRun
	: public TRACE_ENTRY_SELECTOR(PAGE_ALLOCATION_TRACING_STACK_TRACE) {
public:
	AllocatePageRun(page_num_t startPage, uint32 length)
		:
		TraceEntryBase(PAGE_ALLOCATION_TRACING_STACK_TRACE, 0, true),
		fStartPage(startPage),
		fLength(length)
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("page alloc run: start %#" B_PRIxPHYSADDR " length: %"
			B_PRIu32, fStartPage, fLength);
	}

private:
	page_num_t	fStartPage;
	uint32		fLength;
};


class FreePage
	: public TRACE_ENTRY_SELECTOR(PAGE_ALLOCATION_TRACING_STACK_TRACE) {
public:
	FreePage(page_num_t pageNumber)
		:
		TraceEntryBase(PAGE_ALLOCATION_TRACING_STACK_TRACE, 0, true),
		fPageNumber(pageNumber)
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("page free: %#" B_PRIxPHYSADDR, fPageNumber);
	}

private:
	page_num_t	fPageNumber;
};


class ScrubbingPages : public AbstractTraceEntry {
public:
	ScrubbingPages(uint32 count)
		:
		fCount(count)
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("page scrubbing: %" B_PRId32, fCount);
	}

private:
	uint32		fCount;
};


class ScrubbedPages : public AbstractTraceEntry {
public:
	ScrubbedPages(uint32 count)
		:
		fCount(count)
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("page scrubbed:  %" B_PRId32, fCount);
	}

private:
	uint32		fCount;
};


class StolenPage : public AbstractTraceEntry {
public:
	StolenPage()
	{
		Initialized();
	}

	virtual void AddDump(TraceOutput& out)
	{
		out.Print("page stolen");
	}
};

}	// namespace PageAllocationTracing

#	define TA(x)	new(std::nothrow) PageAllocationTracing::x

#else
#	define TA(x)
#endif	// PAGE_ALLOCATION_TRACING


#if PAGE_DAEMON_TRACING

namespace PageDaemonTracing {

class ActivatePage : public AbstractTraceEntry {
	public:
		ActivatePage(vm_page* page)
			:
			fCache(page->cache),
			fPage(page)
		{
			Initialized();
		}

		virtual void AddDump(TraceOutput& out)
		{
			out.Print("page activated:   %p, cache: %p", fPage, fCache);
		}

	private:
		VMCache*	fCache;
		vm_page*	fPage;
};


class DeactivatePage : public AbstractTraceEntry {
	public:
		DeactivatePage(vm_page* page)
			:
			fCache(page->cache),
			fPage(page)
		{
			Initialized();
		}

		virtual void AddDump(TraceOutput& out)
		{
			out.Print("page deactivated: %p, cache: %p", fPage, fCache);
		}

	private:
		VMCache*	fCache;
		vm_page*	fPage;
};


class FreedPageSwap : public AbstractTraceEntry {
	public:
		FreedPageSwap(vm_page* page)
			:
			fCache(page->cache),
			fPage(page)
		{
			Initialized();
		}

		virtual void AddDump(TraceOutput& out)
		{
			out.Print("page swap freed:  %p, cache: %p", fPage, fCache);
		}

	private:
		VMCache*	fCache;
		vm_page*	fPage;
};

}	// namespace PageDaemonTracing

#	define TD(x)	new(std::nothrow) PageDaemonTracing::x

#else
#	define TD(x)
#endif	// PAGE_DAEMON_TRACING


#if PAGE_STATE_TRACING

namespace PageStateTracing {

class SetPageState : public AbstractTraceEntry {
	public:
		SetPageState(vm_page* page, uint8 newState)
			:
			fPage(page),
			fOldState(page->State()),
			fNewState(newState),
			fBusy(page->busy),
			fWired(page->WiredCount() > 0),
			fMapped(!page->mappings.IsEmpty()),
			fAccessed(page->accessed),
			fModified(page->modified)
		{
#if PAGE_STATE_TRACING_STACK_TRACE
			fStackTrace = capture_tracing_stack_trace(
				PAGE_STATE_TRACING_STACK_TRACE, 0, true);
				// Don't capture userland stack trace to avoid potential
				// deadlocks.
#endif
			Initialized();
		}

#if PAGE_STATE_TRACING_STACK_TRACE
		virtual void DumpStackTrace(TraceOutput& out)
		{
			out.PrintStackTrace(fStackTrace);
		}
#endif

		virtual void AddDump(TraceOutput& out)
		{
			out.Print("page set state: %p (%c%c%c%c%c): %s -> %s", fPage,
				fBusy ? 'b' : '-',
				fWired ? 'w' : '-',
				fMapped ? 'm' : '-',
				fAccessed ? 'a' : '-',
				fModified ? 'm' : '-',
				page_state_to_string(fOldState),
				page_state_to_string(fNewState));
		}

	private:
		vm_page*	fPage;
#if PAGE_STATE_TRACING_STACK_TRACE
		tracing_stack_trace* fStackTrace;
#endif
		uint8		fOldState;
		uint8		fNewState;
		bool		fBusy : 1;
		bool		fWired : 1;
		bool		fMapped : 1;
		bool		fAccessed : 1;
		bool		fModified : 1;
};

}	// namespace PageStateTracing

#	define TPS(x)	new(std::nothrow) PageStateTracing::x

#else
#	define TPS(x)
#endif	// PAGE_STATE_TRACING


#if VM_PAGE_ALLOCATION_TRACKING_AVAILABLE

// These classes are local to this file: slab/Slab.cpp has classes of the same
// names for the slab's allocation tracking, with other member functions. With
// both kinds of tracking on, shared names would merge the two sets of vtables
// at link time, and with only page tracking on, the base class destructor
// (defined in Slab.cpp) was missing.
namespace {

class AllocationTrackingCallback {
public:
	virtual						~AllocationTrackingCallback()
								{
								}

	virtual	bool				ProcessTrackingInfo(
									AllocationTrackingInfo* info,
									page_num_t pageNumber) = 0;
};


class AllocationCollectorCallback : public AllocationTrackingCallback {
public:
	AllocationCollectorCallback(bool resetInfos)
		:
		fResetInfos(resetInfos)
	{
	}

	virtual bool ProcessTrackingInfo(AllocationTrackingInfo* info,
		page_num_t pageNumber)
	{
		if (!info->IsInitialized())
			return true;

		addr_t caller = 0;
		AbstractTraceEntryWithStackTrace* traceEntry = info->TraceEntry();

		if (traceEntry != NULL && info->IsTraceEntryValid()) {
			caller = tracing_find_caller_in_stack_trace(
				traceEntry->StackTrace(), kVMPageCodeAddressRange, 1);
		}

		caller_info* callerInfo = get_caller_info(caller);
		if (callerInfo == NULL) {
			kprintf("out of space for caller infos\n");
			return false;
		}

		callerInfo->count++;

		if (fResetInfos)
			info->Clear();

		return true;
	}

private:
	bool	fResetInfos;
};


class AllocationInfoPrinterCallback : public AllocationTrackingCallback {
public:
	AllocationInfoPrinterCallback(bool printStackTrace, page_num_t pageFilter,
		team_id teamFilter, thread_id threadFilter)
		:
		fPrintStackTrace(printStackTrace),
		fPageFilter(pageFilter),
		fTeamFilter(teamFilter),
		fThreadFilter(threadFilter)
	{
	}

	virtual bool ProcessTrackingInfo(AllocationTrackingInfo* info,
		page_num_t pageNumber)
	{
		if (!info->IsInitialized())
			return true;

		if (fPageFilter != 0 && pageNumber != fPageFilter)
			return true;

		AbstractTraceEntryWithStackTrace* traceEntry = info->TraceEntry();
		if (traceEntry != NULL && !info->IsTraceEntryValid())
			traceEntry = NULL;

		if (traceEntry != NULL) {
			if (fTeamFilter != -1 && traceEntry->TeamID() != fTeamFilter)
				return true;
			if (fThreadFilter != -1 && traceEntry->ThreadID() != fThreadFilter)
				return true;
		} else {
			// we need the info if we have filters set
			if (fTeamFilter != -1 || fThreadFilter != -1)
				return true;
		}

		kprintf("page number %#" B_PRIxPHYSADDR, pageNumber);

		if (traceEntry != NULL) {
			kprintf(", team: %" B_PRId32 ", thread %" B_PRId32
				", time %" B_PRId64 "\n", traceEntry->TeamID(),
				traceEntry->ThreadID(), traceEntry->Time());

			if (fPrintStackTrace)
				tracing_print_stack_trace(traceEntry->StackTrace());
		} else
			kprintf("\n");

		return true;
	}

private:
	bool		fPrintStackTrace;
	page_num_t	fPageFilter;
	team_id		fTeamFilter;
	thread_id	fThreadFilter;
};


class AllocationDetailPrinterCallback : public AllocationTrackingCallback {
public:
	AllocationDetailPrinterCallback(addr_t caller)
		:
		fCaller(caller)
	{
	}

	virtual bool ProcessTrackingInfo(AllocationTrackingInfo* info,
		page_num_t pageNumber)
	{
		if (!info->IsInitialized())
			return true;

		addr_t caller = 0;
		AbstractTraceEntryWithStackTrace* traceEntry = info->TraceEntry();
		if (traceEntry != NULL && !info->IsTraceEntryValid())
			traceEntry = NULL;

		if (traceEntry != NULL) {
			caller = tracing_find_caller_in_stack_trace(
				traceEntry->StackTrace(), kVMPageCodeAddressRange, 1);
		}

		if (caller != fCaller)
			return true;

		kprintf("page %#" B_PRIxPHYSADDR "\n", pageNumber);
		if (traceEntry != NULL)
			tracing_print_stack_trace(traceEntry->StackTrace());

		return true;
	}

private:
	addr_t	fCaller;
};

}	// namespace

#endif	// VM_PAGE_ALLOCATION_TRACKING_AVAILABLE


static void
list_page(vm_page* page)
{
	kprintf("0x%08" B_PRIxADDR " ",
		(addr_t)(page->PhysicalPageNumber() * B_PAGE_SIZE));
	switch (page->State()) {
		case PAGE_STATE_ACTIVE:   kprintf("A"); break;
		case PAGE_STATE_INACTIVE: kprintf("I"); break;
		case PAGE_STATE_MODIFIED: kprintf("M"); break;
		case PAGE_STATE_CACHED:   kprintf("C"); break;
		case PAGE_STATE_FREE:     kprintf("F"); break;
		case PAGE_STATE_CLEAR:    kprintf("L"); break;
		case PAGE_STATE_WIRED:    kprintf("W"); break;
		case PAGE_STATE_UNUSED:   kprintf("-"); break;
	}
	kprintf(" ");
	if (page->busy)         kprintf("B"); else kprintf("-");
	if (page->busy_io)      kprintf("I"); else kprintf("-");
	if (page->accessed)     kprintf("A"); else kprintf("-");
	if (page->modified)     kprintf("M"); else kprintf("-");
	kprintf("-");

	kprintf(" usage:%3u", page->usage_count);
	kprintf(" wired:%5u", page->WiredCount());

	bool first = true;
	vm_page_mappings::Iterator iterator = page->mappings.GetIterator();
	vm_page_mapping* mapping;
	while ((mapping = iterator.Next()) != NULL) {
		if (first) {
			kprintf(": ");
			first = false;
		} else
			kprintf(", ");

		kprintf("%" B_PRId32 " (%s)", mapping->area->id, mapping->area->name);
		mapping = mapping->page_link.next;
	}
}


static int
dump_page_list(int argc, char **argv)
{
	kprintf("page table:\n");
	for (page_num_t i = 0; i < sNumPages; i++) {
		if (sPages[i].State() != PAGE_STATE_UNUSED) {
			list_page(&sPages[i]);
			kprintf("\n");
		}
	}
	kprintf("end of page table\n");

	return 0;
}


static int
find_page(int argc, char **argv)
{
	addr_t address;
	int32 index = 1;

	if (argc < 2
		|| strlen(argv[index]) <= 2
		|| argv[index][0] != '0'
		|| argv[index][1] != 'x') {
		kprintf("usage: find_page <address>\n");
		return 0;
	}

	address = strtoul(argv[index], NULL, 0);
	struct vm_page *page = (vm_page*)address;

	struct {
		const char*	name;
		VMPageQueue*	queue;
	} pageQueueInfos[] = {
		{ "free",		&sFreePageQueue },
		{ "clear",		&sClearPageQueue },
		{ "modified-default", &sDefaultModifiedPageQueue },
		{ "modified-cache", page->Cache() != NULL ? page->Cache()->ModifiedQueue() : NULL },
		{ "active",		sActivePageQueue.QueueFor(page) },
		{ "inactive",	sInactivePageQueue.QueueFor(page) },
		{ "cached",		&sCachedPageQueue },
		{ NULL, NULL }
	};

	for (int i = 0; pageQueueInfos[i].name; i++) {
		if (pageQueueInfos[i].queue == NULL)
			continue;

		VMPageQueue::Iterator it = pageQueueInfos[i].queue->GetIterator();
		while (vm_page* p = it.Next()) {
			if (p == page) {
				kprintf("found page %p in queue %p (%s)\n", page,
					pageQueueInfos[i].queue, pageQueueInfos[i].name);
				return 0;
			}
		}
	}

	kprintf("page %p isn't in any queue\n", page);

	return 0;
}


const char *
page_state_to_string(int state)
{
	switch(state) {
		case PAGE_STATE_ACTIVE:
			return "active";
		case PAGE_STATE_INACTIVE:
			return "inactive";
		case PAGE_STATE_MODIFIED:
			return "modified";
		case PAGE_STATE_CACHED:
			return "cached";
		case PAGE_STATE_FREE:
			return "free";
		case PAGE_STATE_CLEAR:
			return "clear";
		case PAGE_STATE_WIRED:
			return "wired";
		case PAGE_STATE_UNUSED:
			return "unused";
		default:
			return "unknown";
	}
}


static int
dump_page_long(int argc, char **argv)
{
	bool addressIsPointer = true;
	bool physical = false;
	bool searchMappings = false;
	int32 index = 1;

	while (index < argc) {
		if (argv[index][0] != '-')
			break;

		if (!strcmp(argv[index], "-p")) {
			addressIsPointer = false;
			physical = true;
		} else if (!strcmp(argv[index], "-v")) {
			addressIsPointer = false;
		} else if (!strcmp(argv[index], "-m")) {
			searchMappings = true;
		} else {
			print_debugger_command_usage(argv[0]);
			return 0;
		}

		index++;
	}

	if (index + 1 != argc) {
		print_debugger_command_usage(argv[0]);
		return 0;
	}

	uint64 value;
	if (!evaluate_debug_expression(argv[index], &value, false))
		return 0;

	uint64 pageAddress = value;
	struct vm_page* page;

	if (addressIsPointer) {
		page = (struct vm_page *)(addr_t)pageAddress;
	} else {
		if (!physical) {
			VMAddressSpace *addressSpace = VMAddressSpace::Kernel();

			if (debug_get_debugged_thread()->team->address_space != NULL)
				addressSpace = debug_get_debugged_thread()->team->address_space;

			uint32 flags = 0;
			phys_addr_t physicalAddress;
			if (addressSpace->TranslationMap()->QueryInterrupt(pageAddress,
					&physicalAddress, &flags) != B_OK
				|| (flags & PAGE_PRESENT) == 0) {
				kprintf("Virtual address not mapped to a physical page in this "
					"address space.\n");
				return 0;
			}
			pageAddress = physicalAddress;
		}

		page = vm_lookup_page(pageAddress / B_PAGE_SIZE);
	}

	if (page == NULL) {
		kprintf("Page not found.\n");
		return 0;
	}

	kprintf("PAGE: %p\n", page);

	const off_t pageOffset = (addr_t)page - (addr_t)sPages;
	const off_t pageIndex = pageOffset / (off_t)sizeof(vm_page);
	if (pageIndex < 0) {
		kprintf("\taddress is before start of page array!"
			" (offset %" B_PRIdOFF ")\n", pageOffset);
	} else if ((page_num_t)pageIndex >= sNumPages + kPageMarkerCount) {
		kprintf("\taddress is after end of page array!"
			" (offset %" B_PRIdOFF ")\n", pageOffset);
	} else if ((page_num_t)pageIndex >= sNumPages) {
		kprintf("\ta queue marker (after the pages of the page array)\n");
	} else if ((pageIndex * (off_t)sizeof(vm_page)) != pageOffset) {
		kprintf("\taddress isn't a multiple of page structure size!"
			" (offset %" B_PRIdOFF ", expected align %" B_PRIuSIZE ")\n",
			pageOffset, sizeof(vm_page));
	}

	kprintf("queue_next,prev: %p, %p\n", (vm_page*)page->queue_link.next,
		(vm_page*)page->queue_link.previous);
	if (!vm_page_is_dummy(page)) {
		kprintf("physical_number: %#" B_PRIxPHYSADDR "\n",
			page->PhysicalPageNumber());
	} else
		kprintf("physical_number: - (not in the page array)\n");
	kprintf("cache:           %p\n", page->Cache());
	kprintf("cache_offset:    %" B_PRIuPHYSADDR "\n", page->cache_offset);
	kprintf("cache_next:      %p\n", (vm_page*)page->cache_next);
	kprintf("state:           %s\n", page_state_to_string(page->State()));
	kprintf("wired_count:     %d\n", page->WiredCount());
	kprintf("usage_count:     %d\n", page->usage_count);
	kprintf("busy:            %d\n", page->busy);
	kprintf("busy_io:         %d\n", page->busy_io);
	kprintf("accessed:        %d\n", page->accessed);
	kprintf("modified:        %d\n", page->modified);
#if DEBUG_PAGE_QUEUE
	kprintf("queue:           %p\n", page->queue);
#endif
#if DEBUG_PAGE_ACCESS
	kprintf("accessor:        %" B_PRId32 "\n", page->accessing_thread);
#endif

	if (pageIndex < 0 || (page_num_t)pageIndex >= sNumPages) {
		// Don't try to read the mappings.
		return 0;
	}

	kprintf("area mappings:\n");
	vm_page_mappings::Iterator iterator = page->mappings.GetIterator();
	vm_page_mapping *mapping;
	while ((mapping = iterator.Next()) != NULL) {
		kprintf("  %p (%" B_PRId32 ")\n", mapping->area, mapping->area->id);
		mapping = mapping->page_link.next;
	}

	if (searchMappings && !vm_page_is_dummy(page)) {
		struct Callback : VMTranslationMap::ReverseMappingInfoCallback {
			VMAddressSpace*	fAddressSpace;

			virtual bool HandleVirtualAddress(addr_t virtualAddress)
			{
				phys_addr_t physicalAddress;
				uint32 flags = 0;
				if (fAddressSpace->TranslationMap()->QueryInterrupt(virtualAddress,
						&physicalAddress, &flags) != B_OK) {
					kprintf(" aspace %" B_PRId32 ": %#"	B_PRIxADDR " (querying failed)\n",
						fAddressSpace->ID(), virtualAddress);
					return false;
				}
				VMArea* area = fAddressSpace->LookupArea(virtualAddress);
				kprintf("  aspace %" B_PRId32 ", area %" B_PRId32 ": %#"
					B_PRIxADDR " (%c%c%s%s)\n", fAddressSpace->ID(),
					area != NULL ? area->id : -1, virtualAddress,
					(flags & B_KERNEL_READ_AREA) != 0 ? 'r' : '-',
					(flags & B_KERNEL_WRITE_AREA) != 0 ? 'w' : '-',
					(flags & PAGE_MODIFIED) != 0 ? " modified" : "",
					(flags & PAGE_ACCESSED) != 0 ? " accessed" : "");
				return false;
			}
		} callback;

		kprintf("all mappings:\n");
		VMAddressSpace* addressSpace = VMAddressSpace::DebugFirst();
		while (addressSpace != NULL) {
			callback.fAddressSpace = addressSpace;
			addressSpace->TranslationMap()->DebugGetReverseMappingInfo(
				page->PhysicalPageNumber() * B_PAGE_SIZE, callback);
			addressSpace = VMAddressSpace::DebugNext(addressSpace);
		}
	}

	set_debug_variable("_cache", (addr_t)page->Cache());
#if DEBUG_PAGE_ACCESS
	set_debug_variable("_accessor", page->accessing_thread);
#endif

	return 0;
}


static void
dump_page_queue(struct VMPageQueue* queue, bool list)
{
	kprintf("queue = %p, queue->head = %p, queue->tail = %p, queue->count = %"
		B_PRIuPHYSADDR "\n", queue, queue->Head(), queue->Tail(),
		queue->Count());

	if (list) {
		struct vm_page *page = queue->Head();

		kprintf("page        cache       type       state  wired  usage\n");
		for (page_num_t i = 0; page; i++, page = queue->Next(page)) {
			if (page->Cache() == NULL) {
				kprintf("%p  (marker)\n", page);
				continue;
			}
			kprintf("%p  %p  %-7s %8s  %5d  %5d\n", page, page->Cache(),
				vm_cache_type_to_string(page->Cache()->type),
				page_state_to_string(page->State()),
				page->WiredCount(), page->usage_count);
		}
	}
}


static int
dump_page_queue(int argc, char **argv)
{
	struct VMPageQueue *queue = NULL;
	SplitPageQueue *splitQueue = NULL;

	if (argc < 2) {
		kprintf("usage: page_queue <address/name> [list]\n");
		return 0;
	}

	if (strlen(argv[1]) >= 2 && argv[1][0] == '0' && argv[1][1] == 'x')
		queue = (VMPageQueue*)strtoul(argv[1], NULL, 16);
	else if (!strcmp(argv[1], "free"))
		queue = &sFreePageQueue;
	else if (!strcmp(argv[1], "clear"))
		queue = &sClearPageQueue;
	else if (!strcmp(argv[1], "modified-default"))
		queue = &sDefaultModifiedPageQueue;
	else if (!strcmp(argv[1], "active"))
		splitQueue = &sActivePageQueue;
	else if (!strcmp(argv[1], "inactive"))
		splitQueue = &sInactivePageQueue;
	else if (!strcmp(argv[1], "cached"))
		queue = &sCachedPageQueue;
	else {
		kprintf("page_queue: unknown queue \"%s\".\n", argv[1]);
		return 0;
	}

	if (splitQueue != NULL) {
		for (uint32 i = 0; i < SplitPageQueue::CountParts(); i++)
			dump_page_queue(&splitQueue->PartAt(i), argc == 3);
	} else
		dump_page_queue(queue, argc == 3);
	return 0;
}


static int
dump_page_stats(int argc, char **argv)
{
	page_num_t swappableModified = 0;
	page_num_t swappableModifiedInactive = 0;

	size_t counter[8];
	size_t busyCounter[8];
	memset(counter, 0, sizeof(counter));
	memset(busyCounter, 0, sizeof(busyCounter));

	struct page_run {
		page_num_t	start;
		page_num_t	end;

		page_num_t Length() const	{ return end - start; }
	};

	page_run currentFreeRun = { 0, 0 };
	page_run currentCachedRun = { 0, 0 };
	page_run longestFreeRun = { 0, 0 };
	page_run longestCachedRun = { 0, 0 };

	for (page_num_t i = 0; i < sNumPages; i++) {
		if (sPages[i].State() > 7) {
			panic("page %" B_PRIuPHYSADDR " at %p has invalid state!\n", i,
				&sPages[i]);
		}

		uint32 pageState = sPages[i].State();

		counter[pageState]++;
		if (sPages[i].busy)
			busyCounter[pageState]++;

		if (pageState == PAGE_STATE_MODIFIED
			&& sPages[i].Cache() != NULL
			&& sPages[i].Cache()->temporary && sPages[i].WiredCount() == 0) {
			swappableModified++;
			if (sPages[i].usage_count == 0)
				swappableModifiedInactive++;
		}

		// track free and cached pages runs
		if (pageState == PAGE_STATE_FREE || pageState == PAGE_STATE_CLEAR) {
			currentFreeRun.end = i + 1;
			currentCachedRun.end = i + 1;
		} else {
			if (currentFreeRun.Length() > longestFreeRun.Length())
				longestFreeRun = currentFreeRun;
			currentFreeRun.start = currentFreeRun.end = i + 1;

			if (pageState == PAGE_STATE_CACHED) {
				currentCachedRun.end = i + 1;
			} else {
				if (currentCachedRun.Length() > longestCachedRun.Length())
					longestCachedRun = currentCachedRun;
				currentCachedRun.start = currentCachedRun.end = i + 1;
			}
		}
	}

	kprintf("page stats:\n");
	kprintf("total: %" B_PRIuPHYSADDR "\n", sNumPages);

	kprintf("active: %" B_PRIuSIZE " (busy: %" B_PRIuSIZE ")\n",
		counter[PAGE_STATE_ACTIVE], busyCounter[PAGE_STATE_ACTIVE]);
	kprintf("inactive: %" B_PRIuSIZE " (busy: %" B_PRIuSIZE ")\n",
		counter[PAGE_STATE_INACTIVE], busyCounter[PAGE_STATE_INACTIVE]);
	kprintf("cached: %" B_PRIuSIZE " (busy: %" B_PRIuSIZE ")\n",
		counter[PAGE_STATE_CACHED], busyCounter[PAGE_STATE_CACHED]);
	kprintf("unused: %" B_PRIuSIZE " (busy: %" B_PRIuSIZE ")\n",
		counter[PAGE_STATE_UNUSED], busyCounter[PAGE_STATE_UNUSED]);
	kprintf("wired: %" B_PRIuSIZE " (busy: %" B_PRIuSIZE ")\n",
		counter[PAGE_STATE_WIRED], busyCounter[PAGE_STATE_WIRED]);
	kprintf("modified: %" B_PRIuSIZE " (busy: %" B_PRIuSIZE ")\n",
		counter[PAGE_STATE_MODIFIED], busyCounter[PAGE_STATE_MODIFIED]);
	kprintf("free: %" B_PRIuSIZE "\n", counter[PAGE_STATE_FREE]);
	kprintf("clear: %" B_PRIuSIZE "\n", counter[PAGE_STATE_CLEAR]);

	kprintf("unreserved free pages: %" B_PRId32 "\n", sUnreservedFreePages);
	kprintf("unsatisfied page reservations: %" B_PRId32 "\n",
		sUnsatisfiedPageReservations);
	kprintf("mapped pages: %" B_PRId32 "\n", vm_page_mapped_pages_count());
	kprintf("longest free pages run: %" B_PRIuPHYSADDR " pages (at %"
		B_PRIuPHYSADDR ")\n", longestFreeRun.Length(),
		sPages[longestFreeRun.start].PhysicalPageNumber());
	kprintf("longest free/cached pages run: %" B_PRIuPHYSADDR " pages (at %"
		B_PRIuPHYSADDR ")\n", longestCachedRun.Length(),
		sPages[longestCachedRun.start].PhysicalPageNumber());

	kprintf("waiting threads:\n");
	for (PageReservationWaiterList::Iterator it
			= sPageReservationWaiters.GetIterator();
		PageReservationWaiter* waiter = it.Next();) {
		kprintf("  %6" B_PRId32 ": requested: %6" B_PRIu32 ", reserved: %6" B_PRIu32
			", don't touch: %6" B_PRIu32 "\n", waiter->thread->id,
			waiter->requested, waiter->reserved, waiter->dontTouch);
	}

	kprintf("\nfree queue: %p, count = %" B_PRIuPHYSADDR "\n", &sFreePageQueue,
		sFreePageQueue.Count());
	kprintf("clear queue: %p, count = %" B_PRIuPHYSADDR "\n", &sClearPageQueue,
		sClearPageQueue.Count());
	kprintf("modified-default queue: %p, count = %" B_PRIuPHYSADDR " (%" B_PRId32
		" temporary, %" B_PRIuPHYSADDR " swappable, " "inactive: %"
		B_PRIuPHYSADDR ")\n", &sDefaultModifiedPageQueue, sDefaultModifiedPageQueue.Count(),
		sModifiedTemporaryPages, swappableModified, swappableModifiedInactive);
	kprintf("active queue: %p, count = %" B_PRIuPHYSADDR "\n",
		&sActivePageQueue, sActivePageQueue.Count());
	kprintf("inactive queue: %p, count = %" B_PRIuPHYSADDR "\n",
		&sInactivePageQueue, sInactivePageQueue.Count());
	kprintf("cached queue: %p, count = %" B_PRIuPHYSADDR "\n",
		&sCachedPageQueue, sCachedPageQueue.Count());
	return 0;
}


#if VM_PAGE_ALLOCATION_TRACKING_AVAILABLE

static caller_info*
get_caller_info(addr_t caller)
{
	// find the caller info
	for (int32 i = 0; i < sCallerInfoCount; i++) {
		if (caller == sCallerInfoTable[i].caller)
			return &sCallerInfoTable[i];
	}

	// not found, add a new entry, if there are free slots
	if (sCallerInfoCount >= kCallerInfoTableSize)
		return NULL;

	caller_info* info = &sCallerInfoTable[sCallerInfoCount++];
	info->caller = caller;
	info->count = 0;

	return info;
}


static int
caller_info_compare_count(const void* _a, const void* _b)
{
	const caller_info* a = (const caller_info*)_a;
	const caller_info* b = (const caller_info*)_b;
	return (int)(b->count - a->count);
}


static int
dump_page_allocations_per_caller(int argc, char** argv)
{
	bool resetAllocationInfos = false;
	bool printDetails = false;
	addr_t caller = 0;

	for (int32 i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-d") == 0) {
			uint64 callerAddress;
			if (++i >= argc
				|| !evaluate_debug_expression(argv[i], &callerAddress, true)) {
				print_debugger_command_usage(argv[0]);
				return 0;
			}

			caller = callerAddress;
			printDetails = true;
		} else if (strcmp(argv[i], "-r") == 0) {
			resetAllocationInfos = true;
		} else {
			print_debugger_command_usage(argv[0]);
			return 0;
		}
	}

	sCallerInfoCount = 0;

	AllocationCollectorCallback collectorCallback(resetAllocationInfos);
	AllocationDetailPrinterCallback detailsCallback(caller);
	AllocationTrackingCallback& callback = printDetails
		? (AllocationTrackingCallback&)detailsCallback
		: (AllocationTrackingCallback&)collectorCallback;

	for (page_num_t i = 0; i < sNumPages; i++)
		callback.ProcessTrackingInfo(&sPages[i].allocation_tracking_info, i);

	if (printDetails)
		return 0;

	// sort the array
	qsort(sCallerInfoTable, sCallerInfoCount, sizeof(caller_info),
		&caller_info_compare_count);

	kprintf("%" B_PRId32 " different callers\n\n", sCallerInfoCount);

	size_t totalAllocationCount = 0;

	kprintf("     count      caller\n");
	kprintf("----------------------------------\n");
	for (int32 i = 0; i < sCallerInfoCount; i++) {
		caller_info& info = sCallerInfoTable[i];
		kprintf("%10" B_PRIuSIZE "  %p", info.count, (void*)info.caller);

		const char* symbol;
		const char* imageName;
		bool exactMatch;
		addr_t baseAddress;

		if (elf_debug_lookup_symbol_address(info.caller, &baseAddress, &symbol,
				&imageName, &exactMatch) == B_OK) {
			kprintf("  %s + %#" B_PRIxADDR " (%s)%s\n", symbol,
				info.caller - baseAddress, imageName,
				exactMatch ? "" : " (nearest)");
		} else
			kprintf("\n");

		totalAllocationCount += info.count;
	}

	kprintf("\ntotal page allocations: %" B_PRIuSIZE "\n",
		totalAllocationCount);

	return 0;
}


static int
dump_page_allocation_infos(int argc, char** argv)
{
	page_num_t pageFilter = 0;
	team_id teamFilter = -1;
	thread_id threadFilter = -1;
	bool printStackTraces = false;

	for (int32 i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--stacktrace") == 0)
			printStackTraces = true;
		else if (strcmp(argv[i], "-p") == 0) {
			uint64 pageNumber;
			if (++i >= argc
				|| !evaluate_debug_expression(argv[i], &pageNumber, true)) {
				print_debugger_command_usage(argv[0]);
				return 0;
			}

			pageFilter = pageNumber;
		} else if (strcmp(argv[i], "--team") == 0) {
			uint64 team;
			if (++i >= argc
				|| !evaluate_debug_expression(argv[i], &team, true)) {
				print_debugger_command_usage(argv[0]);
				return 0;
			}

			teamFilter = team;
		} else if (strcmp(argv[i], "--thread") == 0) {
			uint64 thread;
			if (++i >= argc
				|| !evaluate_debug_expression(argv[i], &thread, true)) {
				print_debugger_command_usage(argv[0]);
				return 0;
			}

			threadFilter = thread;
		} else {
			print_debugger_command_usage(argv[0]);
			return 0;
		}
	}

	AllocationInfoPrinterCallback callback(printStackTraces, pageFilter,
		teamFilter, threadFilter);

	for (page_num_t i = 0; i < sNumPages; i++)
		callback.ProcessTrackingInfo(&sPages[i].allocation_tracking_info, i);

	return 0;
}

#endif	// VM_PAGE_ALLOCATION_TRACKING_AVAILABLE


#ifdef TRACK_PAGE_USAGE_STATS

static void
track_page_usage(vm_page* page)
{
	if (page->WiredCount() == 0) {
		sNextPageUsage[(int32)page->usage_count + 128]++;
		sNextPageUsagePageCount++;
	}
}


static void
update_page_usage_stats()
{
	std::swap(sPageUsage, sNextPageUsage);
	sPageUsagePageCount = sNextPageUsagePageCount;

	memset(sNextPageUsage, 0, sizeof(page_num_t) * 256);
	sNextPageUsagePageCount = 0;

	// compute average
	if (sPageUsagePageCount > 0) {
		int64 sum = 0;
		for (int32 i = 0; i < 256; i++)
			sum += (int64)sPageUsage[i] * (i - 128);

		TRACE_DAEMON("average page usage: %f (%lu pages)\n",
			(float)sum / sPageUsagePageCount, sPageUsagePageCount);
	}
}


static int
dump_page_usage_stats(int argc, char** argv)
{
	kprintf("distribution of page usage counts (%lu pages):",
		sPageUsagePageCount);

	int64 sum = 0;
	for (int32 i = 0; i < 256; i++) {
		if (i % 8 == 0)
			kprintf("\n%4ld:", i - 128);

		int64 count = sPageUsage[i];
		sum += count * (i - 128);

		kprintf("  %9llu", count);
	}

	kprintf("\n\n");

	kprintf("average usage count: %f\n",
		sPageUsagePageCount > 0 ? (float)sum / sPageUsagePageCount : 0);

	return 0;
}

#endif	// TRACK_PAGE_USAGE_STATS


// #pragma mark - vm_page


inline void
vm_page::InitState(uint8 newState)
{
	state = newState;
}


inline void
vm_page::SetState(uint8 newState)
{
	TPS(SetPageState(this, newState));

	state = newState;
}


// #pragma mark -


static void
get_page_stats(page_stats& _pageStats)
{
	_pageStats.totalFreePages = sUnreservedFreePages;
	_pageStats.cachedPages = sCachedPageQueue.Count();
	_pageStats.unsatisfiedReservations = sUnsatisfiedPageReservations;
	// TODO: We don't get an actual snapshot here!
}


static bool
do_active_paging(const page_stats& pageStats)
{
	return pageStats.totalFreePages + pageStats.cachedPages
		< pageStats.unsatisfiedReservations
			+ (int32)sFreeOrCachedPagesTarget;
}


/*!	Once it is paging, the page daemon goes on until there is half as much
	again as what makes it start: a batch of pages, instead of a few each
	time the threads allocating memory have used those up.
*/
static int32
active_paging_deficit(const page_stats& pageStats)
{
	return pageStats.unsatisfiedReservations
		+ (int32)(sFreeOrCachedPagesTarget + sFreeOrCachedPagesTarget / 2)
		- (pageStats.totalFreePages + pageStats.cachedPages);
}


bool
vm_page_should_do_active_paging()
{
	if (sPageDaemonPaging)
		return true;

	page_stats pageStats;
	get_page_stats(pageStats);
	return do_active_paging(pageStats);
}


/*!	Called by the page writers after they have written pages, which are
	cached ones now: only the page daemon hands them on to the threads
	waiting for memory.
*/
void
vm_page_notify_pages_written()
{
	if (sPageDaemonPaging)
		sPageDaemonCondition.WakeUp();
}


/*!	Called after pages have been reserved: starts the page daemon when free
	and cached pages get few, before the threads that need memory have to
	wait for it.
*/
static inline void
wake_page_daemon_if_low()
{
	if (atomic_get(&sUnreservedFreePages) >= (int32)sFreePagesTarget
		|| sPageDaemonPaging) {
		return;
	}

	page_stats pageStats;
	get_page_stats(pageStats);
	if (do_active_paging(pageStats))
		sPageDaemonCondition.WakeUp();
}


/*!	Reserves as many pages as possible from \c sUnreservedFreePages up to
	\a count. Doesn't touch the last \a dontTouch pages of
	\c sUnreservedFreePages, though.
	\return The number of actually reserved pages.
*/
static uint32
reserve_some_pages(uint32 count, uint32 dontTouch)
{
	while (true) {
		int32 freePages = atomic_get(&sUnreservedFreePages);
		if (freePages <= (int32)dontTouch)
			return 0;

		int32 toReserve = std::min(count, freePages - dontTouch);
		if (atomic_test_and_set(&sUnreservedFreePages,
					freePages - toReserve, freePages)
				== freePages) {
			return toReserve;
		}

		// the count changed in the meantime -- retry
	}
}


static void
wake_up_page_reservation_waiters()
{
	ASSERT_LOCKED_MUTEX(&sPageDeficitLock);

	// TODO: If this is a low priority thread, we might want to disable
	// interrupts or otherwise ensure that we aren't unscheduled. Otherwise
	// high priority threads wait be kept waiting while a medium priority thread
	// prevents us from running.

	while (PageReservationWaiter* waiter = sPageReservationWaiters.Head()) {
		int32 reserved = reserve_some_pages(waiter->requested - waiter->reserved,
			waiter->dontTouch);
		if (reserved == 0)
			return;

		sUnsatisfiedPageReservations -= reserved;
		waiter->reserved += reserved;

		if (waiter->reserved != waiter->requested)
			return;

		sPageReservationWaiters.Remove(waiter);
		waiter->condition.NotifyAll(B_OK);
	}
}


static inline void
unreserve_pages(uint32 count)
{
	atomic_add(&sUnreservedFreePages, count);
	if (atomic_get(&sUnsatisfiedPageReservations) != 0) {
		MutexLocker pageDeficitLocker(sPageDeficitLock);
		wake_up_page_reservation_waiters();
	}
}


ModifiedPageQueue*
vm_page_default_modified_queue()
{
	return &sDefaultModifiedPageQueue;
}


static VMPageQueue*
page_queue_for(vm_page* page, uint8 state)
{
	switch (state) {
		case PAGE_STATE_ACTIVE:
			return sActivePageQueue.QueueFor(page);
		case PAGE_STATE_INACTIVE:
			return sInactivePageQueue.QueueFor(page);
		case PAGE_STATE_MODIFIED:
		{
			VMPageQueue* queue = page->Cache()->ModifiedQueue();
			if (queue != NULL)
				return queue;
			return &sDefaultModifiedPageQueue;
		}
		case PAGE_STATE_CACHED:
			return &sCachedPageQueue;
		case PAGE_STATE_FREE:
			return &sFreePageQueue;
		case PAGE_STATE_CLEAR:
			return &sClearPageQueue;
		case PAGE_STATE_WIRED:
		case PAGE_STATE_UNUSED:
			return NULL;
		default:
			panic("page %p in invalid state %d", page, page->State());
			return NULL;
	}
}


/*!	Whether there are enough free pages that aren't clear yet for a run of the
	page scrubber.
*/
static inline bool
can_scrub_pages()
{
	return sFreePageQueue.Count() >= SCRUB_SIZE
		&& atomic_get(&sUnreservedFreePages)
			>= (int32)(sFreePagesTarget + SCRUB_SIZE);
}


/*!	Called after clear pages have been taken from their queue, with interrupts
	enabled.
*/
static inline void
wake_page_scrubber_if_needed()
{
	if (sClearPageQueue.Count() < sClearPagesTarget / 2
		&& sScrubberCondition.EntriesCount() > 0 && can_scrub_pages()) {
		sScrubberCondition.NotifyAll();
	}
}


/*!	Moves all pages of all stocks back to the global queues. The caller
	write-locks sFreePageQueuesLock (or otherwise knows that no stock is
	being refilled).
*/
static void
drain_page_stocks()
{
	for (int32 i = 0; i < smp_get_num_cpus(); i++) {
		page_stock& stock = sPageStocks[i];
		InterruptsSpinLocker stockLocker(stock.lock);
		while (vm_page* page = stock.freePages.RemoveHead())
			sFreePageQueue.PrependUnlocked(page);
		while (vm_page* page = stock.clearPages.RemoveHead())
			sClearPageQueue.PrependUnlocked(page);
		stock.freeCount = 0;
		stock.clearCount = 0;
	}
}


/*!	Disables the stocks and drains them. The caller has write-locked
	sFreePageQueuesLock.
*/
static void
disable_page_stocks()
{
	atomic_add(&sPageStocksDisabled, 1);
	drain_page_stocks();
}


static void
enable_page_stocks()
{
	atomic_add(&sPageStocksDisabled, -1);
}


static page_num_t
page_stocks_count()
{
	page_num_t count = 0;
	for (int32 i = 0; i < smp_get_num_cpus(); i++)
		count += sPageStocks[i].freeCount + sPageStocks[i].clearCount;
	return count;
}


/*!	Takes a page from this CPU's stock, refilling it from the global queues
	if necessary. Returns \c NULL when the stocks are disabled or the queues
	are empty. The page leaves in state PAGE_STATE_UNUSED, so that nobody
	looking for free pages by their state takes it; \a _wasClear tells
	whether it was a clear one.
*/
static vm_page*
page_stock_take(VMPageQueue::PageList& list, uint32& count, bool& _wasClear)
{
	vm_page* page = list.RemoveHead();
	count--;
	_wasClear = page->State() == PAGE_STATE_CLEAR;
	page->SetState(PAGE_STATE_UNUSED);
	return page;
}


static vm_page*
page_stock_allocate(bool clear, bool& _wasClear, bool& _refilled)
{
	if (atomic_get(&sPageStocksDisabled) != 0)
		return NULL;

	{
		InterruptsLocker interruptsLocker;
		page_stock& stock = sPageStocks[smp_get_current_cpu()];
		SpinLocker stockLocker(stock.lock);
		if (sPageStocksDisabled == 0) {
			if (clear && stock.clearCount > 0) {
				return page_stock_take(stock.clearPages, stock.clearCount,
					_wasClear);
			}
			if (!clear && stock.freeCount > 0) {
				return page_stock_take(stock.freePages, stock.freeCount,
					_wasClear);
			}
		}
	}

	// refill from the queue we want, falling back to the other one
	ReadLocker locker(sFreePageQueuesLock);
	InterruptsLocker interruptsLocker;
	page_stock& stock = sPageStocks[smp_get_current_cpu()];
	SpinLocker stockLocker(stock.lock);
	if (sPageStocksDisabled != 0)
		return NULL;

	_refilled = true;
	for (int pass = 0; pass < 2; pass++) {
		bool clearQueue = clear == (pass == 0);
		VMPageQueue& queue = clearQueue ? sClearPageQueue : sFreePageQueue;
		VMPageQueue::PageList& list
			= clearQueue ? stock.clearPages : stock.freePages;
		uint32& count = clearQueue ? stock.clearCount : stock.freeCount;

		SpinLocker queueLocker(queue.GetLock());
		while (count < kPageStockBatch) {
			vm_page* page = queue.RemoveHead();
			if (page == NULL)
				break;
			list.Add(page);
			count++;
		}
		queueLocker.Unlock();

		if (count > 0)
			return page_stock_take(list, count, _wasClear);
	}

	return NULL;
}


/*!	Puts a freed page into this CPU's stock and sets its state to
	PAGE_STATE_FREE or PAGE_STATE_CLEAR. The state only changes with the page
	in a stock or a queue: whoever looks for page runs takes free pages out
	of the queues by their state. Returns \c false when the stocks are
	disabled; the caller queues the page then.
*/
static bool
page_stock_free(vm_page* page, bool clear)
{
	if (atomic_get(&sPageStocksDisabled) != 0)
		return false;

	const uint8 state = clear ? PAGE_STATE_CLEAR : PAGE_STATE_FREE;
	{
		InterruptsLocker interruptsLocker;
		page_stock& stock = sPageStocks[smp_get_current_cpu()];
		SpinLocker stockLocker(stock.lock);
		if (sPageStocksDisabled != 0)
			return false;
		uint32& count = clear ? stock.clearCount : stock.freeCount;
		if (count < kPageStockMax) {
			page->SetState(state);
			(clear ? stock.clearPages : stock.freePages).Add(page, false);
			count++;
			return true;
		}
	}

	// full: move this page and a batch to the global queue
	ReadLocker locker(sFreePageQueuesLock);
	InterruptsLocker interruptsLocker;
	page_stock& stock = sPageStocks[smp_get_current_cpu()];
	SpinLocker stockLocker(stock.lock);
	VMPageQueue& queue = clear ? sClearPageQueue : sFreePageQueue;
	SpinLocker queueLocker(queue.GetLock());
	page->SetState(state);
	queue.Prepend(page);
	if (sPageStocksDisabled == 0) {
		VMPageQueue::PageList& list = clear ? stock.clearPages : stock.freePages;
		uint32& count = clear ? stock.clearCount : stock.freeCount;
		while (count > kPageStockMax - kPageStockBatch) {
			queue.Prepend(list.RemoveTail());
			count--;
		}
	}
	return true;
}


static void
free_page(vm_page* page, bool clear)
{
	DEBUG_PAGE_ACCESS_CHECK(page);
	PAGE_ASSERT(page, !page->IsMapped());

	if (page->State() == PAGE_STATE_FREE || page->State() == PAGE_STATE_CLEAR) {
		panic("free_page(): page %p already free", page);
		return;
	}

	VMPageQueue* fromQueue = page_queue_for(page, page->State());

	if (page->CacheRef() != NULL)
		panic("to be freed page %p has cache", page);
	if (page->IsMapped())
		panic("to be freed page %p has mappings", page);

	if (fromQueue != NULL)
		fromQueue->RemoveUnlocked(page);

	TA(FreePage(page->PhysicalPageNumber()));

#if VM_PAGE_ALLOCATION_TRACKING_AVAILABLE
	page->allocation_tracking_info.Clear();
#endif

	DEBUG_PAGE_ACCESS_END(page);

	if (page_stock_free(page, clear))
		return;

	ReadLocker locker(sFreePageQueuesLock);

	if (clear) {
		page->SetState(PAGE_STATE_CLEAR);
		sClearPageQueue.PrependUnlocked(page);
	} else {
		page->SetState(PAGE_STATE_FREE);
		sFreePageQueue.PrependUnlocked(page);
	}

	locker.Unlock();
}


/*!	The caller must make sure that no-one else tries to change the page's state
	while the function is called. If the page has a cache, this can be done by
	locking the cache.
*/
static void
set_page_state(vm_page *page, int pageState)
{
	DEBUG_PAGE_ACCESS_CHECK(page);

	if (pageState == PAGE_STATE_MODIFIED) {
		// (also when that is its state already: whoever wrote the page back
		// while it was changed again returns it this way)
		if (VMCache* cache = page->Cache())
			cache->PageModified(page);
	}

	if (pageState == page->State())
		return;

	if (page->State() == PAGE_STATE_FREE || page->State() == PAGE_STATE_CLEAR) {
		panic("set_page_state(): page %p is free/clear", page);
		return;
	}
	if (pageState == PAGE_STATE_FREE || pageState == PAGE_STATE_CLEAR) {
		panic("set_page_state(): target state is free/clear");
		return;
	}
	if (pageState == PAGE_STATE_CACHED) {
		PAGE_ASSERT(page, !page->IsMapped());
		PAGE_ASSERT(page, !page->modified);
	}

	VMPageQueue* fromQueue = page_queue_for(page, page->State());
	VMPageQueue* toQueue = page_queue_for(page, pageState);

	VMCache* cache = page->Cache();
	if (cache != NULL && cache->temporary) {
		if (pageState == PAGE_STATE_MODIFIED)
			atomic_add(&sModifiedTemporaryPages, 1);
		else if (page->State() == PAGE_STATE_MODIFIED)
			atomic_add(&sModifiedTemporaryPages, -1);
	}

	// move the page
	if (toQueue == fromQueue) {
		// Note: Theoretically we are required to lock when changing the page
		// state, even if we don't change the queue. We actually don't have to
		// do this, though, since only for the active queue there are different
		// page states and active pages have a cache that must be locked at
		// this point. So we rely on the fact that everyone must lock the cache
		// before trying to change/interpret the page state.
		PAGE_ASSERT(page, cache != NULL);
		cache->AssertLocked();
		page->SetState(pageState);
	} else {
		if (fromQueue != NULL)
			fromQueue->RemoveUnlocked(page);

		page->SetState(pageState);

		if (toQueue != NULL)
			toQueue->AppendUnlocked(page);
	}
}


static void
clear_page(struct vm_page *page)
{
	vm_memset_physical(page->PhysicalPageNumber() << PAGE_SHIFT, 0,
		B_PAGE_SIZE);
}


static status_t
mark_page_range_in_use(page_num_t startPage, page_num_t length, bool wired)
{
	TRACE(("mark_page_range_in_use: start %#" B_PRIxPHYSADDR ", len %#"
		B_PRIxPHYSADDR "\n", startPage, length));

	if (sPhysicalPageOffset > startPage) {
		dprintf("mark_page_range_in_use(%#" B_PRIxPHYSADDR ", %#" B_PRIxPHYSADDR
			"): start page is before free list\n", startPage, length);
		if (sPhysicalPageOffset - startPage >= length)
			return B_OK;
		length -= sPhysicalPageOffset - startPage;
		startPage = sPhysicalPageOffset;
	}

	startPage -= sPhysicalPageOffset;

	if (startPage + length > sNumPages) {
		dprintf("mark_page_range_in_use(%#" B_PRIxPHYSADDR ", %#" B_PRIxPHYSADDR
			"): range would extend past free list\n", startPage, length);
		if (startPage >= sNumPages)
			return B_OK;
		length = sNumPages - startPage;
	}

	WriteLocker locker(sFreePageQueuesLock);
	disable_page_stocks();

	for (page_num_t i = 0; i < length; i++) {
		vm_page *page = &sPages[startPage + i];
		switch (page->State()) {
			case PAGE_STATE_FREE:
			case PAGE_STATE_CLEAR:
			{
				// This violates the page reservation policy, since we remove pages
				// from the free/clear queues without having reserved them before.
				// This should happen in the early boot process only, though.
				ASSERT(gKernelStartup);

				DEBUG_PAGE_ACCESS_START(page);
				VMPageQueue& queue = page->State() == PAGE_STATE_FREE
					? sFreePageQueue : sClearPageQueue;
				queue.Remove(page);
				page->SetState(wired ? PAGE_STATE_WIRED : PAGE_STATE_UNUSED);
				page->busy = false;
				atomic_add(&sUnreservedFreePages, -1);
				DEBUG_PAGE_ACCESS_END(page);
				break;
			}
			case PAGE_STATE_WIRED:
			case PAGE_STATE_UNUSED:
				break;
			case PAGE_STATE_ACTIVE:
			case PAGE_STATE_INACTIVE:
			case PAGE_STATE_MODIFIED:
			case PAGE_STATE_CACHED:
			default:
				// uh
				panic("mark_page_range_in_use: page %#" B_PRIxPHYSADDR
					" in non-free state %d!\n", startPage + i, page->State());
				break;
		}
	}

	enable_page_stocks();
	return B_OK;
}


/*!
	This is a background thread that clears free pages, and moves them over
	to the clear queue, so that programs don't have to wait for that. It wakes
	up when half of the clear pages it keeps ready are gone.
*/
static int32
page_scrubber(void *unused)
{
	(void)(unused);

	TRACE(("page_scrubber starting...\n"));

	for (;;) {
		if (sClearPageQueue.Count() >= sClearPagesTarget
			|| !can_scrub_pages()) {
			ConditionVariableEntry entry;
			sScrubberCondition.Add(&entry);
			// Pages may have been taken since we looked.
			if (sClearPageQueue.Count() >= sClearPagesTarget / 2
				|| !can_scrub_pages()) {
				entry.Wait();
			}
			continue;
		}

		// Since we temporarily remove pages from the free pages reserve,
		// we must make sure we don't cause a violation of the page
		// reservation warranty. The following is usually stricter than
		// necessary, because we don't have information on how many of the
		// reserved pages have already been allocated.
		int32 reserved = reserve_some_pages(SCRUB_SIZE,
			kPageReserveForPriority[VM_PRIORITY_USER]);
		if (reserved == 0)
			continue;

		// get some pages from the free queue, mostly sorted
		ReadLocker locker(sFreePageQueuesLock);

		vm_page *page[SCRUB_SIZE];
		int32 scrubCount = 0;
		for (int32 i = 0; i < reserved; i++) {
			page[i] = sFreePageQueue.RemoveHeadUnlocked();
			if (page[i] == NULL)
				break;

			DEBUG_PAGE_ACCESS_START(page[i]);

			page[i]->SetState(PAGE_STATE_ACTIVE);
			page[i]->busy = true;
			scrubCount++;
		}

		locker.Unlock();

		if (scrubCount == 0) {
			unreserve_pages(reserved);
			continue;
		}

		TA(ScrubbingPages(scrubCount));

		// clear them
		for (int32 i = 0; i < scrubCount; i++)
			clear_page(page[i]);

		locker.Lock();

		// and put them into the clear queue
		// process the array reversed when prepending to preserve sequential order
		for (int32 i = scrubCount - 1; i >= 0; i--) {
			page[i]->SetState(PAGE_STATE_CLEAR);
			page[i]->busy = false;
			DEBUG_PAGE_ACCESS_END(page[i]);
			sClearPageQueue.PrependUnlocked(page[i]);
		}

		locker.Unlock();

		unreserve_pages(reserved);

		TA(ScrubbedPages(scrubCount));
	}

	return 0;
}


static void
init_page_marker(vm_page &marker)
{
	marker.SetCacheRef(NULL);
	marker.InitState(PAGE_STATE_UNUSED);
	marker.busy = true;
#if DEBUG_PAGE_QUEUE
	marker.queue = NULL;
#endif
#if DEBUG_PAGE_ACCESS
	marker.accessing_thread = thread_get_current_thread_id();
#endif
}


static void
remove_page_marker(struct vm_page &marker)
{
	DEBUG_PAGE_ACCESS_CHECK(&marker);

	if (marker.State() < PAGE_STATE_FIRST_UNQUEUED)
		page_queue_for(&marker, marker.State())->RemoveUnlocked(&marker);

	marker.SetState(PAGE_STATE_UNUSED);
}


/*!	Takes a marker from the pool, \c NULL if all are in use. */
static vm_page*
get_page_marker()
{
	int32 free = atomic_get(&sFreePageMarkers);
	while (free != 0) {
		uint32 index = __builtin_ctz((uint32)free);
		int32 previous = atomic_test_and_set(&sFreePageMarkers,
			free & ~(int32)(1u << index), free);
		if (previous == free) {
			vm_page& marker = sPageMarkers[kPageDaemonMarkerCount + index];
			init_page_marker(marker);
			return &marker;
		}
		free = previous;
	}

	return NULL;
}


static void
put_page_marker(vm_page* marker)
{
	remove_page_marker(*marker);
	atomic_or(&sFreePageMarkers,
		(int32)(1u << (marker - sPageMarkers - kPageDaemonMarkerCount)));
}


/*!	Goes once through a split queue, for a full scan of the page daemon (the
	only thread that may use this): from the oldest page to the newest, a few
	pages of each part in turn. Pages may be removed from the queue or put at
	its end meanwhile, the ones just returned included.
	Many scans end early, when they have found enough pages. So each begins with
	the part after the one the last scan ended with: otherwise the pages of the
	first parts would be aged and taken away all the time, those of the last
	ones hardly ever. A scan that saw all pages ended with the longest part, and
	the next one begins with that: it would always be the last one otherwise.
*/
class PageQueueScan {
public:
	PageQueueScan(SplitPageQueue& queue)
		:
		fQueue(queue),
		fPart(queue.ScanStart()),
		fRun(0),
		fLastPart(fPart),
		fComplete(false)
	{
		for (uint32 i = 0; i < SplitPageQueue::CountParts(); i++) {
			fToScan[i] = queue.PartAt(i).Count();
			init_page_marker(sPageMarkers[i]);
			fMarked[i] = false;
		}
	}

	~PageQueueScan()
	{
		for (uint32 i = 0; i < SplitPageQueue::CountParts(); i++) {
			if (fMarked[i])
				fQueue.PartAt(i).RemoveUnlocked(&sPageMarkers[i]);
		}
		fQueue.SetScanStart(fComplete ? fLastPart : fLastPart + 1);
	}

	/*!	Returns the next page that isn't busy, \c NULL at the end. As nothing is
		locked, the caller has to lock the page's cache and look at the page
		again.
	*/
	vm_page* Next()
	{
		for (uint32 finished = 0; finished < SplitPageQueue::CountParts();) {
			if (fRun < kPagesInTurn) {
				if (vm_page* page = _NextInPart()) {
					fRun++;
					fLastPart = fPart;
					return page;
				}
				finished++;
			}
			fPart = (fPart + 1) % SplitPageQueue::CountParts();
			fRun = 0;
		}
		fComplete = true;
		return NULL;
	}

private:
	vm_page* _NextInPart()
	{
		if (fToScan[fPart] == 0)
			return NULL;

		VMPageQueue& queue = fQueue.PartAt(fPart);
		vm_page* marker = &sPageMarkers[fPart];
		InterruptsSpinLocker locker(queue.GetLock());

		vm_page* page;
		if (fMarked[fPart]) {
			page = queue.Next(marker);
			queue.Remove(marker);
			fMarked[fPart] = false;
		} else
			page = queue.Head();

		for (; page != NULL && fToScan[fPart] > 0; page = queue.Next(page)) {
			fToScan[fPart]--;
			if (!page->busy) {
				// mark the position
				queue.InsertAfter(page, marker);
				fMarked[fPart] = true;
				return page;
			}
		}

		fToScan[fPart] = 0;
		return NULL;
	}

private:
	static const uint32 kPagesInTurn = 32;

	SplitPageQueue&	fQueue;
	uint32			fPart;
	uint32			fRun;
						// pages of this part in this turn
	uint32			fLastPart;
						// the one the last page was from
	bool			fComplete;
	page_num_t		fToScan[SplitPageQueue::kMaxParts];
	bool			fMarked[SplitPageQueue::kMaxParts];
						// whether the part's marker is in the queue
};


// #pragma mark -


#if ENABLE_SWAP_SUPPORT
static bool
free_page_swap_space(vm_page *page)
{
	DEBUG_PAGE_ACCESS_CHECK(page);
	PAGE_ASSERT(page, page->State() == PAGE_STATE_ACTIVE);

	VMCache* cache = page->Cache();
	if (cache->temporary && cache->StoreHasPage(page->cache_offset << PAGE_SHIFT)) {
		if (swap_free_page_swap_space(page)) {
			// We need to mark the page modified, since otherwise it could be
			// stolen and we'd lose its data.
			page->modified = true;
			TD(FreedPageSwap(page));
			return true;
		}
	}
	return false;
}
#endif


/*!	Without a \a marker, it starts at the queue's head every time. */
static vm_page *
find_cached_page_candidate(vm_page* marker)
{
	if (marker != NULL)
		DEBUG_PAGE_ACCESS_CHECK(marker);

	InterruptsSpinLocker locker(sCachedPageQueue.GetLock());
	vm_page *page;

	if (marker == NULL || marker->State() == PAGE_STATE_UNUSED) {
		// Get the first free pages of the (in)active queue
		page = sCachedPageQueue.Head();
	} else {
		// Get the next page of the current queue
		if (marker->State() != PAGE_STATE_CACHED) {
			panic("invalid marker %p state", marker);
			return NULL;
		}

		page = sCachedPageQueue.Next(marker);
		sCachedPageQueue.Remove(marker);
		marker->SetState(PAGE_STATE_UNUSED);
	}

	while (page != NULL) {
		if (!page->busy) {
			// we found a candidate, insert marker
			if (marker != NULL) {
				marker->SetState(PAGE_STATE_CACHED);
				sCachedPageQueue.InsertAfter(page, marker);
			}
			return page;
		}

		page = sCachedPageQueue.Next(page);
	}

	return NULL;
}


static bool
free_cached_page(vm_page *page, bool dontWait)
{
	// try to lock the page's cache
	if (vm_cache_acquire_locked_page_cache(page, dontWait) == NULL)
		return false;
	VMCache* cache = page->Cache();

	AutoLocker<VMCache> cacheLocker(cache, true);
	MethodDeleter<VMCache, void, &VMCache::ReleaseRefLocked> _2(cache);

	// check again if that page is still a candidate
	if (page->busy || page->State() != PAGE_STATE_CACHED)
		return false;

	DEBUG_PAGE_ACCESS_START(page);

	PAGE_ASSERT(page, !page->IsMapped());
	PAGE_ASSERT(page, !page->modified);

	// we can now steal this page

	cache->RemovePage(page);
		// Now the page doesn't have cache anymore, so no one else (e.g.
		// vm_page_allocate_page_run() can pick it up), since they would be
		// required to lock the cache first, which would fail.

	sCachedPageQueue.RemoveUnlocked(page);
	return true;
}


/*!	Puts a cached page that has been read since it was queued at the end of
	the queue and forgets that it was read (see
	vm_page_mark_cached_page_used()).
	\return Whether it did, i.e. whether the page should not be freed yet.
*/
static bool
give_cached_page_second_chance(vm_page* page, bool dontWait)
{
	// Just a hint without the cache's lock: this is the same page, but it may
	// belong to someone else by now.
	if (!page->accessed)
		return false;

	if (vm_cache_acquire_locked_page_cache(page, dontWait) == NULL)
		return false;
	VMCache* cache = page->Cache();

	const bool used = !page->busy && page->State() == PAGE_STATE_CACHED
		&& page->accessed;
	if (used) {
		DEBUG_PAGE_ACCESS_START(page);
		page->accessed = false;
		sCachedPageQueue.RequeueUnlocked(page, true);
		DEBUG_PAGE_ACCESS_END(page);
	}

	cache->ReleaseRefAndUnlock();
	return used;
}


static uint32
free_cached_pages(uint32 pagesToFree, bool dontWait)
{
	vm_page* marker = get_page_marker();
	forbid_page_faults();

	uint32 pagesFreed = 0;

	// Pages that were read again get a second chance. Not all of them,
	// though: a thread that needs one page must not look at the whole queue
	// first when everything in it has been used.
	uint32 secondChances = marker != NULL ? 32 + pagesToFree * 2 : 0;

	while (pagesFreed < pagesToFree) {
		vm_page *page = find_cached_page_candidate(marker);
		if (page == NULL)
			break;

		if (secondChances > 0
			&& give_cached_page_second_chance(page, dontWait)) {
			secondChances--;
			continue;
		}

		if (free_cached_page(page, dontWait)) {
			ReadLocker locker(sFreePageQueuesLock);
			page->SetState(PAGE_STATE_FREE);
			DEBUG_PAGE_ACCESS_END(page);
			sFreePageQueue.PrependUnlocked(page);
			locker.Unlock();

			TA(StolenPage());

			pagesFreed++;
			atomic_add(&sCachedPagesFreed, 1);
		} else if (marker == NULL) {
			// the next look would find the same page again
			break;
		}
	}

	if (marker != NULL)
		put_page_marker(marker);
	permit_page_faults();

	return pagesFreed;
}


static uint32
idle_scan_runs_for_full_queue(const page_stats& pageStats)
{
	uint64 available = (uint64)std::max(pageStats.totalFreePages, (int32)0)
		+ std::max(pageStats.cachedPages, (int32)0);
	uint64 total = vm_page_num_pages();

	uint32 runs = kIdleRunsForFullQueue;
	for (uint64 share = 16; share > 1 && available * share >= total;
			share /= 2) {
		runs *= 2;
	}
	return runs;
}


/*!	Ages one active page of the locked cache, without TLB invalidations
	(#100), and puts it at the end of the queue if it stays active.
*/
static void
idle_scan_page(vm_page* page, VMCache* cache, bool unmapTemporary)
{
	DEBUG_PAGE_ACCESS_START(page);

	if (page->busy) {
		// page is busy -- requeue at the end
		vm_page_requeue(page, true, NULL);
		DEBUG_PAGE_ACCESS_END(page);
		return;
	}

	// With memory to spare, keep even inactive temporary pages mapped.
	// A full scan under pressure checks for fresh accesses before reclaiming
	// them. When memory is short, unmap them so a fault reactivates them.
	int32 usageCount;
	if (unmapTemporary && cache->temporary && page->WiredCount() == 0
			&& page->usage_count == 0) {
		usageCount = vm_remove_all_page_mappings_if_unaccessed(page);
	} else
		usageCount = vm_test_and_clear_page_mapping_accessed(page);

	if (usageCount > 0) {
		usageCount += page->usage_count + kPageUsageAdvance;
		if (usageCount > kPageUsageMax)
			usageCount = kPageUsageMax;

#if ENABLE_SWAP_SUPPORT
		free_page_swap_space(page);
#endif
	} else {
		usageCount += page->usage_count - (int32)kPageUsageDecline;
		if (usageCount < 0) {
			usageCount = 0;
			set_page_state(page, PAGE_STATE_INACTIVE);
		}
	}

	page->usage_count = usageCount;

	// Go on with the next page next time: the scan is a clock over the
	// queue. (It used to look at the head again, so it kept working the same
	// few pages until they went inactive.)
	if (page->State() == PAGE_STATE_ACTIVE)
		vm_page_requeue(page, true, NULL);

	DEBUG_PAGE_ACCESS_END(page);
}


static void idle_scan_active_pages(VMPageQueue& queue, uint32 runs);


static void
idle_scan_active_pages(page_stats& pageStats)
{
	const uint32 runs = idle_scan_runs_for_full_queue(pageStats);
	for (uint32 i = 0; i < SplitPageQueue::CountParts(); i++)
		idle_scan_active_pages(sActivePageQueue.PartAt(i), runs);
}


static void
idle_scan_active_pages(VMPageQueue& queue, uint32 runs)
{
	// We want to scan the whole queue in roughly \a runs runs.
	uint32 maxToScan = queue.Count() / runs + 1;
	// Only the fastest scan has less than 1/16 of memory free or cached.
	const bool unmapTemporary = runs == kIdleRunsForFullQueue;

	while (maxToScan > 0) {
		maxToScan--;

		// Get the next page. Note that we don't bother to lock here. We go with
		// the assumption that on all architectures reading/writing pointers is
		// atomic. Beyond that it doesn't really matter. We have to unlock the
		// queue anyway to lock the page's cache, and we'll recheck afterwards.
		vm_page* page = queue.Head();
		if (page == NULL)
			break;

		// lock the page's cache
		VMCache* cache = vm_cache_acquire_locked_page_cache(page, true);
		if (cache == NULL)
			continue;

		// Handle this page and the next ones of the same cache. Whether a
		// page belongs to the cache is stable while we hold its lock.
		for (uint32 run = 1; ; run++) {
			if (page->Cache() == cache && page->State() == PAGE_STATE_ACTIVE)
				idle_scan_page(page, cache, unmapTemporary);

			if (maxToScan == 0 || run >= kIdleScanCacheRun)
				break;
			page = queue.Head();
			if (page == NULL || page->Cache() != cache)
				break;
			maxToScan--;
		}

		cache->ReleaseRefAndUnlock();
	}
}


//! What a full scan did.
struct full_scan_result {
	uint32	reclaimed;		// pages cached or freed
	uint32	flushed;		// pages given to a page writer
	uint32	deactivated;	// pages moved from the active to the inactive queue
	uint32	aged;			// pages not used since they were last looked at
};


static void
full_scan_inactive_pages(page_stats& pageStats, int32 despairLevel,
	full_scan_result& _result)
{
	int32 pagesToFree = active_paging_deficit(pageStats);
	if (pagesToFree <= 0)
		return;

	bigtime_t time = system_time();
	uint32 pagesScanned = 0;
	uint32 pagesToCached = 0;
	uint32 pagesToModified = 0;
	uint32 pagesToActive = 0;

	// Determine how many pages at maximum to send to the modified queue. Since
	// it is relatively expensive to page out pages, we do that on a grander
	// scale only when things get desperate. Pages waiting to be paged out
	// already count: scans follow each other quickly, and must not send
	// everything there is to a slow disk.
	uint32 maxToFlush = 32;
	if (despairLevel > 1) {
		const int32 maxPending = std::min(std::max(pagesToFree, (int32)256) * 4,
			(int32)10000);
		maxToFlush = std::max(
			maxPending - atomic_get(&sModifiedTemporaryPages), (int32)0);
	}

	PageQueueScan scan(sInactivePageQueue);
	ModifiedPageQueue* modifiedQueue = NULL;

	while (pagesToFree > 0) {
		// get the next page
		vm_page* page = scan.Next();
		if (page == NULL)
			break;

		// lock the page's cache
		VMCache* cache = vm_cache_acquire_locked_page_cache(page, true);
		if (cache == NULL || page->busy
				|| page->State() != PAGE_STATE_INACTIVE) {
			if (cache != NULL)
				cache->ReleaseRefAndUnlock();
			continue;
		}

		pagesScanned++;

		DEBUG_PAGE_ACCESS_START(page);

		// Get the accessed count, clear the accessed/modified flags and
		// unmap the page, if it hasn't been accessed.
		int32 usageCount;
		if (page->WiredCount() > 0)
			usageCount = vm_clear_page_mapping_accessed_flags(page);
		else
			usageCount = vm_remove_all_page_mappings_if_unaccessed(page);

		// update usage count
		if (usageCount > 0) {
			usageCount += page->usage_count + kPageUsageAdvance;
			if (usageCount > kPageUsageMax)
				usageCount = kPageUsageMax;
		} else {
			if (page->usage_count > 0)
				_result.aged++;
			usageCount += page->usage_count - (int32)kPageUsageDecline;
			if (usageCount < 0)
				usageCount = 0;
		}

		page->usage_count = usageCount;

		// Move to fitting queue or requeue:
		// * Active mapped pages go to the active queue.
		// * Inactive mapped (i.e. wired) pages are requeued.
		// * The remaining pages are cachable. Thus, if unmodified they go to
		//   the cached queue, otherwise to the modified queue (up to a limit).
		//   Note that until in the idle scanning we don't exempt pages of
		//   temporary caches. Apparently we really need memory, so we better
		//   page out memory as well.
		bool isMapped = page->IsMapped();
		if (usageCount > 0) {
			if (isMapped) {
				set_page_state(page, PAGE_STATE_ACTIVE);
				pagesToActive++;
			} else
				vm_page_requeue(page, true, NULL);
		} else if (isMapped) {
			vm_page_requeue(page, true, NULL);
		} else if (!page->modified) {
			set_page_state(page, PAGE_STATE_CACHED);
			pagesToFree--;
			pagesToCached++;
		} else if (maxToFlush > 0) {
			if (pagesToModified != 0 && modifiedQueue != cache->ModifiedQueue()) {
				// This page has a different modified queue than the previous one(s).
				// Wake up the previous queue before switching.
				if (modifiedQueue == NULL)
					modifiedQueue = &sDefaultModifiedPageQueue;
				modifiedQueue->NotifyWriter();
				modifiedQueue = cache->ModifiedQueue();
			}

			set_page_state(page, PAGE_STATE_MODIFIED);
			maxToFlush--;
			pagesToModified++;
		} else
			vm_page_requeue(page, true, NULL);

		DEBUG_PAGE_ACCESS_END(page);

		cache->ReleaseRefAndUnlock();
	}

	_result.reclaimed += pagesToCached;
	_result.flushed += pagesToModified;

	time = system_time() - time;
	TRACE_DAEMON("  -> inactive scan (%7" B_PRId64 " us): scanned: %7" B_PRIu32
		", moved: %" B_PRIu32 " -> cached, %" B_PRIu32 " -> modified, %"
		B_PRIu32 " -> active\n", time, pagesScanned, pagesToCached,
		pagesToModified, pagesToActive);

	// wake up the page writer, if we tossed it some pages
	if (pagesToModified > 0) {
		if (modifiedQueue == NULL)
			modifiedQueue = &sDefaultModifiedPageQueue;
		modifiedQueue->NotifyWriter();
	}
}


static void
full_scan_active_pages(page_stats& pageStats, int32 despairLevel,
	full_scan_result& _result)
{
	int32 pagesToDeactivate = active_paging_deficit(pageStats)
		+ std::max((int32)sInactivePagesTarget
			- (int32)sInactivePageQueue.Count(), (int32)0);
	if (pagesToDeactivate <= 0)
		return;

	bigtime_t time = system_time();
	uint32 pagesAccessed = 0;
	uint32 pagesToInactive = 0;
	uint32 pagesScanned = 0;

	PageQueueScan scan(sActivePageQueue);

	while (pagesToDeactivate > 0) {
		// get the next page
		vm_page* page = scan.Next();
		if (page == NULL)
			break;

		// lock the page's cache
		VMCache* cache = vm_cache_acquire_locked_page_cache(page, true);
		if (cache == NULL || page->busy || page->State() != PAGE_STATE_ACTIVE) {
			if (cache != NULL)
				cache->ReleaseRefAndUnlock();
			continue;
		}

		pagesScanned++;

		DEBUG_PAGE_ACCESS_START(page);

		// Get the page active/modified flags and update the page's usage count.
		// Without TLB invalidations: a stale entry only delays the accessed
		// flag being set again (#100).
		int32 usageCount = vm_test_and_clear_page_mapping_accessed(page);

		if (usageCount > 0) {
			usageCount += page->usage_count + kPageUsageAdvance;
			if (usageCount > kPageUsageMax)
				usageCount = kPageUsageMax;
			pagesAccessed++;

#if ENABLE_SWAP_SUPPORT
			free_page_swap_space(page);
#endif
		} else {
			usageCount += page->usage_count - (int32)kPageUsageDecline;
			if (usageCount <= 0) {
				usageCount = 0;
				set_page_state(page, PAGE_STATE_INACTIVE);
				pagesToInactive++;
				pagesToDeactivate--;
			} else
				_result.aged++;
		}

		page->usage_count = usageCount;

		// Go on behind this page next time, as the idle scan does: scans
		// start at the head of the queue, and would age the pages there with
		// each of them, and those further back never.
		if (page->State() == PAGE_STATE_ACTIVE)
			vm_page_requeue(page, true, NULL);

		DEBUG_PAGE_ACCESS_END(page);

		cache->ReleaseRefAndUnlock();
	}

	_result.deactivated += pagesToInactive;

	time = system_time() - time;
	TRACE_DAEMON("  ->   active scan (%7" B_PRId64 " us): scanned: %7" B_PRIu32
		", moved: %" B_PRIu32 " -> inactive, encountered %" B_PRIu32 " accessed"
		" ones\n", time, pagesScanned, pagesToInactive, pagesAccessed);
}


static void
page_daemon_idle_scan(page_stats& pageStats)
{
	TRACE_DAEMON("page daemon: idle run\n");

	if (pageStats.totalFreePages < (int32)sFreePagesTarget) {
		// We want more actually free pages, so free some from the cached
		// ones.
		uint32 freed = free_cached_pages(
			sFreePagesTarget - pageStats.totalFreePages, false);
		if (freed > 0)
			unreserve_pages(freed);
		get_page_stats(pageStats);
	}

	// Walk the active list and move pages to the inactive queue.
	get_page_stats(pageStats);
	idle_scan_active_pages(pageStats);
}


static full_scan_result
page_daemon_full_scan(page_stats& pageStats, int32 despairLevel)
{
	full_scan_result result = {};

	TRACE_DAEMON("page daemon: full run: free: %" B_PRIu32 ", cached: %"
		B_PRIu32 ", to free: %" B_PRId32 "\n", pageStats.totalFreePages,
		pageStats.cachedPages, active_paging_deficit(pageStats));

	// Walk the inactive list and transfer pages to the cached and modified
	// queues.
	full_scan_inactive_pages(pageStats, despairLevel, result);

	// Free cached pages. Also wake up reservation waiters.
	get_page_stats(pageStats);
	int32 pagesToFree = pageStats.unsatisfiedReservations + sFreePagesTarget
		- (pageStats.totalFreePages);
	if (pagesToFree > 0) {
		uint32 freed = free_cached_pages(pagesToFree, true);
		if (freed > 0)
			unreserve_pages(freed);
		result.reclaimed += freed;
	}

	// Walk the active list and move pages to the inactive queue.
	get_page_stats(pageStats);
	full_scan_active_pages(pageStats, despairLevel, result);

	return result;
}


static status_t
page_daemon(void* /*unused*/)
{
	int32 despairLevel = 0;
	bigtime_t idleWait = kBusyScanMinInterval;

	while (true) {
		sPageDaemonCondition.ClearActivated();

		update_cache_churn();

		// evaluate the free pages situation
		page_stats pageStats;
		get_page_stats(pageStats);

		if (!(sPageDaemonPaging ? active_paging_deficit(pageStats) > 0
				: do_active_paging(pageStats))) {
			// Things look good -- just maintain statistics and keep the pool
			// of actually free pages full enough.
			sPageDaemonPaging = false;
			despairLevel = 0;
			idleWait = kBusyScanMinInterval;
			page_daemon_idle_scan(pageStats);
			sPageDaemonCondition.Wait(
				maintenance_deadline(system_time(), kIdleScanWaitInterval),
				false, B_ABSOLUTE_TIMEOUT);
			continue;
		}

		// Not enough free pages. We need to do some real work.
		sPageDaemonPaging = true;
		despairLevel = std::min(despairLevel + 1, (int32)3);
		const full_scan_result result
			= page_daemon_full_scan(pageStats, despairLevel);

		// Don't wait after the first full scan, but rather immediately
		// check whether we were successful in freeing enough pages and
		// re-run with increased despair level. The first scan is
		// conservative with respect to moving inactive modified pages to
		// the modified list to avoid thrashing. The second scan, however,
		// will not hold back.
		if (despairLevel == 1)
			continue;

		if (result.reclaimed > 0) {
			idleWait = kBusyScanMinInterval;
			continue;
		}

		if (result.flushed > 0 || atomic_get(&sModifiedTemporaryPages) > 0) {
			// The next pages come from the page writer, which wakes us.
			if (sPageDaemonCondition.Wait(kBusyScanWriteWait, false)) {
				idleWait = kBusyScanMinInterval;
				continue;
			}
		}

		// Nothing to free yet. The pages just deactivated, and those not used
		// since the last scan, can be when we look again; but leave time for
		// them to be used. If there are none (all memory is wired, or swap
		// is full), looking again won't help soon. This wait is not cut short:
		// each thread that runs out of memory would have us look at all pages
		// again.
		if (result.deactivated > 0 || result.aged > 0)
			idleWait = kBusyScanMinInterval;
		snooze(idleWait);
		idleWait = std::min(idleWait * 2, kBusyScanMaxInterval);
	}

	return B_OK;
}


/*!	Returns how many pages could *not* be reserved.
*/
static uint32
reserve_pages(uint32 missing, int priority, bool dontWait)
{
	const uint32 requested = missing;
	const int32 dontTouch = kPageReserveForPriority[priority];

	while (true) {
		missing -= reserve_some_pages(missing, dontTouch);
		if (missing == 0) {
			wake_page_daemon_if_low();
			return 0;
		}

		if (sUnsatisfiedPageReservations == 0) {
			// Never wait for a page's cache lock here: every thread that
			// reserves walks the cached queue from its head, so they queue on
			// one cache's lock after another and mostly find the page gone
			// once they get it. Pages of a locked cache are skipped, as the
			// page daemon's full scan does; if too few are left, we wait for
			// the daemon below.
			missing -= free_cached_pages(missing, true);
			if (missing == 0) {
				wake_page_daemon_if_low();
				return 0;
			}
		}

		if (dontWait)
			return missing;

		// we need to wait for pages to become available

		MutexLocker pageDeficitLocker(sPageDeficitLock);
		if (atomic_get(&sUnreservedFreePages) > dontTouch) {
			// the situation changed
			pageDeficitLocker.Unlock();
			continue;
		}

		const bool notifyDaemon = (sUnsatisfiedPageReservations == 0);
		sUnsatisfiedPageReservations += missing;

		PageReservationWaiter waiter;
		waiter.thread = thread_get_current_thread();
		waiter.dontTouch = dontTouch;
		waiter.requested = requested;
		waiter.reserved = requested - missing;

		// insert ordered (i.e. after all waiters with higher or equal priority)
		PageReservationWaiter* otherWaiter = NULL;
		for (PageReservationWaiterList::Iterator it
					= sPageReservationWaiters.GetIterator();
				(otherWaiter = it.Next()) != NULL;) {
			if (waiter < *otherWaiter)
				break;
		}

		if (otherWaiter != NULL && sPageReservationWaiters.Head() == otherWaiter) {
			// We're higher-priority than the head waiter; steal its reservation.
			if (otherWaiter->reserved >= missing) {
				otherWaiter->reserved -= missing;
				return 0;
			}

			missing -= otherWaiter->reserved;
			waiter.reserved += otherWaiter->reserved;
			otherWaiter->reserved = 0;
		} else if (!sPageReservationWaiters.IsEmpty() && waiter.reserved != 0) {
			// We're lower-priority than the head waiter, but we have a reservation.
			// We must have raced with other threads somehow. Unreserve and try again.
			sUnsatisfiedPageReservations -= missing;
			missing += waiter.reserved;
			atomic_add(&sUnreservedFreePages, waiter.reserved);
			wake_up_page_reservation_waiters();
			continue;
		}

		sPageReservationWaiters.InsertBefore(otherWaiter, &waiter);

		waiter.condition.Init(&waiter, "waiting for pages");
		ConditionVariableEntry entry;
		waiter.condition.Add(&entry);

		if (notifyDaemon)
			sPageDaemonCondition.WakeUp();

		pageDeficitLocker.Unlock();

		low_resource(B_KERNEL_RESOURCE_PAGES, missing, B_RELATIVE_TIMEOUT, 0);
		entry.Wait();

		// Whoever served us holds the lock until it's done with the waiter,
		// which lives on our stack.
		pageDeficitLocker.Lock();

		ASSERT(waiter.requested == waiter.reserved);
		return 0;
	}
}


void
vm_page_init_num_pages(kernel_args *args)
{
	// calculate the size of memory by looking at the physical_memory_range array
	sPhysicalPageOffset = args->physical_memory_range[0].start / B_PAGE_SIZE;
	page_num_t physicalPagesEnd = sPhysicalPageOffset
		+ args->physical_memory_range[0].size / B_PAGE_SIZE;

	sNonExistingPages = 0;
	sIgnoredPages = args->ignored_physical_memory / B_PAGE_SIZE;

	for (uint32 i = 1; i < args->num_physical_memory_ranges; i++) {
		page_num_t start = args->physical_memory_range[i].start / B_PAGE_SIZE;
		if (start > physicalPagesEnd)
			sNonExistingPages += start - physicalPagesEnd;
		physicalPagesEnd = start
			+ args->physical_memory_range[i].size / B_PAGE_SIZE;

#ifdef LIMIT_AVAILABLE_MEMORY
		page_num_t available
			= physicalPagesEnd - sPhysicalPageOffset - sNonExistingPages;
		if (available > LIMIT_AVAILABLE_MEMORY * (1024 * 1024 / B_PAGE_SIZE)) {
			physicalPagesEnd = sPhysicalPageOffset + sNonExistingPages
				+ LIMIT_AVAILABLE_MEMORY * (1024 * 1024 / B_PAGE_SIZE);
			break;
		}
#endif
	}

	TRACE(("first phys page = %#" B_PRIxPHYSADDR ", end %#" B_PRIxPHYSADDR "\n",
		sPhysicalPageOffset, physicalPagesEnd));

	sNumPages = physicalPagesEnd - sPhysicalPageOffset;
}


status_t
vm_page_init(kernel_args *args)
{
	TRACE(("vm_page_init: entry\n"));

	// Two parts of the active and inactive queues per CPU, so that it is rare
	// that two need the same one at once.
	uint32 queueParts = 1;
	if (args->num_cpus > 1) {
		while (queueParts < args->num_cpus * 2
			&& queueParts < SplitPageQueue::kMaxParts) {
			queueParts *= 2;
		}
	}
	SplitPageQueue::SetPartCount(queueParts);

	// init page queues
	sDefaultModifiedPageQueue.Init();
	sInactivePageQueue.Init();
	sActivePageQueue.Init();
	sCachedPageQueue.Init();
	sFreePageQueue.Init();
	sClearPageQueue.Init();

	new (&sPageReservationWaiters) PageReservationWaiterList;

	// VMPageLink holds a page's index plus one in 32 bits
	if (sNumPages + kPageMarkerCount >= 0xffffffff) {
		panic("vm_page_init: too many pages for 32-bit links: %#"
			B_PRIxPHYSADDR, sNumPages);
	}

	// map in the new free page table, and the queue markers after it
	sPages = (vm_page *)vm_allocate_early(args,
		(sNumPages + kPageMarkerCount) * sizeof(vm_page), ~0L,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0);
	// a page's number is its distance from here (vm_page::PhysicalPageNumber())
	gPageArrayOrigin = (vm_page*)((addr_t)sPages
		- (addr_t)sPhysicalPageOffset * sizeof(vm_page));
	// a link to a page is its index plus one (VMPageLink)
	gPageLinkBase = sPages - 1;

	TRACE(("vm_init: putting free_page_table @ %p, # ents %" B_PRIuPHYSADDR
		" (size %#" B_PRIxPHYSADDR ")\n", sPages, sNumPages,
		(phys_addr_t)(sNumPages * sizeof(vm_page))));

	// initialize the free page table
	for (uint32 i = 0; i < sNumPages; i++) {
		new(&sPages[i]) vm_page;
		sFreePageQueue.Append(&sPages[i]);

#if VM_PAGE_ALLOCATION_TRACKING_AVAILABLE
		sPages[i].allocation_tracking_info.Clear();
#endif
	}

	// (whoever uses a marker initializes it with init_page_marker())
	sPageMarkers = sPages + sNumPages;
	for (uint32 i = 0; i < kPageMarkerCount; i++) {
		new(&sPageMarkers[i]) vm_page;
		sPageMarkers[i].InitState(PAGE_STATE_UNUSED);
		sPageMarkers[i].busy = true;
	}

	sUnreservedFreePages = sNumPages;

	TRACE(("initialized table\n"));

	// mark the ranges between usable physical memory unused
	phys_addr_t previousEnd = 0;
	for (uint32 i = 0; i < args->num_physical_memory_ranges; i++) {
		phys_addr_t base = args->physical_memory_range[i].start;
		phys_size_t size = args->physical_memory_range[i].size;
		if (base > previousEnd) {
			mark_page_range_in_use(previousEnd / B_PAGE_SIZE,
				(base - previousEnd) / B_PAGE_SIZE, false);
		}
		previousEnd = base + size;
	}

	// mark the allocated physical page ranges wired
	for (uint32 i = 0; i < args->num_physical_allocated_ranges; i++) {
		mark_page_range_in_use(
			args->physical_allocated_range[i].start / B_PAGE_SIZE,
			args->physical_allocated_range[i].size / B_PAGE_SIZE, true);
	}

	// prevent future allocations from the kernel args ranges
	args->num_physical_allocated_ranges = 0;

	// report initially available memory
	vm_unreserve_memory(vm_page_num_free_pages() * B_PAGE_SIZE);

	// The target of actually free pages. This must be at least the system
	// reserve, but should be a few more pages, so we don't have to extract
	// a cached page with each allocation.
	sFreePagesTarget = VM_PAGE_RESERVE_USER
		+ std::max((page_num_t)32, (sNumPages - sNonExistingPages) / 1024);

	// The target of free + cached and inactive pages. On low-memory machines
	// keep things tight. free + cached is the pool of immediately allocatable
	// pages. We want a few inactive pages, so when we're actually paging, we
	// have a reasonably large set of pages to work with.
	if (sUnreservedFreePages < (16 * 1024)) {
		sFreeOrCachedPagesTarget = sFreePagesTarget + 128;
		sInactivePagesTarget = sFreePagesTarget / 3;
	} else {
		sFreeOrCachedPagesTarget = 2 * sFreePagesTarget;
		sInactivePagesTarget = sFreePagesTarget / 2;
	}

	TRACE(("vm_page_init: exit\n"));

	return B_OK;
}


status_t
vm_page_init_post_area(kernel_args *args)
{
	void *dummy;

	dummy = sPages;
	create_area("page structures", &dummy, B_EXACT_ADDRESS,
		PAGE_ALIGN((sNumPages + kPageMarkerCount) * sizeof(vm_page)),
		B_ALREADY_WIRED, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);

	add_debugger_command("list_pages", &dump_page_list,
		"List physical pages");
	add_debugger_command("page_stats", &dump_page_stats,
		"Dump statistics about page usage");
	add_debugger_command_etc("page", &dump_page_long,
		"Dump page info",
		"[ \"-p\" | \"-v\" ] [ \"-m\" ] <address>\n"
		"Prints information for the physical page. If neither \"-p\" nor\n"
		"\"-v\" are given, the provided address is interpreted as address of\n"
		"the vm_page data structure for the page in question. If \"-p\" is\n"
		"given, the address is the physical address of the page. If \"-v\" is\n"
		"given, the address is interpreted as virtual address in the current\n"
		"thread's address space and for the page it is mapped to (if any)\n"
		"information are printed. If \"-m\" is specified, the command will\n"
		"search all known address spaces for mappings to that page and print\n"
		"them.\n", 0);
	add_debugger_command("page_queue", &dump_page_queue, "Dump page queue");
	add_debugger_command("find_page", &find_page,
		"Find out which queue a page is actually in");

#ifdef TRACK_PAGE_USAGE_STATS
	add_debugger_command_etc("page_usage", &dump_page_usage_stats,
		"Dumps statistics about page usage counts",
		"\n"
		"Dumps statistics about page usage counts.\n",
		B_KDEBUG_DONT_PARSE_ARGUMENTS);
#endif

#if VM_PAGE_ALLOCATION_TRACKING_AVAILABLE
	add_debugger_command_etc("page_allocations_per_caller",
		&dump_page_allocations_per_caller,
		"Dump current page allocations summed up per caller",
		"[ -d <caller> ] [ -r ]\n"
		"The current allocations will by summed up by caller (their count)\n"
		"printed in decreasing order by count.\n"
		"If \"-d\" is given, each allocation for caller <caller> is printed\n"
		"including the respective stack trace.\n"
		"If \"-r\" is given, the allocation infos are reset after gathering\n"
		"the information, so the next command invocation will only show the\n"
		"allocations made after the reset.\n", 0);
	add_debugger_command_etc("page_allocation_infos",
		&dump_page_allocation_infos,
		"Dump current page allocations",
		"[ --stacktrace ] [ -p <page number> ] [ --team <team ID> ] "
		"[ --thread <thread ID> ]\n"
		"The current allocations filtered by optional values will be printed.\n"
		"The optional \"-p\" page number filters for a specific page,\n"
		"with \"--team\" and \"--thread\" allocations by specific teams\n"
		"and/or threads can be filtered (these only work if a corresponding\n"
		"tracing entry is still available).\n"
		"If \"--stacktrace\" is given, then stack traces of the allocation\n"
		"callers are printed, where available\n", 0);
#endif

	return B_OK;
}


status_t
vm_page_init_post_thread(kernel_args *args)
{
	new (&sScrubberCondition) ConditionVariable;
	sClearPagesTarget = std::min((uint32)(vm_page_num_pages() / 64),
		kMaxClearPagesTarget);

	// create a kernel thread to clear out pages

	thread_id thread = spawn_kernel_thread(&page_scrubber, "page scrubber",
		B_LOWEST_ACTIVE_PRIORITY, NULL);
	resume_thread(thread);

	// start page writer
	sDefaultModifiedPageQueue.StartWriter("default");

	// start page daemon

	sPageDaemonCondition.Init("page daemon");

	thread = spawn_kernel_thread(&page_daemon, "page daemon",
		B_NORMAL_PRIORITY, NULL);
	resume_thread(thread);

	// the stocks of free pages can be used now
	atomic_add(&sPageStocksDisabled, -1);

	return B_OK;
}


status_t
vm_mark_page_inuse(page_num_t page)
{
	return vm_mark_page_range_inuse(page, 1);
}


status_t
vm_mark_page_range_inuse(page_num_t startPage, page_num_t length)
{
	return mark_page_range_in_use(startPage, length, false);
}


/*!	Unreserve pages previously reserved with vm_page_reserve_pages().
*/
void
vm_page_unreserve_pages(vm_page_reservation* reservation)
{
	uint32 count = reservation->count;
	reservation->count = 0;

	if (count == 0)
		return;

	TA(UnreservePages(count));

	unreserve_pages(count);
}


/*!	With this call, you can reserve a number of free pages in the system.
	They will only be handed out to someone who has actually reserved them.
	This call returns as soon as the number of requested pages has been
	reached.
	The caller must not hold any cache lock or the function might deadlock.
*/
void
vm_page_reserve_pages(vm_page_reservation* reservation, uint32 count,
	int priority)
{
	reservation->count = count;

	if (count == 0)
		return;

	TA(ReservePages(count));

	reserve_pages(count, priority, false);
}


bool
vm_page_try_reserve_free_pages(vm_page_reservation* reservation, uint32 count,
	int priority)
{
	if (count == 0) {
		reservation->count = 0;
		return true;
	}

	uint32 reserved = reserve_some_pages(count,
		kPageReserveForPriority[priority] + sFreePagesTarget);
	if (reserved < count) {
		if (reserved > 0)
			unreserve_pages(reserved);
		return false;
	}

	TA(ReservePages(count));
	reservation->count = count;
	return true;
}


bool
vm_page_try_reserve_pages(vm_page_reservation* reservation, uint32 count,
	int priority)
{
	if (count == 0) {
		reservation->count = count;
		return true;
	}

	uint32 remaining = reserve_pages(count, priority, true);
	if (remaining == 0) {
		TA(ReservePages(count));
		reservation->count = count;
		return true;
	}

	unreserve_pages(count - remaining);

	return false;
}


vm_page *
vm_page_allocate_page(vm_page_reservation* reservation, uint32 flags)
{
	uint32 pageState = flags & VM_PAGE_ALLOC_STATE;
	ASSERT(pageState != PAGE_STATE_FREE && pageState != PAGE_STATE_CLEAR);

	ASSERT(pageState != PAGE_STATE_MODIFIED);
		// as we can't determine which modified queue it belongs in

	ASSERT(reservation->count > 0);
	reservation->count--;

	VMPageQueue* queue;
	VMPageQueue* otherQueue;

	if ((flags & VM_PAGE_ALLOC_CLEAR) != 0) {
		queue = &sClearPageQueue;
		otherQueue = &sFreePageQueue;
	} else {
		queue = &sFreePageQueue;
		otherQueue = &sClearPageQueue;
	}

	bool stockPageWasClear = false;
	bool stockRefilled = false;
	vm_page* page = page_stock_allocate((flags & VM_PAGE_ALLOC_CLEAR) != 0,
		stockPageWasClear, stockRefilled);
	const bool fromStock = page != NULL;

	ReadLocker locker;
	if (page == NULL) {
		locker.SetTo(sFreePageQueuesLock, false);
		page = queue->RemoveHeadUnlocked();
	}
	if (page == NULL) {
		// if the primary queue was empty, grab the page from the
		// secondary queue
		page = otherQueue->RemoveHeadUnlocked();

		if (page == NULL) {
			// Unlikely, but possible: the page we have reserved has moved
			// between the queues after we checked the first queue, or it is
			// in another CPU's stock. Grab the write locker to make sure
			// this doesn't happen again.
			locker.Unlock();
			WriteLocker writeLocker(sFreePageQueuesLock);

			page = queue->RemoveHead();
			if (page == NULL)
				page = otherQueue->RemoveHead();
			if (page == NULL) {
				drain_page_stocks();
				page = queue->RemoveHead();
				if (page == NULL)
					page = otherQueue->RemoveHead();
			}

			if (page == NULL) {
				panic("Had reserved page, but there is none!");
				return NULL;
			}

			// downgrade to read lock
			locker.Lock();
		}
	}

	if (page->CacheRef() != NULL)
		panic("supposed to be free page %p has cache @! page %p; cache _cache", page, page);

	DEBUG_PAGE_ACCESS_START(page);

	uint8 oldPageState = page->State();
	if (fromStock) {
		oldPageState = stockPageWasClear ? PAGE_STATE_CLEAR : PAGE_STATE_FREE;
	}
	ASSERT(oldPageState == PAGE_STATE_FREE || oldPageState == PAGE_STATE_CLEAR);

	page->SetState(pageState);
	page->busy = (flags & VM_PAGE_ALLOC_BUSY) != 0;
	page->busy_io = false;
	page->accessed = false;
	page->modified = false;
	page->usage_count = 0;

	locker.Unlock();

	if (pageState < PAGE_STATE_FIRST_UNQUEUED)
		page_queue_for(page, pageState)->AppendUnlocked(page);

	// clear the page, if we had to take it from the free queue and a clear
	// page was requested
	if ((flags & VM_PAGE_ALLOC_CLEAR) != 0 && oldPageState != PAGE_STATE_CLEAR)
		clear_page(page);

	if (stockRefilled || !fromStock)
		wake_page_scrubber_if_needed();

#if VM_PAGE_ALLOCATION_TRACKING_AVAILABLE
	page->allocation_tracking_info.Init(
		TA(AllocatePage(page->PhysicalPageNumber())));
#else
	TA(AllocatePage(page->PhysicalPageNumber()));
#endif

	return page;
}


static void
allocate_page_run_cleanup(VMPageQueue::PageList& freePages,
	VMPageQueue::PageList& clearPages)
{
	// Page lists are sorted, so remove tails before prepending to the respective queue.

	while (vm_page* page = freePages.RemoveTail()) {
		page->busy = false;
		page->SetState(PAGE_STATE_FREE);
		DEBUG_PAGE_ACCESS_END(page);
		sFreePageQueue.PrependUnlocked(page);
	}

	while (vm_page* page = clearPages.RemoveTail()) {
		page->busy = false;
		page->SetState(PAGE_STATE_CLEAR);
		DEBUG_PAGE_ACCESS_END(page);
		sClearPageQueue.PrependUnlocked(page);
	}
}


/*!	Tries to allocate the a contiguous run of \a length pages starting at
	index \a start.

	The caller must have write-locked the free/clear page queues. The function
	will unlock regardless of whether it succeeds or fails.

	If the function fails, it cleans up after itself, i.e. it will free all
	pages it managed to allocate.

	\param start The start index (into \c sPages) of the run.
	\param length The number of pages to allocate.
	\param flags Page allocation flags. Encodes the state the function shall
		set the allocated pages to, whether the pages shall be marked busy
		(VM_PAGE_ALLOC_BUSY), and whether the pages shall be cleared
		(VM_PAGE_ALLOC_CLEAR).
	\param freeClearQueueLocker Locked WriteLocker for the free/clear page
		queues in locked state. Will be unlocked by the function.
	\return The index of the first page that could not be allocated. \a length
		is returned when the function was successful.
*/
static page_num_t
allocate_page_run(page_num_t start, page_num_t length, uint32 flags,
	WriteLocker& freeClearQueueLocker)
{
	uint32 pageState = flags & VM_PAGE_ALLOC_STATE;
	ASSERT(pageState != PAGE_STATE_FREE);
	ASSERT(pageState != PAGE_STATE_CLEAR);
	ASSERT(start + length <= sNumPages);

	// Pull the free/clear pages out of their respective queues. Cached pages
	// are allocated later.
	page_num_t cachedPages = 0;
	VMPageQueue::PageList freePages;
	VMPageQueue::PageList clearPages;
	page_num_t i = 0;
	for (; i < length; i++) {
		bool pageAllocated = true;
		bool noPage = false;
		vm_page& page = sPages[start + i];
		switch (page.State()) {
			case PAGE_STATE_CLEAR:
				DEBUG_PAGE_ACCESS_START(&page);
				sClearPageQueue.Remove(&page);
				clearPages.Add(&page);
				break;
			case PAGE_STATE_FREE:
				DEBUG_PAGE_ACCESS_START(&page);
				sFreePageQueue.Remove(&page);
				freePages.Add(&page);
				break;
			case PAGE_STATE_CACHED:
				// We allocate cached pages later.
				cachedPages++;
				pageAllocated = false;
				break;

			default:
				// Probably a page was cached when our caller checked. Now it's
				// gone and we have to abort.
				noPage = true;
				break;
		}

		if (noPage)
			break;

		if (pageAllocated) {
			page.SetState(flags & VM_PAGE_ALLOC_STATE);
			page.busy = (flags & VM_PAGE_ALLOC_BUSY) != 0;
			page.busy_io = false;
			page.accessed = false;
			page.modified = false;
			page.usage_count = 0;
		}
	}

	if (i < length) {
		// failed to allocate a page -- free all that we've got
		allocate_page_run_cleanup(freePages, clearPages);
		return i;
	}

	freeClearQueueLocker.Unlock();

	if (cachedPages > 0) {
		// allocate the pages that weren't free but cached
		page_num_t freedCachedPages = 0;
		page_num_t nextIndex = start;
		vm_page* freePage = freePages.Head();
		vm_page* clearPage = clearPages.Head();
		while (cachedPages > 0) {
			// skip, if we've already got the page
			if (freePage != NULL && size_t(freePage - sPages) == nextIndex) {
				freePage = freePages.GetNext(freePage);
				nextIndex++;
				continue;
			}
			if (clearPage != NULL && size_t(clearPage - sPages) == nextIndex) {
				clearPage = clearPages.GetNext(clearPage);
				nextIndex++;
				continue;
			}

			// free the page, if it is still cached
			vm_page& page = sPages[nextIndex];
			if (!free_cached_page(&page, false)) {
				// TODO: if the page turns out to have been freed already,
				// there would be no need to fail
				break;
			}

			page.SetState(flags & VM_PAGE_ALLOC_STATE);
			page.busy = (flags & VM_PAGE_ALLOC_BUSY) != 0;
			page.busy_io = false;
			page.accessed = false;
			page.modified = false;
			page.usage_count = 0;

			freePages.InsertBefore(freePage, &page);
			freedCachedPages++;
			cachedPages--;
			nextIndex++;
		}

		// If we have freed cached pages, we need to balance things.
		if (freedCachedPages > 0)
			unreserve_pages(freedCachedPages);

		if ((nextIndex - start) < length) {
			// failed to allocate all cached pages -- free all that we've got
			freeClearQueueLocker.Lock();
			allocate_page_run_cleanup(freePages, clearPages);
			freeClearQueueLocker.Unlock();

			return nextIndex - start;
		}
	}

	// clear pages, if requested
	if ((flags & VM_PAGE_ALLOC_CLEAR) != 0) {
		for (VMPageQueue::PageList::Iterator it = freePages.GetIterator();
				vm_page* page = it.Next();) {
			clear_page(page);
		}
	}

	// add pages to target queue
	if (pageState < PAGE_STATE_FIRST_UNQUEUED) {
		// (which has several parts, and the pages next to each other go to
		// the same one)
		freePages.TakeFrom(&clearPages);
		VMPageQueue::PageList pages;
		uint32 count = 0;
		while (vm_page* page = freePages.RemoveHead()) {
			pages.Add(page);
			count++;
			VMPageQueue* queue = page_queue_for(page, pageState);
			vm_page* next = freePages.Head();
			if (next == NULL || page_queue_for(next, pageState) != queue) {
				queue->AppendUnlocked(pages, count);
				count = 0;
			}
		}
	}

#if VM_PAGE_ALLOCATION_TRACKING_AVAILABLE
	AbstractTraceEntryWithStackTrace* traceEntry
		= TA(AllocatePageRun(start, length));

	for (page_num_t i = start; i < start + length; i++)
		sPages[i].allocation_tracking_info.Init(traceEntry);
#else
	TA(AllocatePageRun(start, length));
#endif

	return length;
}


// Page faults that want a large page (fault_map_large_page()) look for an
// aligned, free run each time. The search goes on where the last one ended,
// instead of past all the memory in use since the first page, and after one
// that found nothing the next faults do without for a while. Protected by
// sPageRunSearchLock.
static page_num_t sLargePageSearchStart = 0;
static bigtime_t sLargePageRetryTime = 0;
static const bigtime_t kLargePageRetryDelay = 500000;


/*! Allocate a physically contiguous range of pages.

	\param flags Page allocation flags. Encodes the state the function shall
		set the allocated pages to, whether the pages shall be marked busy
		(VM_PAGE_ALLOC_BUSY), and whether the pages shall be cleared
		(VM_PAGE_ALLOC_CLEAR).
	\param length The number of contiguous pages to allocate.
	\param restrictions Restrictions to the physical addresses of the page run
		to allocate, including \c low_address, the first acceptable physical
		address where the page run may start, \c high_address, the last
		acceptable physical address where the page run may end (i.e. it must
		hold \code runStartAddress + length <= high_address \endcode),
		\c alignment, the alignment of the page run start address, and
		\c boundary, multiples of which the page run must not cross.
		Values set to \c 0 are ignored.
	\param priority The page reservation priority (as passed to
		vm_page_reserve_pages()).
	\return The first page of the allocated page run on success; \c NULL
		when the allocation failed.
*/
vm_page*
vm_page_allocate_page_run(uint32 flags, page_num_t length,
	const physical_address_restrictions* restrictions, int priority)
{
	// compute start and end page index
	page_num_t requestedStart
		= std::max(restrictions->low_address / B_PAGE_SIZE, sPhysicalPageOffset)
			- sPhysicalPageOffset;
	page_num_t start = requestedStart;
	page_num_t end;
	if (restrictions->high_address > 0) {
		end = std::max(restrictions->high_address / B_PAGE_SIZE,
				sPhysicalPageOffset)
			- sPhysicalPageOffset;
		end = std::min(end, sNumPages);
	} else
		end = sNumPages;

	// compute alignment mask
	page_num_t alignmentMask
		= std::max(restrictions->alignment / B_PAGE_SIZE, (phys_addr_t)1) - 1;
	ASSERT(((alignmentMask + 1) & alignmentMask) == 0);
		// alignment must be a power of 2

	// compute the boundary mask
	uint32 boundaryMask = 0;
	if (restrictions->boundary != 0) {
		page_num_t boundary = restrictions->boundary / B_PAGE_SIZE;
		// boundary must be a power of two and not less than alignment and
		// length
		ASSERT(((boundary - 1) & boundary) == 0);
		ASSERT(boundary >= alignmentMask + 1);
		ASSERT(boundary >= length);

		boundaryMask = -boundary;
	}

	vm_page_reservation reservation;
	const bool dontWait = (flags & VM_PAGE_ALLOC_DONT_WAIT) != 0;
	if (dontWait) {
		if (!vm_page_try_reserve_pages(&reservation, length, priority))
			return NULL;
	} else
		vm_page_reserve_pages(&reservation, length, priority);

	MutexLocker searchLocker(sPageRunSearchLock);

	const bool largePage = dontWait && length > 1
		&& restrictions->alignment == (phys_addr_t)length * B_PAGE_SIZE
		&& restrictions->boundary == 0 && restrictions->low_address == 0
		&& restrictions->high_address == 0;
	bool wrapAround = false;
	if (largePage) {
		if (system_time() < sLargePageRetryTime) {
			searchLocker.Unlock();
			vm_page_unreserve_pages(&reservation);
			return NULL;
		}
		if (sLargePageSearchStart > start && sLargePageSearchStart < end) {
			start = sLargePageSearchStart;
			wrapAround = true;
		}
	}

	WriteLocker freeClearQueueLocker(sFreePageQueuesLock);

	// every free page must be in the queues while we look for a run
	disable_page_stocks();
	struct StocksEnabler {
		~StocksEnabler() { enable_page_stocks(); }
	} stocksEnabler;

	// First we try to get a run with free pages only. If that fails, we also
	// consider cached pages. If there are only few free pages and many cached
	// ones, the odds are that we won't find enough contiguous ones, so we skip
	// the first iteration in this case.
	int32 freePages = sUnreservedFreePages;
	bool useCached = (freePages <= 0) || ((page_num_t)freePages <= (length * 2));
	if (dontWait) {
		// taking cached pages from their caches could wait for those
		useCached = false;
	}

	page_num_t searched = 0;
		// pages looked at since the queues were locked
	for (;;) {
		if (searched >= kPageRunSearchStep) {
			// Let the threads waiting for the queues have them (the lock
			// goes to them), then go on where we were: what we looked at is
			// a hint only, a run is checked again and taken in one go below.
			// The stocks work meanwhile, so that the others' allocations do
			// not each need the lock; they are emptied again before we look
			// further.
			enable_page_stocks();
			freeClearQueueLocker.Unlock();
			freeClearQueueLocker.Lock();
			disable_page_stocks();
			searched = 0;
		}

		if (alignmentMask != 0 || boundaryMask != 0) {
			page_num_t offsetStart = start + sPhysicalPageOffset;

			// enforce alignment
			if ((offsetStart & alignmentMask) != 0)
				offsetStart = (offsetStart + alignmentMask) & ~alignmentMask;

			// enforce boundary
			if (boundaryMask != 0 && ((offsetStart ^ (offsetStart
					+ length - 1)) & boundaryMask) != 0) {
				offsetStart = (offsetStart + length - 1) & boundaryMask;
			}

			start = offsetStart - sPhysicalPageOffset;
		}

		if (start + length > end) {
			if (wrapAround) {
				// the part before the one we began with
				wrapAround = false;
				end = std::min(end, sLargePageSearchStart + length);
				start = requestedStart;
				continue;
			}

			if (!useCached && !dontWait) {
				// The first iteration with free pages only was unsuccessful.
				// Try again also considering cached pages.
				useCached = true;
				start = requestedStart;
				continue;
			}

			if (!dontWait) {
				dprintf("vm_page_allocate_page_run(): Failed to allocate run of "
					"length %" B_PRIuPHYSADDR " (%" B_PRIuPHYSADDR " %"
					B_PRIuPHYSADDR ") in second iteration (align: %"
					B_PRIuPHYSADDR " boundary: %" B_PRIuPHYSADDR ")!\n", length,
					requestedStart, end, restrictions->alignment,
					restrictions->boundary);
			}

			if (largePage)
				sLargePageRetryTime = system_time() + kLargePageRetryDelay;

			freeClearQueueLocker.Unlock();
			vm_page_unreserve_pages(&reservation);
			return NULL;
		}

		bool foundRun = true;
		page_num_t i;
		for (i = 0; i < length; i++) {
			uint32 pageState = sPages[start + i].State();
			if (pageState != PAGE_STATE_FREE
				&& pageState != PAGE_STATE_CLEAR
				&& (pageState != PAGE_STATE_CACHED || !useCached)) {
				foundRun = false;
				break;
			}
		}

		if (foundRun) {
			if (largePage)
				sLargePageSearchStart = start + length;
			searchLocker.Unlock();
			i = allocate_page_run(start, length, flags, freeClearQueueLocker);
			if (i == length) {
				reservation.count = 0;
				return &sPages[start];
			}

			// apparently a cached page couldn't be allocated -- skip it and
			// continue (the search's lock first)
			freeClearQueueLocker.Unlock();
			searchLocker.Lock();
			freeClearQueueLocker.Lock();
			searched = 0;
		}

		searched += i + 1;
		start += i + 1;
	}
}


vm_page *
vm_page_at_index(int32 index)
{
	return &sPages[index];
}


vm_page *
vm_lookup_page(page_num_t pageNumber)
{
	if (pageNumber < sPhysicalPageOffset)
		return NULL;

	pageNumber -= sPhysicalPageOffset;
	if (pageNumber >= sNumPages)
		return NULL;

	return &sPages[pageNumber];
}


bool
vm_page_is_dummy(struct vm_page *page)
{
	return page < sPages || page >= sPages + sNumPages;
}


page_num_t
vm_page_physical_page_number(const struct vm_page *page)
{
	return page->PhysicalPageNumber();
}


/*!	Free the page that belonged to a certain cache.
	You can use vm_page_set_state() manually if you prefer, but only
	if the page does not equal PAGE_STATE_MODIFIED.

	\param cache The cache the page was previously owned by or NULL. The page
		must have been removed from its cache before calling this method in
		either case.
	\param page The page to free.
	\param reservation If not NULL, the page count of the reservation will be
		incremented, thus allowing to allocate another page for the freed one at
		a later time.
*/
void
vm_page_free_etc(VMCache* cache, vm_page* page,
	vm_page_reservation* reservation)
{
	PAGE_ASSERT(page, page->State() != PAGE_STATE_FREE
		&& page->State() != PAGE_STATE_CLEAR);

	PAGE_ASSERT(page, page->State() != PAGE_STATE_MODIFIED);
		// as we can't determine which modified queue it's in

	free_page(page, false);
	if (reservation == NULL)
		unreserve_pages(1);
	else
		reservation->count++;
}


void
vm_page_set_state(vm_page *page, int pageState)
{
	PAGE_ASSERT(page, page->State() != PAGE_STATE_FREE
		&& page->State() != PAGE_STATE_CLEAR);

	set_page_state(page, pageState);
}


/*!	Moves a page to either the tail of the head of its current queue,
	depending on \a tail.
	The page must have a cache and the cache must be locked!
*/
void
vm_page_requeue(struct vm_page *page, bool tail, VMPageQueue** _queue)
{
	PAGE_ASSERT(page, page->Cache() != NULL);
	page->Cache()->AssertLocked();
	DEBUG_PAGE_ACCESS_CHECK(page);

	if (page->State() == PAGE_STATE_FREE || page->State() == PAGE_STATE_CLEAR) {
		panic("vm_page_requeue() called for free/clear page %p", page);
		return;
	}

	VMPageQueue *queue = page_queue_for(page, page->State());
	if (_queue != NULL)
		*_queue = queue;
	if (queue == NULL)
		return;

	queue->RequeueUnlocked(page, tail);
}


/*!	Remembers that a page of the file cache has been read, for a page that is
	not mapped: free_cached_pages() keeps it for another round of the queue
	then. This doesn't lock the queue, which all processors reading cached
	files share.
	The page's cache must be locked.
*/
void
vm_page_mark_cached_page_used(struct vm_page *page)
{
	PAGE_ASSERT(page, page->Cache() != NULL);
	page->Cache()->AssertLocked();

	// (a modified page is a cached one once it has been written back)
	if (!page->accessed && (page->State() == PAGE_STATE_CACHED
			|| page->State() == PAGE_STATE_MODIFIED)) {
		page->accessed = true;
	}
}


page_num_t
vm_page_num_pages(void)
{
	return sNumPages - sNonExistingPages;
}


page_num_t
vm_page_num_free_pages(void)
{
	int32 count = sUnreservedFreePages + sCachedPageQueue.Count();
	return count > 0 ? count : 0;
}


page_num_t
vm_page_num_unused_pages(void)
{
	int32 count = sUnreservedFreePages;
	return count > 0 ? count : 0;
}


void
vm_page_get_stats(system_info *info)
{
	// Note: there's no locking protecting any of the queues or counters here,
	// so we run the risk of getting bogus values when evaluating them
	// throughout this function. As these stats are for informational purposes
	// only, it is not really worth introducing such locking. Therefore we just
	// ensure that we don't under- or overflow any of the values.

	// The pages used for the block cache buffers. Those should not be counted
	// as used but as cached pages.
	// TODO: We should subtract the blocks that are in use ATM, since those
	// can't really be freed in a low memory situation.
	page_num_t blockCachePages = block_cache_used_memory() / B_PAGE_SIZE;
	info->block_cache_pages = blockCachePages;

	// Non-temporary modified pages are special as they represent pages that
	// can be written back, so they could be freed if necessary, for us
	// basically making them into cached pages with a higher overhead. The
	// modified queue count is therefore split into temporary and non-temporary
	// counts that are then added to the corresponding number.
	page_num_t modifiedNonTemporaryPages
		= (ModifiedPageQueue::GlobalModifiedCount() - sModifiedTemporaryPages);

	info->max_pages = vm_page_num_pages();
	info->cached_pages = sCachedPageQueue.Count() + modifiedNonTemporaryPages
		+ blockCachePages;

	// max_pages is composed of:
	//	active + inactive + unused + wired + modified + cached + free + clear
	// So taking out the cached (including modified non-temporary), free and
	// clear ones leaves us with all used pages.
	uint32 subtractPages = info->cached_pages + sFreePageQueue.Count()
		+ sClearPageQueue.Count() + page_stocks_count();
	info->used_pages = subtractPages > info->max_pages
		? 0 : info->max_pages - subtractPages;

	if (info->used_pages + info->cached_pages > info->max_pages) {
		// Something was shuffled around while we were summing up the counts.
		// Make the values sane, preferring the worse case of more used pages.
		info->cached_pages = info->max_pages - info->used_pages;
	}

	// Report physical memory available to applications, including reclaimable
	// caches. The VM's commitment limit can include swap and need not change
	// at all when an anonymous page becomes resident.
	info->free_memory = (info->max_pages - info->used_pages) * B_PAGE_SIZE;
	info->page_faults = vm_num_page_faults();
	info->ignored_pages = sIgnoredPages;

	// TODO: We don't consider pages used for page directories/tables yet.
}


/*!	Returns the greatest address within the last page of accessible physical
	memory.
	The value is inclusive, i.e. in case of a 32 bit phys_addr_t 0xffffffff
	means the that the last page ends at exactly 4 GB.
*/
phys_addr_t
vm_page_max_address()
{
	return ((phys_addr_t)sPhysicalPageOffset + sNumPages) * B_PAGE_SIZE - 1;
}


/*!	Returns the address of the first page of physical memory. Above 4 GB on
	machines that have their memory there (Apple Silicon): a restriction to
	32 bit physical addresses cannot be met at all then.
*/
phys_addr_t
vm_page_min_address()
{
	return (phys_addr_t)sPhysicalPageOffset * B_PAGE_SIZE;
}


RANGE_MARKER_FUNCTION_END(vm_page)
