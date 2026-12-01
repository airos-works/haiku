/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The registers and the format of the tables follow OpenBSD's apldart(4)
 * (ISC) and m1n1 (src/dart.c; MIT).
 */


#include "apple_dart.h"

#include <stdlib.h>
#include <string.h>

#include <new>

#include <KernelExport.h>

#include <util/AutoLock.h>
#include <vm/vm.h>

extern "C" {
#include <libfdt.h>
}

#include "apple_soc.h"


#define TRACE_ALWAYS(x...)	dprintf("apple dart: " x)

extern void* gFDT;


// registers ("t8020" type)
#define DART_PARAMS2				0x0004
#define  DART_PARAMS2_BYPASS_SUPPORT (1 << 0)
#define DART_TLB_COMMAND			0x0020
#define  DART_TLB_COMMAND_FLUSH		(1 << 20)
#define  DART_TLB_COMMAND_BUSY		(1 << 2)
#define DART_TLB_STREAMS			0x0034
#define DART_ERROR					0x0040
#define  DART_ERROR_FLAG			(1u << 31)
#define  DART_ERROR_STREAM(value)	(((value) >> 24) & 0xf)
#define  DART_ERROR_READ_FAULT		(1 << 4)
#define  DART_ERROR_WRITE_FAULT		(1 << 3)
#define  DART_ERROR_NO_PTE			(1 << 2)
#define  DART_ERROR_NO_L2			(1 << 1)
#define  DART_ERROR_NO_TTBR			(1 << 0)
#define DART_ERROR_ADDRESS_LOW		0x0050
#define DART_ERROR_ADDRESS_HIGH		0x0054
#define DART_CONFIG					0x0060
#define  DART_CONFIG_LOCK			(1 << 15)
#define DART_STREAM_ENABLE			0x00fc
#define DART_TCR(stream)			(0x0100 + 4 * (stream))
#define  DART_TCR_TRANSLATE_ENABLE	(1 << 7)
#define DART_TTBR(stream, index)	(0x0200 + 16 * (stream) + 4 * (index))
#define  DART_TTBR_VALID			(1u << 31)
#define  DART_TTBR_SHIFT			12
#define DART_TTBR_COUNT				4
#define DART_STREAM_COUNT			16
#define DART_REGISTER_SIZE			0x4000

// A table is one page of 2048 entries. A first level entry points to a
// second level table, which maps 32 MiB; one first level table reaches far
// beyond the 32 bits of a device address, so one TTBR is all that is used.
#define DART_PAGE_SHIFT				14
#define DART_TABLE_ENTRIES			(APPLE_DART_PAGE_SIZE / 8)
#define DART_L1_INDEX(address)		((address) >> 25)
#define DART_L2_INDEX(address) \
	(((address) >> DART_PAGE_SHIFT) & (DART_TABLE_ENTRIES - 1))
#define DART_L1_TABLE				0x3
// a second level entry: the page, valid, and which part of the page may be
// accessed, from and to in units of four bytes (here: all of it)
#define DART_L2_VALID				(1 << 0)
#define DART_L2_WHOLE_PAGE			(0xfffULL << 40)

// what Map() hands out: 1 GiB from 64 MiB on
#define DART_WINDOW_BASE			0x04000000ULL
#define DART_WINDOW_PAGES			65536
#define DART_WINDOW_TABLES			(DART_WINDOW_PAGES / DART_TABLE_ENTRIES)
#define DART_FIRST_TABLE			DART_L1_INDEX(DART_WINDOW_BASE)
// a mapping of up to this many pages starts at a multiple of its size
// (rounded up to a power of two), whatever alignment its owner needs
#define DART_MAX_ALIGNED_PAGES		256

#define DART_MAX_LOGGED_FAULTS		32


struct AppleDart::Stream {
	Table	l1;
	Table	l2[DART_WINDOW_TABLES];
	uint32	used[DART_WINDOW_PAGES / 32];
	uint32	usedPages;
	uint32	next;
};


AppleDart::AppleDart()
	:
	fBase(0),
	fArea(-1),
	fRegisters(NULL),
	fVector(0),
	fHandlerInstalled(false),
	fFaults(0)
{
	mutex_init(&fLock, "apple dart");
	memset(fStreams, 0, sizeof(fStreams));
}


AppleDart::~AppleDart()
{
	// Streams stay as they are: the devices behind them may still run, and
	// the tables they walk must not go away under them.
	if (fHandlerInstalled)
		remove_io_interrupt_handler(fVector, &_HandleFault, this);
	if (fArea >= 0)
		delete_area(fArea);
	mutex_destroy(&fLock);
}


status_t
AppleDart::Init(int node)
{
	if (gFDT == NULL || node < 0)
		return B_BAD_VALUE;
	size_t size;
	if (!apple_fdt_node_reg(node, 0, &fBase, &size)
		|| size < DART_REGISTER_SIZE) {
		return B_BAD_DATA;
	}
	// the later kinds have other registers and another entry format
	if (fdt_node_check_compatible(gFDT, node, "apple,t8103-dart") != 0) {
		TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": unsupported type of DART\n", fBase);
		return B_NOT_SUPPORTED;
	}

	status_t status = apple_pmgr_power_on(node, "dart");
	if (status != B_OK)
		return status;

	void* mapped;
	fArea = map_physical_memory("apple dart", fBase, DART_REGISTER_SIZE,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&mapped);
	if (fArea < 0)
		return fArea;
	fRegisters = (volatile uint32*)mapped;

	bool locked = (_Read(DART_CONFIG) & DART_CONFIG_LOCK) != 0;
	bool translating = false;
	for (uint32 stream = 0; stream < DART_STREAM_COUNT; stream++) {
		if ((_Read(DART_TCR(stream)) & DART_TCR_TRANSLATE_ENABLE) == 0)
			continue;
		for (uint32 i = 0; i < DART_TTBR_COUNT; i++) {
			if ((_Read(DART_TTBR(stream, i)) & DART_TTBR_VALID) != 0)
				translating = true;
		}
	}
	TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": t8020, 16 streams, 16 KiB pages, %s"
		"bypass%s%s\n", fBase,
		(_Read(DART_PARAMS2) & DART_PARAMS2_BYPASS_SUPPORT) != 0 ? "" : "no ",
		locked ? ", locked" : "", translating ? ", translating" : "");
	if (locked || translating)
		return B_BUSY;

	// nothing translates, no tables, nothing remembered
	for (uint32 stream = 0; stream < DART_STREAM_COUNT; stream++)
		_Write(DART_TCR(stream), 0);
	for (uint32 stream = 0; stream < DART_STREAM_COUNT; stream++) {
		for (uint32 i = 0; i < DART_TTBR_COUNT; i++)
			_Write(DART_TTBR(stream, i), 0);
	}
	_Write(DART_TLB_STREAMS, (1u << DART_STREAM_COUNT) - 1);
	_Write(DART_TLB_COMMAND, DART_TLB_COMMAND_FLUSH);
	while ((_Read(DART_TLB_COMMAND) & DART_TLB_COMMAND_BUSY) != 0)
		spin(1);
	_Write(DART_ERROR, _Read(DART_ERROR));

	// "interrupts": <type number flags> of the interrupt controller, whose
	// input n is vector 32 + n
	int length;
	const fdt32_t* interrupts = (const fdt32_t*)fdt_getprop(gFDT, node,
		"interrupts", &length);
	if (interrupts != NULL && length >= 12 && fdt32_to_cpu(interrupts[0]) == 0) {
		fVector = 32 + fdt32_to_cpu(interrupts[1]);
		status = install_io_interrupt_handler(fVector, &_HandleFault, this, 0);
		fHandlerInstalled = status == B_OK;
	}
	if (!fHandlerInstalled) {
		TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": no interrupt: faults will not be "
			"reported\n", fBase);
	}
	return B_OK;
}


int32
AppleDart::_HandleFault(void* data)
{
	AppleDart* dart = (AppleDart*)data;
	uint32 error = dart->_Read(DART_ERROR);
	if ((error & DART_ERROR_FLAG) == 0)
		return B_UNHANDLED_INTERRUPT;
	uint64 address = (uint64)dart->_Read(DART_ERROR_ADDRESS_HIGH) << 32
		| dart->_Read(DART_ERROR_ADDRESS_LOW);
	dart->_Write(DART_ERROR, error);

	// A device that goes wrong can do so many times a second.
	int32 count = atomic_add(&dart->fFaults, 1);
	if (count < DART_MAX_LOGGED_FAULTS) {
		dprintf("apple dart: %#" B_PRIxPHYSADDR ": FAULT of stream %" B_PRIu32
			" at device address %#" B_PRIx64 "%s%s%s%s%s (error %#" B_PRIx32
			")%s\n", dart->fBase, DART_ERROR_STREAM(error), address,
			(error & DART_ERROR_READ_FAULT) != 0 ? ", read" : "",
			(error & DART_ERROR_WRITE_FAULT) != 0 ? ", write" : "",
			(error & DART_ERROR_NO_PTE) != 0 ? ", page not mapped" : "",
			(error & DART_ERROR_NO_L2) != 0 ? ", no table for the address" : "",
			(error & DART_ERROR_NO_TTBR) != 0 ? ", stream has no tables" : "",
			error, count == DART_MAX_LOGGED_FAULTS - 1
				? "; further faults are only counted" : "");
	}
	return B_HANDLED_INTERRUPT;
}


status_t
AppleDart::_AllocateTable(Table& table)
{
	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.alignment = APPLE_DART_PAGE_SIZE;
	void* address;
	area_id area = create_area_etc(B_SYSTEM_TEAM, "apple dart table",
		APPLE_DART_PAGE_SIZE, B_CONTIGUOUS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0, 0, &virtualRestrictions,
		&physicalRestrictions, &address);
	if (area < 0)
		return area;
	physical_entry entry;
	status_t status = get_memory_map(address, APPLE_DART_PAGE_SIZE, &entry, 1);
	if (status != B_OK || entry.size < APPLE_DART_PAGE_SIZE
		|| (entry.address & (APPLE_DART_PAGE_SIZE - 1)) != 0) {
		delete_area(area);
		return status != B_OK ? status : B_ERROR;
	}
	table.area = area;
	table.entries = (uint64*)address;
	table.physical_address = entry.address;
	return B_OK;
}


/*!	The DART reads its tables through the CPUs' caches (as its DMA is
	coherent with them): what was written has to be done, no more.
*/
void
AppleDart::_FlushTlb(uint32 stream)
{
	memory_full_barrier();
	_Write(DART_TLB_STREAMS, 1u << stream);
	_Write(DART_TLB_COMMAND, DART_TLB_COMMAND_FLUSH);
	while ((_Read(DART_TLB_COMMAND) & DART_TLB_COMMAND_BUSY) != 0)
		spin(1);
}


bool
AppleDart::IsAttached(uint32 stream) const
{
	return stream < DART_STREAM_COUNT && fStreams[stream] != NULL;
}


uint64
AppleDart::AddressLimit() const
{
	return DART_WINDOW_BASE
		+ (uint64)DART_WINDOW_PAGES * APPLE_DART_PAGE_SIZE - 1;
}


status_t
AppleDart::AttachStream(uint32 streamIndex)
{
	if (fRegisters == NULL)
		return B_NO_INIT;
	if (streamIndex >= DART_STREAM_COUNT)
		return B_BAD_VALUE;

	MutexLocker locker(fLock);
	if (fStreams[streamIndex] != NULL)
		return B_OK;

	Stream* stream = (Stream*)malloc(sizeof(Stream));
	if (stream == NULL)
		return B_NO_MEMORY;
	memset(stream, 0, sizeof(Stream));
	stream->l1.area = -1;
	for (uint32 i = 0; i < DART_WINDOW_TABLES; i++)
		stream->l2[i].area = -1;
	status_t status = _AllocateTable(stream->l1);
	if (status != B_OK) {
		free(stream);
		return status;
	}

	_Write(DART_TTBR(streamIndex, 0),
		(uint32)(stream->l1.physical_address >> DART_TTBR_SHIFT)
			| DART_TTBR_VALID);
	for (uint32 i = 1; i < DART_TTBR_COUNT; i++)
		_Write(DART_TTBR(streamIndex, i), 0);
	_FlushTlb(streamIndex);

	_Write(DART_STREAM_ENABLE,
		_Read(DART_STREAM_ENABLE) | (1u << streamIndex));
	_Write(DART_TCR(streamIndex), DART_TCR_TRANSLATE_ENABLE);

	fStreams[streamIndex] = stream;
	TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": stream %" B_PRIu32 " translating "
		"(table at %#" B_PRIxPHYSADDR ", TCR %#" B_PRIx32 ", TTBR %#" B_PRIx32
		")\n", fBase, streamIndex, stream->l1.physical_address,
		_Read(DART_TCR(streamIndex)), _Read(DART_TTBR(streamIndex, 0)));
	return B_OK;
}


status_t
AppleDart::Map(uint32 streamIndex, phys_addr_t physicalAddress, size_t size,
	uint64* _deviceAddress)
{
	if (streamIndex >= DART_STREAM_COUNT || size == 0
		|| (physicalAddress & (APPLE_DART_PAGE_SIZE - 1)) != 0
		|| (size & (APPLE_DART_PAGE_SIZE - 1)) != 0) {
		return B_BAD_VALUE;
	}
	uint32 pages = size >> DART_PAGE_SHIFT;
	if (pages > DART_WINDOW_PAGES)
		return B_NO_MEMORY;

	MutexLocker locker(fLock);
	Stream* stream = fStreams[streamIndex];
	if (stream == NULL)
		return B_NO_INIT;

	// a run of free pages, first fit from where the last search ended
	uint32 alignment = 1;
	while (alignment < pages && alignment < DART_MAX_ALIGNED_PAGES)
		alignment <<= 1;
	uint32 first = DART_WINDOW_PAGES;
	uint32 start = (stream->next + alignment - 1) & ~(alignment - 1);
	for (int pass = 0; pass < 2 && first == DART_WINDOW_PAGES; pass++) {
		for (uint32 page = start; page + pages <= DART_WINDOW_PAGES;) {
			uint32 i = 0;
			while (i < pages && (stream->used[(page + i) / 32]
					& (1u << ((page + i) % 32))) == 0) {
				i++;
			}
			if (i == pages) {
				first = page;
				break;
			}
			page = (page + i + alignment) & ~(alignment - 1);
		}
		start = 0;
	}
	if (first == DART_WINDOW_PAGES) {
		TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": stream %" B_PRIu32 ": no room for "
			"%" B_PRIu32 " pages (%" B_PRIu32 " in use)\n", fBase, streamIndex,
			pages, stream->usedPages);
		return B_NO_MEMORY;
	}

	// the second level tables the run needs
	for (uint32 table = first / DART_TABLE_ENTRIES;
			table <= (first + pages - 1) / DART_TABLE_ENTRIES; table++) {
		if (stream->l2[table].area >= 0)
			continue;
		status_t status = _AllocateTable(stream->l2[table]);
		if (status != B_OK)
			return status;
		stream->l1.entries[DART_FIRST_TABLE + table]
			= stream->l2[table].physical_address | DART_L1_TABLE;
	}

	for (uint32 i = 0; i < pages; i++) {
		uint32 page = first + i;
		stream->l2[page / DART_TABLE_ENTRIES].entries[page % DART_TABLE_ENTRIES]
			= (physicalAddress + (phys_addr_t)i * APPLE_DART_PAGE_SIZE)
				| DART_L2_VALID | DART_L2_WHOLE_PAGE;
		stream->used[page / 32] |= 1u << (page % 32);
	}
	stream->usedPages += pages;
	stream->next = first + pages;
	_FlushTlb(streamIndex);

	*_deviceAddress = DART_WINDOW_BASE + (uint64)first * APPLE_DART_PAGE_SIZE;
	return B_OK;
}


status_t
AppleDart::Unmap(uint32 streamIndex, uint64 deviceAddress, size_t size)
{
	if (streamIndex >= DART_STREAM_COUNT || size == 0
		|| deviceAddress < DART_WINDOW_BASE
		|| (deviceAddress & (APPLE_DART_PAGE_SIZE - 1)) != 0
		|| (size & (APPLE_DART_PAGE_SIZE - 1)) != 0) {
		return B_BAD_VALUE;
	}
	uint64 first = (deviceAddress - DART_WINDOW_BASE) >> DART_PAGE_SHIFT;
	uint64 pages = size >> DART_PAGE_SHIFT;
	if (first + pages > DART_WINDOW_PAGES)
		return B_BAD_VALUE;

	MutexLocker locker(fLock);
	Stream* stream = fStreams[streamIndex];
	if (stream == NULL)
		return B_NO_INIT;

	for (uint64 page = first; page < first + pages; page++) {
		if ((stream->used[page / 32] & (1u << (page % 32))) == 0) {
			TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": stream %" B_PRIu32 ": %#"
				B_PRIx64 " is not mapped\n", fBase, streamIndex,
				(uint64)(DART_WINDOW_BASE + page * APPLE_DART_PAGE_SIZE));
			continue;
		}
		stream->l2[page / DART_TABLE_ENTRIES].entries[page % DART_TABLE_ENTRIES]
			= 0;
		stream->used[page / 32] &= ~(1u << (page % 32));
		stream->usedPages--;
	}
	// the device cannot reach the pages any more once this returns
	_FlushTlb(streamIndex);
	return B_OK;
}
