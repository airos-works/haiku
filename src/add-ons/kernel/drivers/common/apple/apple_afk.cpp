/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * AFK ring buffers and EPIC messages on an RTKit application endpoint.
 * After m1n1 (proxyclient/m1n1/fw/afk/rbep.py, epic.py; MIT) and Linux'
 * drivers/soc/apple/aop.rs ("GPL-2.0-only OR MIT", used under MIT).
 */


#include "apple_afk.h"

#include <stdio.h>
#include <string.h>

#include <KernelExport.h>

#include <vm/vm.h>


#define TRACE_ALWAYS(x...)	dprintf("apple afk: " x)
#define TRACE(x...)			do { if (fTrace) TRACE_ALWAYS(x); } while (0)


// mailbox messages: the type in bits 48 to 63
#define AFK_TYPE(message)		((uint32)((message) >> 48))
#define AFK_MAKE(type, data)	(((uint64)(type) << 48) | (data))

#define AFK_INIT				0x80	// both ways
#define AFK_RECV				0x85	// the coprocessor wrote: rx ring
#define AFK_START_ACK			0x86
#define AFK_GET_BUF				0x89
#define AFK_INIT_TX				0x8a	// the main CPU's sending ring
#define AFK_INIT_RX				0x8b
#define AFK_INIT_UNKNOWN		0x8c
#define AFK_INIT_ACK			0xa0
#define AFK_GET_BUF_ACK			0xa1
#define AFK_SEND				0xa2	// the main CPU wrote: tx ring
#define AFK_START				0xa3
#define AFK_SHUTDOWN			0xc0
#define AFK_SHUTDOWN_ACK		0xc1

// GET_BUF and INIT_RX/TX: sizes and offsets in blocks of 64 bytes
#define AFK_BLOCK_STEP			0x40
#define AFK_MESSAGE_SIZE(message)	(((uint32)((message) >> 16) & 0xffff) \
									* AFK_BLOCK_STEP)
#define AFK_MESSAGE_OFFSET(message)	(((uint32)((message) >> 32) & 0xffff) \
									* AFK_BLOCK_STEP)
#define AFK_ADDRESS_MASK		0xffffffffffffULL

#define AFK_BUFFER_ALIGNMENT	16384
#define AFK_MAX_BUFFER			(1024 * 1024)

// an entry of a ring
struct afk_entry_header {
	uint32	magic;
	uint32	size;
	uint32	channel;
	uint32	type;
} _PACKED;

#define AFK_MAGIC_IOP			0x20504f49	// "IOP " in memory
#define AFK_MAGIC_AOP			0x20504f41	// "AOP "

#define EPIC_TYPE_NOTIFY		0

// what follows an entry header: EPIC's header and its subheader
struct epic_header {
	uint8	version;
	uint16	sequence;
	uint8	pad0;
	uint32	unknown0;
	uint64	timestamp;
	// the subheader
	uint32	length;
	uint8	sub_version;
	uint8	category;
	uint16	subtype;
	uint16	tag;
	uint16	unknown1;
	uint64	pad1;
	uint32	inline_length;
} _PACKED;

// a service's announcement
struct epic_service_announce {
	char	name[20];
	uint32	unknown0;
	uint32	retcode;
	uint32	unknown1;
	uint32	channel;
	uint32	unknown2;
	uint32	unknown3;
} _PACKED;


static inline void
afk_barrier()
{
	// what the coprocessor wrote is read after its pointer, and what is
	// written for it is there before the pointer that says so
#if defined(__aarch64__)
	__asm__ __volatile__("dsb sy" : : : "memory");
#else
	memory_full_barrier();
#endif
}


static uint32
align_up(uint32 value, uint32 alignment)
{
	return (value + alignment - 1) / alignment * alignment;
}


AppleAFKEndpoint::AppleAFKEndpoint()
	:
	fRTKit(NULL),
	fMemory(NULL),
	fEndpoint(0),
	fTrace(false),
	fServiceHook(NULL),
	fReportHook(NULL),
	fHookCookie(NULL),
	fArea(-1),
	fBuffer(NULL),
	fBufferSize(0),
	fAllocatedSize(0),
	fPhysicalAddress(0),
	fDeviceAddress(0),
	fRunning(false),
	fStopped(false),
	fFailed(false),
	fSequence(0)
{
	fName[0] = '\0';
	memset(&fRx, 0, sizeof(fRx));
	memset(&fTx, 0, sizeof(fTx));
	memset(fCalls, 0, sizeof(fCalls));
}


AppleAFKEndpoint::~AppleAFKEndpoint()
{
	// The buffer stays unless FreeMemory() was called: the firmware may
	// still write to it.
}


void
AppleAFKEndpoint::Init(AppleRTKit* rtkit, AppleRTKitMemory* memory,
	uint32 endpoint, const char* name)
{
	fRTKit = rtkit;
	fMemory = memory;
	fEndpoint = endpoint;
	snprintf(fName, sizeof(fName), "%s ep %#" B_PRIx32, name, endpoint);
}


void
AppleAFKEndpoint::SetHooks(apple_afk_service_hook service,
	apple_afk_report_hook report, void* cookie)
{
	fServiceHook = service;
	fReportHook = report;
	fHookCookie = cookie;
}


status_t
AppleAFKEndpoint::Start()
{
	if (fRTKit == NULL)
		return B_NO_INIT;
	fStopped = false;
	fFailed = false;
	status_t status = fRTKit->StartEndpoint(fEndpoint);
	if (status == B_OK)
		status = fRTKit->Send(fEndpoint, AFK_MAKE(AFK_INIT, 0));
	return status;
}


status_t
AppleAFKEndpoint::Stop()
{
	if (fRTKit == NULL)
		return B_NO_INIT;
	return fRTKit->Send(fEndpoint, AFK_MAKE(AFK_SHUTDOWN, 0));
}


void
AppleAFKEndpoint::FreeMemory()
{
	if (fArea < 0)
		return;
	if (fMemory != NULL)
		fMemory->Unmap(fPhysicalAddress, fAllocatedSize);
	delete_area(fArea);
	fArea = -1;
	fBuffer = NULL;
	fBufferSize = fAllocatedSize = 0;
	fRx.valid = fTx.valid = false;
	fRunning = false;
}


uint32
AppleAFKEndpoint::_Read32(uint32 offset) const
{
	return *(volatile uint32*)(fBuffer + offset);
}


void
AppleAFKEndpoint::_Write32(uint32 offset, uint32 value)
{
	*(volatile uint32*)(fBuffer + offset) = value;
}


status_t
AppleAFKEndpoint::_AllocateBuffer(uint64 message)
{
	size_t size = AFK_MESSAGE_SIZE(message);
	if (fArea >= 0) {
		// asked again (after a restart of the endpoint): the same one, if it
		// is large enough
		if (size <= fAllocatedSize) {
			memset(fBuffer, 0, fAllocatedSize);
			fBufferSize = size;
			fRx.valid = fTx.valid = false;
			fRunning = false;
			return fRTKit->Send(fEndpoint,
				AFK_MAKE(AFK_GET_BUF_ACK, fDeviceAddress & AFK_ADDRESS_MASK));
		}
		TRACE_ALWAYS("%s: asks for a larger buffer (%#" B_PRIxSIZE " bytes) "
			"than it had\n", fName, size);
		return B_BAD_DATA;
	}
	if (size == 0 || size > AFK_MAX_BUFFER || fMemory == NULL)
		return B_BAD_DATA;

	size_t allocated = align_up(size, AFK_BUFFER_ALIGNMENT);
	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.alignment = AFK_BUFFER_ALIGNMENT;
	void* address;
	area_id area = create_area_etc(B_SYSTEM_TEAM, "apple afk buffer",
		allocated, B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0, 0,
		&virtualRestrictions, &physicalRestrictions, &address);
	if (area < 0)
		return area;
	memset(address, 0, allocated);
	physical_entry entry;
	status_t status = get_memory_map(address, allocated, &entry, 1);
	uint64 deviceAddress = 0;
	if (status == B_OK)
		status = fMemory->Map(entry.address, allocated, &deviceAddress);
	if (status != B_OK) {
		delete_area(area);
		return status;
	}

	fArea = area;
	fBuffer = (uint8*)address;
	fBufferSize = size;
	fAllocatedSize = allocated;
	fPhysicalAddress = entry.address;
	fDeviceAddress = deviceAddress;
	TRACE("%s: buffer of %#" B_PRIxSIZE " bytes at %#" B_PRIxPHYSADDR
		", for the coprocessor at %#" B_PRIx64 "\n", fName, size,
		fPhysicalAddress, fDeviceAddress);
	afk_barrier();
	return fRTKit->Send(fEndpoint,
		AFK_MAKE(AFK_GET_BUF_ACK, fDeviceAddress & AFK_ADDRESS_MASK));
}


status_t
AppleAFKEndpoint::_InitRing(Ring& ring, uint64 message, const char* which)
{
	uint32 size = AFK_MESSAGE_SIZE(message);
	uint32 offset = AFK_MESSAGE_OFFSET(message);
	if (fBuffer == NULL || size == 0 || offset + size > fBufferSize) {
		TRACE_ALWAYS("%s: %s ring at %#" B_PRIx32 " (%#" B_PRIx32 " bytes) "
			"is outside the buffer (%#" B_PRIxSIZE " bytes)\n", fName, which,
			offset, size, fBufferSize);
		return B_BAD_DATA;
	}
	afk_barrier();
	uint32 entries = _Read32(offset);
	// three blocks of header and the entries
	if (entries >= size || (size - entries) % 3 != 0) {
		TRACE_ALWAYS("%s: %s ring of %#" B_PRIx32 " bytes says its entries "
			"take %#" B_PRIx32 "\n", fName, which, size, entries);
		return B_BAD_DATA;
	}
	uint32 blockSize = (size - entries) / 3;
	if (blockSize < 16 || blockSize % AFK_BLOCK_STEP != 0
		|| entries % blockSize != 0) {
		TRACE_ALWAYS("%s: %s ring: block size %#" B_PRIx32 "\n", fName, which,
			blockSize);
		return B_BAD_DATA;
	}
	ring.offset = offset;
	ring.block_size = blockSize;
	ring.size = entries;
	ring.valid = true;
	TRACE("%s: %s ring at %#" B_PRIx32 ": %#" B_PRIx32 " bytes of entries, "
		"blocks of %#" B_PRIx32 "\n", fName, which, offset, entries, blockSize);
	return B_OK;
}


status_t
AppleAFKEndpoint::HandleMessage(uint64 message)
{
	uint32 type = AFK_TYPE(message);
	switch (type) {
		case AFK_INIT:
			return fRTKit->Send(fEndpoint, AFK_MAKE(AFK_INIT_ACK, 0));

		case AFK_INIT_ACK:
			return B_OK;

		case AFK_GET_BUF:
		{
			status_t status = _AllocateBuffer(message);
			if (status != B_OK) {
				TRACE_ALWAYS("%s: no buffer of %#" B_PRIx32 " bytes: %s\n",
					fName, AFK_MESSAGE_SIZE(message), strerror(status));
				fFailed = true;
			}
			return status;
		}

		case AFK_INIT_RX:
		case AFK_INIT_TX:
		{
			Ring& ring = type == AFK_INIT_RX ? fRx : fTx;
			status_t status = _InitRing(ring, message,
				type == AFK_INIT_RX ? "receive" : "send");
			if (status != B_OK) {
				fFailed = true;
				return status;
			}
			if (fRx.valid && fTx.valid && !fRunning) {
				fRunning = true;
				fSequence = 0;
				return fRTKit->Send(fEndpoint, AFK_MAKE(AFK_START, 0));
			}
			return B_OK;
		}

		case AFK_INIT_UNKNOWN:
		case AFK_START_ACK:
			return B_OK;

		case AFK_RECV:
			return _Receive();

		case AFK_SHUTDOWN_ACK:
			fStopped = true;
			fRunning = false;
			fRx.valid = fTx.valid = false;
			TRACE("%s: stopped\n", fName);
			return B_OK;
	}

	TRACE_ALWAYS("%s: unknown message %#" B_PRIx64 "\n", fName, message);
	return B_OK;
}


status_t
AppleAFKEndpoint::_Receive()
{
	if (!fRx.valid) {
		TRACE_ALWAYS("%s: something received without a ring\n", fName);
		return B_OK;
	}
	const uint32 headerSize = sizeof(afk_entry_header);
	const uint32 base = fRx.offset + 3 * fRx.block_size;
	afk_barrier();
	uint32 readPointer = _Read32(fRx.offset + fRx.block_size);
	uint32 writePointer = _Read32(fRx.offset + 2 * fRx.block_size);
	afk_barrier();

	for (int32 count = 0; writePointer != readPointer && count < 256;
			count++) {
		if (readPointer >= fRx.size || writePointer >= fRx.size) {
			TRACE_ALWAYS("%s: ring pointers %#" B_PRIx32 "/%#" B_PRIx32
				" outside %#" B_PRIx32 "\n", fName, readPointer, writePointer,
				fRx.size);
			fFailed = true;
			return B_BAD_DATA;
		}
		afk_entry_header header;
		memcpy(&header, fBuffer + base + readPointer, headerSize);
		if (header.magic != AFK_MAGIC_AOP && header.magic != AFK_MAGIC_IOP) {
			TRACE_ALWAYS("%s: entry at %#" B_PRIx32 " has magic %#" B_PRIx32
				"\n", fName, readPointer, header.magic);
			fFailed = true;
			return B_BAD_DATA;
		}
		if (header.size > fRx.size - readPointer - headerSize) {
			// the entry did not fit before the end: it is at the start
			readPointer = 0;
			memcpy(&header, fBuffer + base, headerSize);
			if ((header.magic != AFK_MAGIC_AOP
					&& header.magic != AFK_MAGIC_IOP)
				|| header.size > fRx.size - headerSize) {
				TRACE_ALWAYS("%s: wrapped entry has magic %#" B_PRIx32
					", %" B_PRIu32 " bytes\n", fName, header.magic,
					header.size);
				fFailed = true;
				return B_BAD_DATA;
			}
		}

		size_t length = header.size;
		if (length > sizeof(fEntry)) {
			TRACE_ALWAYS("%s: entry of %" B_PRIuSIZE " bytes skipped\n", fName,
				length);
		} else {
			memcpy(fEntry, fBuffer + base + readPointer + headerSize, length);
			_HandleEntry(header.channel, header.type, fEntry, length);
		}

		readPointer = align_up(readPointer + headerSize + header.size,
			fRx.block_size) % fRx.size;
		afk_barrier();
		_Write32(fRx.offset + fRx.block_size, readPointer);
		afk_barrier();
		writePointer = _Read32(fRx.offset + 2 * fRx.block_size);
		afk_barrier();
	}
	return B_OK;
}


void
AppleAFKEndpoint::_HandleEntry(uint32 channel, uint32 type,
	const uint8* data, size_t length)
{
	if (length < sizeof(epic_header)) {
		TRACE_ALWAYS("%s: entry of %" B_PRIuSIZE " bytes on channel %" B_PRIu32
			"\n", fName, length, channel);
		return;
	}
	epic_header header;
	memcpy(&header, data, sizeof(header));
	data += sizeof(header);
	length -= sizeof(header);

	TRACE("%s: channel %" B_PRIu32 ", type %" B_PRIu32 ", category %#x, "
		"subtype %#x, tag %u, %" B_PRIuSIZE " bytes\n", fName, channel, type,
		header.category, header.subtype, header.tag, length);

	if (header.category == EPIC_CATEGORY_REPORT) {
		if (header.subtype == EPIC_SUBTYPE_STD_SERVICE
			&& length >= sizeof(epic_service_announce)) {
			epic_service_announce announce;
			memcpy(&announce, data, sizeof(announce));
			char name[sizeof(announce.name) + 1];
			memcpy(name, announce.name, sizeof(announce.name));
			name[sizeof(announce.name)] = '\0';
			TRACE("%s: service \"%s\" on channel %" B_PRIu32 "\n", fName, name,
				announce.channel);
			if (fServiceHook != NULL)
				fServiceHook(fHookCookie, fEndpoint, announce.channel, name);
			return;
		}
		if (fReportHook != NULL) {
			fReportHook(fHookCookie, fEndpoint, channel, header.subtype, data,
				length);
		}
		return;
	}

	if (header.category == EPIC_CATEGORY_REPLY) {
		if (header.subtype != EPIC_SUBTYPE_RETCODE
			&& header.subtype != EPIC_SUBTYPE_RETCODE_PAYLOAD
			&& header.subtype != EPIC_SUBTYPE_STRING) {
			TRACE_ALWAYS("%s: reply of subtype %#x\n", fName, header.subtype);
			return;
		}
		uint32 tag = header.tag;
		if (length < 4 || tag == 0 || tag > AFK_MAX_CALLS
			|| !fCalls[tag - 1].used) {
			TRACE_ALWAYS("%s: reply with tag %" B_PRIu32 " (%" B_PRIuSIZE
				" bytes) for no call\n", fName, tag, length);
			return;
		}
		CallSlot& call = fCalls[tag - 1];
		memcpy(&call.retcode, data, 4);
		call.output_length = min_c(length - 4, sizeof(call.output));
		memcpy(call.output, data + 4, call.output_length);
		call.done = true;
		return;
	}

	TRACE_ALWAYS("%s: message of category %#x, subtype %#x on channel %"
		B_PRIu32 "\n", fName, header.category, header.subtype, channel);
}


status_t
AppleAFKEndpoint::Call(uint32 channel, uint16 subtype, const void* data,
	size_t length, int32* _tag)
{
	if (!fRunning || !fTx.valid)
		return B_NO_INIT;

	int32 tag = 0;
	for (int32 i = 0; i < AFK_MAX_CALLS; i++) {
		if (!fCalls[i].used) {
			tag = i + 1;
			break;
		}
	}
	if (tag == 0)
		return B_BUSY;

	epic_header header;
	memset(&header, 0, sizeof(header));
	header.version = 2;
	header.sequence = fSequence;
	header.length = length;
	header.sub_version = 2;
	header.category = EPIC_CATEGORY_NOTIFY;
	header.subtype = subtype;
	header.tag = tag;

	afk_entry_header entry;
	entry.magic = AFK_MAGIC_IOP;
	entry.size = sizeof(header) + length;
	entry.channel = channel;
	entry.type = EPIC_TYPE_NOTIFY;

	const uint32 headerSize = sizeof(entry);
	const uint32 base = fTx.offset + 3 * fTx.block_size;
	afk_barrier();
	uint32 readPointer = _Read32(fTx.offset + fTx.block_size);
	uint32 writePointer = _Read32(fTx.offset + 2 * fTx.block_size);
	if (readPointer >= fTx.size || writePointer >= fTx.size)
		return B_BAD_DATA;

	// room: the entry in one piece, before the end or from the start, and
	// never so that the write pointer reaches the read pointer
	uint32 needed = align_up(headerSize + entry.size, fTx.block_size);
	uint32 start = writePointer;
	if (needed >= fTx.size)
		return B_BAD_VALUE;
	if (writePointer >= readPointer) {
		if (writePointer + headerSize + entry.size <= fTx.size) {
			// (the reader takes it from here: it fits)
			if ((writePointer + needed) % fTx.size == readPointer)
				return B_BUSY;
		} else {
			if (needed >= readPointer)
				return B_BUSY;
			start = 0;
		}
	} else if (writePointer + needed >= readPointer)
		return B_BUSY;

	// the header where the reader looks first; one that does not fit
	// there says "go to the start"
	memcpy(fBuffer + base + writePointer, &entry, headerSize);
	if (start != writePointer)
		memcpy(fBuffer + base + start, &entry, headerSize);
	memcpy(fBuffer + base + start + headerSize, &header, sizeof(header));
	if (length > 0) {
		memcpy(fBuffer + base + start + headerSize + sizeof(header), data,
			length);
	}
	writePointer = align_up(start + headerSize + entry.size, fTx.block_size)
		% fTx.size;
	afk_barrier();
	_Write32(fTx.offset + 2 * fTx.block_size, writePointer);
	afk_barrier();

	CallSlot& call = fCalls[tag - 1];
	call.used = true;
	call.done = false;
	call.retcode = 0;
	call.output_length = 0;

	status_t status = fRTKit->Send(fEndpoint,
		AFK_MAKE(AFK_SEND, writePointer));
	if (status != B_OK) {
		call.used = false;
		return status;
	}
	fSequence++;
	*_tag = tag;
	return B_OK;
}


bool
AppleAFKEndpoint::CallDone(int32 tag, uint32* _retcode, void* output,
	size_t* _outputLength)
{
	if (tag < 1 || tag > AFK_MAX_CALLS || !fCalls[tag - 1].used
		|| !fCalls[tag - 1].done) {
		return false;
	}
	CallSlot& call = fCalls[tag - 1];
	if (_retcode != NULL)
		*_retcode = call.retcode;
	if (output != NULL && _outputLength != NULL) {
		size_t length = min_c(*_outputLength, call.output_length);
		memcpy(output, call.output, length);
		*_outputLength = length;
	}
	call.used = false;
	call.done = false;
	return true;
}


void
AppleAFKEndpoint::CancelCall(int32 tag)
{
	// A reply that still comes finds no call and is logged.
	if (tag >= 1 && tag <= AFK_MAX_CALLS)
		fCalls[tag - 1].used = false;
}
