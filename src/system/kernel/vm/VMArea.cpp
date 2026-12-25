/*
 * Copyright 2009-2010, Ingo Weinhold, ingo_weinhold@gmx.de.
 * Copyright 2002-2009, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 *
 * Copyright 2001-2002, Travis Geiselbrecht. All rights reserved.
 * Distributed under the terms of the NewOS License.
 */


#include <vm/VMArea.h>

#include <new>

#include <heap.h>
#include <util/AutoLock.h>
#include <vm/VMAddressSpace.h>


VMAreas::Table VMAreas::sTables[kTableCount];
static area_id sNextAreaID = 1;


// #pragma mark - VMArea

VMArea::VMArea(VMAddressSpace* addressSpace, uint32 wiring, uint32 protection)
	:
	protection(protection),
	protection_max(0),
	wiring(wiring),
	memory_type(0),
	cache(NULL),
	cache_offset(0),
	cache_type(0),
	page_protections(NULL),
	address_space(addressSpace)
{
	new (&mappings) VMAreaMappings;
	address_space->Get();
}


VMArea::~VMArea()
{
	free_etc(page_protections, address_space == VMAddressSpace::Kernel()
		? HEAP_DONT_WAIT_FOR_MEMORY | HEAP_DONT_LOCK_KERNEL_SPACE : 0);
	address_space->Put();
}


status_t
VMArea::Init(const char* name, uint32 allocationFlags)
{
	// copy the name
	strlcpy(this->name, name, B_OS_NAME_LENGTH);

	id = atomic_add(&sNextAreaID, 1);
	return B_OK;
}


/*!	Returns whether any part of the given address range intersects with a wired
	range of this area.
	The area's top cache must be locked.
*/
bool
VMArea::IsWired(addr_t base, size_t size) const
{
	for (VMAreaWiredRangeList::ConstIterator it = fWiredRanges.GetIterator();
			VMAreaWiredRange* range = it.Next();) {
		if (range->IntersectsWith(base, size))
			return true;
	}

	return false;
}


/*!	Adds the given wired range to this area.
	The area's top cache must be locked.
*/
void
VMArea::Wire(VMAreaWiredRange* range)
{
	ASSERT(range->area == NULL);

	range->area = this;
	fWiredRanges.Add(range);
}


/*!	Hands the wired ranges at or above \a base over to \a target, which
	took that part of this area over (cut_area() splitting it). The ranges'
	waiters go with them.
	The top caches of both areas must be locked.
*/
void
VMArea::TransferWiredRanges(VMArea* target, addr_t base)
{
	VMAreaWiredRangeList kept;
	while (VMAreaWiredRange* range = fWiredRanges.RemoveHead()) {
		if (range->base >= base) {
			range->area = target;
			target->fWiredRanges.Add(range);
		} else
			kept.Add(range);
	}
	while (VMAreaWiredRange* range = kept.RemoveHead())
		fWiredRanges.Add(range);
}


/*!	Removes the given wired range from this area.
	Must balance a previous Wire() call.
	The area's top cache must be locked.
*/
void
VMArea::Unwire(VMAreaWiredRange* range)
{
	ASSERT(range->area == this);

	// remove the range
	range->area = NULL;
	fWiredRanges.Remove(range);

	// wake up waiters
	for (VMAreaUnwiredWaiterList::Iterator it = range->waiters.GetIterator();
			VMAreaUnwiredWaiter* waiter = it.Next();) {
		waiter->condition.NotifyAll();
	}

	range->waiters.MakeEmpty();
}


/*!	Removes a wired range from this area.

	Must balance a previous Wire() call. The first implicit range with matching
	\a base, \a size, and \a writable attributes is removed and returned. It's
	waiters are woken up as well. A range that lock_memory_etc() is still
	wiring is skipped: it belongs to another thread's lock_memory_etc() of the
	same range, which still uses it. The caller's own range is complete.
	The area's top cache must be locked.
*/
VMAreaWiredRange*
VMArea::Unwire(addr_t base, size_t size, bool writable)
{
	for (VMAreaWiredRangeList::ConstIterator it = fWiredRanges.GetIterator();
			VMAreaWiredRange* range = it.Next();) {
		if (range->implicit && !range->wiringInProgress && range->base == base
				&& range->size == size && range->writable == writable) {
			Unwire(range);
			return range;
		}
	}

	panic("VMArea::Unwire(%#" B_PRIxADDR ", %#" B_PRIxADDR ", %d): no such "
		"range", base, size, writable);
	return NULL;
}


/*!	If the area has any wired range, the given waiter is added to the range and
	prepared for waiting.

	\return \c true, if the waiter has been added, \c false otherwise.
*/
bool
VMArea::AddWaiterIfWired(VMAreaUnwiredWaiter* waiter)
{
	VMAreaWiredRange* range = fWiredRanges.Head();
	if (range == NULL)
		return false;

	waiter->area = this;
	waiter->base = fBase;
	waiter->size = fSize;
	waiter->condition.Init(this, "area unwired");
	waiter->condition.Add(&waiter->waitEntry);

	range->waiters.Add(waiter);

	return true;
}


/*!	If the given address range intersect with a wired range of this area, the
	given waiter is added to the range and prepared for waiting.

	\param waiter The waiter structure that will be added to the wired range
		that intersects with the given address range.
	\param base The base of the address range to check.
	\param size The size of the address range to check.
	\param flags
		- \c IGNORE_WRITE_WIRED_RANGES: Ignore ranges wired for writing.
	\return \c true, if the waiter has been added, \c false otherwise.
*/
bool
VMArea::AddWaiterIfWired(VMAreaUnwiredWaiter* waiter, addr_t base, size_t size,
	uint32 flags)
{
	for (VMAreaWiredRangeList::ConstIterator it = fWiredRanges.GetIterator();
			VMAreaWiredRange* range = it.Next();) {
		if ((flags & IGNORE_WRITE_WIRED_RANGES) != 0 && range->writable)
			continue;

		if (range->IntersectsWith(base, size)) {
			waiter->area = this;
			waiter->base = base;
			waiter->size = size;
			waiter->condition.Init(this, "area unwired");
			waiter->condition.Add(&waiter->waitEntry);

			range->waiters.Add(waiter);

			return true;
		}
	}

	return false;
}


// #pragma mark - VMAreas


/*static*/ status_t
VMAreas::Init()
{
	for (uint32 i = 0; i < kTableCount; i++) {
		rw_lock_init(&sTables[i].lock, "areas tree");
		new(&sTables[i].tree) VMAreasTree;
	}
	return B_OK;
}


/*static*/ VMArea*
VMAreas::Lookup(area_id id)
{
	ReadLock(id);
	VMArea* area = LookupLocked(id);
	ReadUnlock(id);
	return area;
}


/*static*/ area_id
VMAreas::Find(const char* name)
{
	// Of several areas with the name, the one with the lowest ID (which most
	// often is the oldest one).
	area_id id = B_NAME_NOT_FOUND;

	// TODO: Iterating through all tables can be very slow! Use a second hash
	// table!

	for (uint32 i = 0; i < kTableCount; i++) {
		ReadLocker locker(sTables[i].lock);
		for (VMAreasTree::Iterator it = sTables[i].tree.GetIterator();
				VMArea* area = it.Next();) {
			if (id >= 0 && area->id > id)
				break;
			if (strcmp(area->name, name) == 0) {
				id = area->id;
				break;
			}
		}
	}

	return id;
}


/*static*/ status_t
VMAreas::Insert(VMArea* area)
{
	Table& table = _TableFor(area->id);
	WriteLocker locker(table.lock);
	return table.tree.Insert(area);
}


/*static*/ void
VMAreas::Remove(VMArea* area)
{
	Table& table = _TableFor(area->id);
	WriteLocker locker(table.lock);
	table.tree.Remove(area);
}


/*!	For debugger commands: returns the area with the next higher ID, the first
	one for \c NULL. Doesn't lock anything.
*/
/*static*/ VMArea*
VMAreas::DebugNext(VMArea* area)
{
	const area_id id = area != NULL ? area->id + 1 : 0;

	VMArea* next = NULL;
	for (uint32 i = 0; i < kTableCount; i++) {
		VMArea* candidate = sTables[i].tree.FindClosest(id, false);
		if (candidate != NULL && (next == NULL || candidate->id < next->id))
			next = candidate;
	}

	return next;
}
