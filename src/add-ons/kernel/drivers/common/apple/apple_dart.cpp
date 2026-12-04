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
#define DART_PTE_ADDRESS			0xffffffc000ULL
	// bits 14 to 39 of an entry: the page (or the table) it points to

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
		// ours; for an adopted stream area is -1 and physical_address is
		// the boot loader's table, which is read and written by address
	bool	adopted;
	uint64	windowBase;
	uint32	windowPages;
	uint32	firstTable;
		// the first level index of windowBase
	Table	l2[DART_WINDOW_TABLES];
	uint32	used[DART_WINDOW_PAGES / 32];
	uint32	usedPages;
	uint32	next;
	uint32	space;
		// its number (AttachStream()'s is 0)
	AppleDart::Stream* nextSpace;
		// the stream's next address space
};


AppleDart::AppleDart()
	:
	fBase(0),
	fArea(-1),
	fRegisters(NULL),
	fVector(0),
	fHandlerInstalled(false),
	fAdopted(false),
	fFaults(0),
	fMirrorCount(0),
	fMirrorOf(NULL)
{
	mutex_init(&fLock, "apple dart");
	memset(fStreams, 0, sizeof(fStreams));
	memset(fSpaces, 0, sizeof(fSpaces));
	fNextSpace = 1;
	memset(fMirrors, 0, sizeof(fMirrors));
	memset(fMirrorStreams, 0, sizeof(fMirrorStreams));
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
AppleDart::Init(int node, bool adopt)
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
	if ((locked || translating) && !adopt)
		return B_BUSY;

	fAdopted = adopt;
	if (adopt) {
		// Every register stays as the boot loader left it; the fault
		// interrupt may be shared with another DART (the display's two are).
		_InstallFaultHandler(node);
		return B_OK;
	}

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

	_InstallFaultHandler(node);
	return B_OK;
}


void
AppleDart::_InstallFaultHandler(int node)
{
	// "interrupts": <type number flags> of the interrupt controller, whose
	// input n is vector 32 + n
	status_t status;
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
	// the DARTs that walk the same tables
	for (int32 i = 0; i < fMirrorCount; i++) {
		if (fMirrorStreams[i] == stream)
			fMirrors[i]->_FlushTlb(stream);
	}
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




/*!	A first level entry of a stream's table. The boot loader's tables are in
	memory the kernel does not map ("no-map" in the device tree): they are
	reached through a mapping of their own.
*/
uint64
AppleDart::_ReadL1(Stream* stream, uint32 index) const
{
	return ((volatile uint64*)stream->l1.entries)[index];
}


void
AppleDart::_WriteL1(Stream* stream, uint32 index, uint64 entry)
{
	((volatile uint64*)stream->l1.entries)[index] = entry;
}


/*!	A table entry anywhere in memory, mapped for the moment. */
static status_t
read_table_entry(phys_addr_t table, uint32 index, uint64* _entry)
{
	void* mapped;
	area_id area = map_physical_memory("apple dart table lookup", table,
		APPLE_DART_PAGE_SIZE, B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA,
		&mapped);
	if (area < 0)
		return area;
	*_entry = ((volatile uint64*)mapped)[index];
	delete_area(area);
	return B_OK;
}


static AppleDart::Stream*
allocate_stream(uint64 windowBase, uint32 windowPages)
{
	AppleDart::Stream* stream
		= (AppleDart::Stream*)malloc(sizeof(AppleDart::Stream));
	if (stream == NULL)
		return NULL;
	memset(stream, 0, sizeof(AppleDart::Stream));
	stream->l1.area = -1;
	for (uint32 i = 0; i < DART_WINDOW_TABLES; i++)
		stream->l2[i].area = -1;
	stream->windowBase = windowBase;
	stream->windowPages = windowPages;
	stream->firstTable = DART_L1_INDEX(windowBase);
	return stream;
}


status_t
AppleDart::AttachStream(uint32 streamIndex)
{
	return AttachStream(streamIndex, DART_WINDOW_BASE);
}


status_t
AppleDart::AttachStream(uint32 streamIndex, uint64 windowBase)
{
	if (fRegisters == NULL)
		return B_NO_INIT;
	if (streamIndex >= DART_STREAM_COUNT
		|| (windowBase & ((1ULL << 25) - 1)) != 0
		|| windowBase + (uint64)DART_WINDOW_PAGES * APPLE_DART_PAGE_SIZE
			> (1ULL << 32)) {
		return B_BAD_VALUE;
	}
	if (fAdopted || fMirrorOf != NULL)
		return B_NOT_ALLOWED;

	MutexLocker locker(fLock);
	if (fStreams[streamIndex] != NULL)
		return B_OK;

	Stream* stream = allocate_stream(windowBase, DART_WINDOW_PAGES);
	if (stream == NULL)
		return B_NO_MEMORY;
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
	fSpaces[streamIndex] = stream;
	TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": stream %" B_PRIu32 " translating "
		"(table at %#" B_PRIxPHYSADDR ", TCR %#" B_PRIx32 ", TTBR %#" B_PRIx32
		")\n", fBase, streamIndex, stream->l1.physical_address,
		_Read(DART_TCR(streamIndex)), _Read(DART_TTBR(streamIndex, 0)));
	return B_OK;
}


status_t
AppleDart::MirrorStream(uint32 streamIndex, AppleDart& primary)
{
	if (fRegisters == NULL || primary.fRegisters == NULL)
		return B_NO_INIT;
	if (streamIndex >= DART_STREAM_COUNT || &primary == this)
		return B_BAD_VALUE;
	if (fAdopted || fStreams[streamIndex] != NULL)
		return B_NOT_ALLOWED;

	MutexLocker primaryLocker(primary.fLock);
	if (primary.fStreams[streamIndex] == NULL || primary.fMirrorCount
			>= (int32)(sizeof(primary.fMirrors) / sizeof(primary.fMirrors[0]))) {
		return B_NOT_ALLOWED;
	}
	uint32 ttbr = primary._Read(DART_TTBR(streamIndex, 0));
	_Write(DART_TTBR(streamIndex, 0), ttbr);
	for (uint32 i = 1; i < DART_TTBR_COUNT; i++)
		_Write(DART_TTBR(streamIndex, i), 0);
	_Write(DART_STREAM_ENABLE,
		_Read(DART_STREAM_ENABLE) | (1u << streamIndex));
	_Write(DART_TCR(streamIndex), DART_TCR_TRANSLATE_ENABLE);
	memory_full_barrier();
	_Write(DART_TLB_STREAMS, 1u << streamIndex);
	_Write(DART_TLB_COMMAND, DART_TLB_COMMAND_FLUSH);
	while ((_Read(DART_TLB_COMMAND) & DART_TLB_COMMAND_BUSY) != 0)
		spin(1);

	primary.fMirrors[primary.fMirrorCount] = this;
	primary.fMirrorStreams[primary.fMirrorCount] = streamIndex;
	primary.fMirrorCount++;
	fMirrorOf = &primary;
	TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": stream %" B_PRIu32 " translating with "
		"the tables of %#" B_PRIxPHYSADDR " (TTBR %#" B_PRIx32 ")\n", fBase,
		streamIndex, primary.fBase, ttbr);
	return B_OK;
}


void
AppleDart::_FreeStream(Stream* stream)
{
	for (uint32 i = 0; i < DART_WINDOW_TABLES; i++) {
		if (stream->l2[i].area >= 0)
			delete_area(stream->l2[i].area);
	}
	if (stream->l1.area >= 0)
		delete_area(stream->l1.area);
	free(stream);
}


status_t
AppleDart::DetachStream(uint32 streamIndex)
{
	if (fRegisters == NULL)
		return B_NO_INIT;
	if (streamIndex >= DART_STREAM_COUNT || fAdopted)
		return B_BAD_VALUE;

	_Write(DART_TCR(streamIndex), 0);
	for (uint32 i = 0; i < DART_TTBR_COUNT; i++)
		_Write(DART_TTBR(streamIndex, i), 0);
	_Write(DART_STREAM_ENABLE,
		_Read(DART_STREAM_ENABLE) & ~(1u << streamIndex));
	memory_full_barrier();
	_Write(DART_TLB_STREAMS, 1u << streamIndex);
	_Write(DART_TLB_COMMAND, DART_TLB_COMMAND_FLUSH);
	while ((_Read(DART_TLB_COMMAND) & DART_TLB_COMMAND_BUSY) != 0)
		spin(1);

	if (fMirrorOf != NULL) {
		AppleDart* primary = fMirrorOf;
		MutexLocker locker(primary->fLock);
		for (int32 i = 0; i < primary->fMirrorCount; i++) {
			if (primary->fMirrors[i] != this
				|| primary->fMirrorStreams[i] != streamIndex) {
				continue;
			}
			primary->fMirrorCount--;
			primary->fMirrors[i] = primary->fMirrors[primary->fMirrorCount];
			primary->fMirrorStreams[i]
				= primary->fMirrorStreams[primary->fMirrorCount];
			break;
		}
		bool other = false;
		for (int32 i = 0; i < primary->fMirrorCount; i++)
			other |= primary->fMirrors[i] == this;
		if (!other)
			fMirrorOf = NULL;
		return B_OK;
	}

	MutexLocker locker(fLock);
	Stream* stream = fStreams[streamIndex];
	if (stream == NULL)
		return B_OK;
	fStreams[streamIndex] = NULL;
	if (stream->adopted) {
		delete_area(stream->l1.area);
		free(stream);
		return B_OK;
	}
	Stream* space = fSpaces[streamIndex];
	fSpaces[streamIndex] = NULL;
	while (space != NULL) {
		Stream* next = space->nextSpace;
		_FreeStream(space);
		space = next;
	}
	return B_OK;
}


status_t
AppleDart::CreateAddressSpace(uint32 streamIndex, uint32* _space)
{
	if (fRegisters == NULL)
		return B_NO_INIT;
	if (streamIndex >= DART_STREAM_COUNT || _space == NULL)
		return B_BAD_VALUE;
	MutexLocker locker(fLock);
	Stream* selected = fStreams[streamIndex];
	if (selected == NULL)
		return B_NO_INIT;
	if (selected->adopted || fMirrorCount > 0)
		return B_NOT_ALLOWED;

	Stream* stream = allocate_stream(selected->windowBase,
		selected->windowPages);
	if (stream == NULL)
		return B_NO_MEMORY;
	status_t status = _AllocateTable(stream->l1);
	if (status != B_OK) {
		free(stream);
		return status;
	}
	memset(stream->l1.entries, 0, APPLE_DART_PAGE_SIZE);
	stream->space = fNextSpace++;
	stream->nextSpace = fSpaces[streamIndex];
	fSpaces[streamIndex] = stream;
	*_space = stream->space;
	return B_OK;
}


status_t
AppleDart::SelectAddressSpace(uint32 streamIndex, uint32 space)
{
	if (fRegisters == NULL)
		return B_NO_INIT;
	if (streamIndex >= DART_STREAM_COUNT)
		return B_BAD_VALUE;
	MutexLocker locker(fLock);
	if (fStreams[streamIndex] == NULL)
		return B_NO_INIT;
	if (fStreams[streamIndex]->space == space)
		return B_OK;
	Stream* stream = fSpaces[streamIndex];
	while (stream != NULL && stream->space != space)
		stream = stream->nextSpace;
	if (stream == NULL)
		return B_BAD_VALUE;

	_Write(DART_TTBR(streamIndex, 0),
		(uint32)(stream->l1.physical_address >> DART_TTBR_SHIFT)
			| DART_TTBR_VALID);
	fStreams[streamIndex] = stream;
	// nothing of the space before may stay in the TLB
	_FlushTlb(streamIndex);
	return B_OK;
}


status_t
AppleDart::DeleteAddressSpace(uint32 streamIndex, uint32 space)
{
	if (streamIndex >= DART_STREAM_COUNT || space == 0)
		return B_BAD_VALUE;
	MutexLocker locker(fLock);
	if (fStreams[streamIndex] == NULL)
		return B_NO_INIT;
	if (fStreams[streamIndex]->space == space)
		return B_BUSY;
	Stream** link = &fSpaces[streamIndex];
	while (*link != NULL && (*link)->space != space)
		link = &(*link)->nextSpace;
	if (*link == NULL)
		return B_BAD_VALUE;
	Stream* stream = *link;
	*link = stream->nextSpace;
	_FreeStream(stream);
	return B_OK;
}


uint32
AppleDart::SelectedAddressSpace(uint32 streamIndex) const
{
	if (streamIndex >= DART_STREAM_COUNT || fStreams[streamIndex] == NULL)
		return 0;
	return fStreams[streamIndex]->space;
}


status_t
AppleDart::RestoreStream(uint32 streamIndex)
{
	if (fRegisters == NULL)
		return B_NO_INIT;
	if (streamIndex >= DART_STREAM_COUNT || fAdopted || fMirrorOf != NULL)
		return B_BAD_VALUE;
	MutexLocker locker(fLock);
	Stream* stream = fStreams[streamIndex];
	if (stream == NULL)
		return B_NO_INIT;

	// as Init() and AttachStream() leave the registers
	for (uint32 i = 0; i < DART_STREAM_COUNT; i++)
		_Write(DART_TCR(i), 0);
	for (uint32 i = 0; i < DART_STREAM_COUNT; i++) {
		for (uint32 j = 0; j < DART_TTBR_COUNT; j++)
			_Write(DART_TTBR(i, j), 0);
	}
	_Write(DART_TLB_STREAMS, (1u << DART_STREAM_COUNT) - 1);
	_Write(DART_TLB_COMMAND, DART_TLB_COMMAND_FLUSH);
	while ((_Read(DART_TLB_COMMAND) & DART_TLB_COMMAND_BUSY) != 0)
		spin(1);
	_Write(DART_ERROR, _Read(DART_ERROR));

	_Write(DART_TTBR(streamIndex, 0),
		(uint32)(stream->l1.physical_address >> DART_TTBR_SHIFT)
			| DART_TTBR_VALID);
	_FlushTlb(streamIndex);
	_Write(DART_STREAM_ENABLE,
		_Read(DART_STREAM_ENABLE) | (1u << streamIndex));
	_Write(DART_TCR(streamIndex), DART_TCR_TRANSLATE_ENABLE);
	return B_OK;
}


status_t
AppleDart::InstallTable(uint32 streamIndex, phys_addr_t table)
{
	if (fRegisters == NULL)
		return B_NO_INIT;
	if (!fAdopted || streamIndex >= DART_STREAM_COUNT || table == 0
		|| (table & (APPLE_DART_PAGE_SIZE - 1)) != 0) {
		return B_BAD_VALUE;
	}

	MutexLocker locker(fLock);
	if (fStreams[streamIndex] != NULL
		|| (_Read(DART_TCR(streamIndex)) & DART_TCR_TRANSLATE_ENABLE) != 0) {
		return B_BUSY;
	}

	_Write(DART_TTBR(streamIndex, 0),
		(uint32)(table >> DART_TTBR_SHIFT) | DART_TTBR_VALID);
	for (uint32 i = 1; i < DART_TTBR_COUNT; i++)
		_Write(DART_TTBR(streamIndex, i), 0);
	_FlushTlb(streamIndex);
	_Write(DART_STREAM_ENABLE,
		_Read(DART_STREAM_ENABLE) | (1u << streamIndex));
	_Write(DART_TCR(streamIndex), DART_TCR_TRANSLATE_ENABLE);
	TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": stream %" B_PRIu32 " translating "
		"with the boot loader's table at %#" B_PRIxPHYSADDR " (TCR %#" B_PRIx32
		", TTBR %#" B_PRIx32 ")\n", fBase, streamIndex, table,
		_Read(DART_TCR(streamIndex)), _Read(DART_TTBR(streamIndex, 0)));
	return B_OK;
}

status_t
AppleDart::AdoptStream(uint32 streamIndex, uint64 windowBase,
	uint64 windowSize)
{
	if (fRegisters == NULL)
		return B_NO_INIT;
	if (!fAdopted || streamIndex >= DART_STREAM_COUNT || windowSize == 0
		|| (windowBase & ((1ULL << 25) - 1)) != 0
		|| (windowSize & ((1ULL << 25) - 1)) != 0
		|| windowSize > (uint64)DART_WINDOW_PAGES * APPLE_DART_PAGE_SIZE
		|| windowBase + windowSize > (1ULL << 32)) {
		return B_BAD_VALUE;
	}

	MutexLocker locker(fLock);
	if (fStreams[streamIndex] != NULL)
		return B_BUSY;

	uint32 tcr = _Read(DART_TCR(streamIndex));
	uint32 ttbr = _Read(DART_TTBR(streamIndex, 0));
	if ((tcr & DART_TCR_TRANSLATE_ENABLE) == 0
		|| (ttbr & DART_TTBR_VALID) == 0) {
		TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": stream %" B_PRIu32 " does not "
			"translate (TCR %#" B_PRIx32 ", TTBR %#" B_PRIx32 "): nothing to "
			"adopt\n", fBase, streamIndex, tcr, ttbr);
		return B_NOT_SUPPORTED;
	}

	Stream* stream = allocate_stream(windowBase,
		windowSize / APPLE_DART_PAGE_SIZE);
	if (stream == NULL)
		return B_NO_MEMORY;
	stream->adopted = true;
	stream->l1.physical_address
		= (phys_addr_t)(ttbr & ~DART_TTBR_VALID) << DART_TTBR_SHIFT;
	void* mapped;
	stream->l1.area = map_physical_memory("apple dart adopted table",
		stream->l1.physical_address, APPLE_DART_PAGE_SIZE,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&mapped);
	if (stream->l1.area < 0) {
		status_t status = stream->l1.area;
		free(stream);
		return status;
	}
	stream->l1.entries = (uint64*)mapped;

	// The window has to be free in the boot loader's table: its first level
	// entries are what is written later, never one that is in use.
	uint32 used = 0;
	uint32 tables = (uint32)(windowSize >> 25);
	for (uint32 i = 0; i < tables; i++) {
		if ((_ReadL1(stream, stream->firstTable + i) & DART_L2_VALID) != 0)
			used++;
	}
	uint32 taken = 0;
	for (uint32 i = 0; i < DART_TABLE_ENTRIES; i++) {
		if ((_ReadL1(stream, i) & DART_L2_VALID) != 0)
			taken++;
	}
	TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": stream %" B_PRIu32 " adopted: TCR %#"
		B_PRIx32 ", table at %#" B_PRIxPHYSADDR " with %" B_PRIu32 " of 2048 "
		"first level entries in use; window %#" B_PRIx64 " to %#" B_PRIx64
		"%s\n", fBase, streamIndex, tcr, stream->l1.physical_address, taken,
		windowBase, windowBase + windowSize - 1,
		used != 0 ? " is NOT free" : " is free");
	if (used != 0) {
		delete_area(stream->l1.area);
		free(stream);
		return B_BUSY;
	}

	fStreams[streamIndex] = stream;
	return B_OK;
}


status_t
AppleDart::Translate(uint32 streamIndex, uint64 deviceAddress,
	phys_addr_t* _physicalAddress)
{
	if (streamIndex >= DART_STREAM_COUNT || fRegisters == NULL)
		return B_BAD_VALUE;
	uint32 ttbr = _Read(DART_TTBR(streamIndex, 0));
	if ((ttbr & DART_TTBR_VALID) == 0 || deviceAddress >= (1ULL << 36))
		return B_ENTRY_NOT_FOUND;
	phys_addr_t table = (phys_addr_t)(ttbr & ~DART_TTBR_VALID)
		<< DART_TTBR_SHIFT;

	uint64 entry = 0;
	status_t status = read_table_entry(table, DART_L1_INDEX(deviceAddress),
		&entry);
	if (status != B_OK)
		return status;
	if ((entry & DART_L2_VALID) == 0)
		return B_ENTRY_NOT_FOUND;
	status = read_table_entry(entry & DART_PTE_ADDRESS,
		DART_L2_INDEX(deviceAddress), &entry);
	if (status != B_OK)
		return status;
	if ((entry & DART_L2_VALID) == 0)
		return B_ENTRY_NOT_FOUND;
	*_physicalAddress = (entry & DART_PTE_ADDRESS)
		+ (deviceAddress & (APPLE_DART_PAGE_SIZE - 1));
	return B_OK;
}


/*!	The second level tables for pages \a first to \a first + \a pages - 1 of
	the window, made where missing. Called with the lock held.
*/
status_t
AppleDart::_EnsureTables(Stream* stream, uint32 first, uint32 pages)
{
	for (uint32 table = first / DART_TABLE_ENTRIES;
			table <= (first + pages - 1) / DART_TABLE_ENTRIES; table++) {
		if (stream->l2[table].area >= 0)
			continue;
		status_t status = _AllocateTable(stream->l2[table]);
		if (status != B_OK)
			return status;
		_WriteL1(stream, stream->firstTable + table,
			stream->l2[table].physical_address | DART_L1_TABLE);
	}
	return B_OK;
}


void
AppleDart::_SetPages(Stream* stream, uint32 first, uint32 pages,
	phys_addr_t physicalAddress)
{
	for (uint32 i = 0; i < pages; i++) {
		uint32 page = first + i;
		stream->l2[page / DART_TABLE_ENTRIES].entries[page % DART_TABLE_ENTRIES]
			= (physicalAddress + (phys_addr_t)i * APPLE_DART_PAGE_SIZE)
				| DART_L2_VALID | DART_L2_WHOLE_PAGE;
		stream->used[page / 32] |= 1u << (page % 32);
	}
	stream->usedPages += pages;
}


/*!	The first run of \a pages free pages of the window, first fit from where
	the last search ended; the window's size if there is none. Called with the
	lock held.
*/
uint32
AppleDart::_FindRun(Stream* stream, uint32 pages)
{
	// a run of free pages, first fit from where the last search ended
	uint32 windowPages = stream->windowPages;
	uint32 alignment = 1;
	while (alignment < pages && alignment < DART_MAX_ALIGNED_PAGES)
		alignment <<= 1;
	uint32 first = windowPages;
	uint32 start = (stream->next + alignment - 1) & ~(alignment - 1);
	for (int pass = 0; pass < 2 && first == windowPages; pass++) {
		for (uint32 page = start; page + pages <= windowPages;) {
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

	return first;
}


status_t
AppleDart::MapPages(uint32 streamIndex, const phys_addr_t* pages, uint32 count,
	uint64* _deviceAddress)
{
	if (streamIndex >= DART_STREAM_COUNT || count == 0 || pages == NULL)
		return B_BAD_VALUE;
	for (uint32 i = 0; i < count; i++) {
		if ((pages[i] & (APPLE_DART_PAGE_SIZE - 1)) != 0)
			return B_BAD_VALUE;
	}

	MutexLocker locker(fLock);
	Stream* stream = fStreams[streamIndex];
	if (stream == NULL)
		return B_NO_INIT;
	if (count > stream->windowPages)
		return B_NO_MEMORY;
	uint32 first = _FindRun(stream, count);
	if (first == stream->windowPages) {
		TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": stream %" B_PRIu32 ": no room for "
			"%" B_PRIu32 " pages (%" B_PRIu32 " in use)\n", fBase, streamIndex,
			count, stream->usedPages);
		return B_NO_MEMORY;
	}
	status_t status = _EnsureTables(stream, first, count);
	if (status != B_OK)
		return status;
	for (uint32 i = 0; i < count; i++)
		_SetPages(stream, first + i, 1, pages[i]);
	stream->next = first + count;
	_FlushTlb(streamIndex);

	*_deviceAddress = stream->windowBase
		+ (uint64)first * APPLE_DART_PAGE_SIZE;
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

	MutexLocker locker(fLock);
	Stream* stream = fStreams[streamIndex];
	if (stream == NULL)
		return B_NO_INIT;
	if (pages > stream->windowPages)
		return B_NO_MEMORY;

	uint32 first = _FindRun(stream, pages);
	if (first == stream->windowPages) {
		TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": stream %" B_PRIu32 ": no room for "
			"%" B_PRIu32 " pages (%" B_PRIu32 " in use)\n", fBase, streamIndex,
			pages, stream->usedPages);
		return B_NO_MEMORY;
	}

	status_t status = _EnsureTables(stream, first, pages);
	if (status != B_OK)
		return status;
	_SetPages(stream, first, pages, physicalAddress);
	stream->next = first + pages;
	_FlushTlb(streamIndex);

	*_deviceAddress = stream->windowBase
		+ (uint64)first * APPLE_DART_PAGE_SIZE;
	return B_OK;
}


status_t
AppleDart::MapAt(uint32 streamIndex, uint64 deviceAddress,
	phys_addr_t physicalAddress, size_t size)
{
	if (streamIndex >= DART_STREAM_COUNT || size == 0
		|| (physicalAddress & (APPLE_DART_PAGE_SIZE - 1)) != 0
		|| (deviceAddress & (APPLE_DART_PAGE_SIZE - 1)) != 0
		|| (size & (APPLE_DART_PAGE_SIZE - 1)) != 0) {
		return B_BAD_VALUE;
	}

	MutexLocker locker(fLock);
	Stream* stream = fStreams[streamIndex];
	if (stream == NULL)
		return B_NO_INIT;
	if (deviceAddress < stream->windowBase)
		return B_BAD_VALUE;
	uint64 first = (deviceAddress - stream->windowBase) >> DART_PAGE_SHIFT;
	uint64 pages = size >> DART_PAGE_SHIFT;
	if (first + pages > stream->windowPages)
		return B_BAD_VALUE;
	for (uint64 page = first; page < first + pages; page++) {
		if ((stream->used[page / 32] & (1u << (page % 32))) != 0)
			return B_BUSY;
	}

	status_t status = _EnsureTables(stream, first, pages);
	if (status != B_OK)
		return status;
	_SetPages(stream, first, pages, physicalAddress);
	_FlushTlb(streamIndex);
	return B_OK;
}


status_t
AppleDart::Unmap(uint32 streamIndex, uint64 deviceAddress, size_t size)
{
	if (streamIndex >= DART_STREAM_COUNT || size == 0
		|| (deviceAddress & (APPLE_DART_PAGE_SIZE - 1)) != 0
		|| (size & (APPLE_DART_PAGE_SIZE - 1)) != 0) {
		return B_BAD_VALUE;
	}

	MutexLocker locker(fLock);
	Stream* stream = fStreams[streamIndex];
	if (stream == NULL)
		return B_NO_INIT;
	if (deviceAddress < stream->windowBase)
		return B_BAD_VALUE;
	uint64 first = (deviceAddress - stream->windowBase) >> DART_PAGE_SHIFT;
	uint64 pages = size >> DART_PAGE_SHIFT;
	if (first + pages > stream->windowPages)
		return B_BAD_VALUE;

	for (uint64 page = first; page < first + pages; page++) {
		if ((stream->used[page / 32] & (1u << (page % 32))) == 0) {
			TRACE_ALWAYS("%#" B_PRIxPHYSADDR ": stream %" B_PRIu32 ": %#"
				B_PRIx64 " is not mapped\n", fBase, streamIndex,
				(uint64)(stream->windowBase + page * APPLE_DART_PAGE_SIZE));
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
