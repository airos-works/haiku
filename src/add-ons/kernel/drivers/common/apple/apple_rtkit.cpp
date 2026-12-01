/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The mailbox registers and the RTKit protocol follow m1n1 (src/asc.c,
 * src/rtkit.c; MIT) and OpenBSD (aplmbox(4), arm64/dev/rtkit.c; ISC).
 */


#include "apple_rtkit.h"

#include <stdio.h>
#include <string.h>

#include <KernelExport.h>

#include <arch/atomic.h>
#include <vm/vm.h>


#define TRACE_ALWAYS(x...)	dprintf("apple rtkit: " x)


// the coprocessor's CPU control register
#define ASC_CPU_CONTROL			0x44
#define  ASC_CPU_CONTROL_RUN	(1 << 4)
#define ASC_CPU_SIZE			0x4000

// the mailbox: "A2I" is main CPU to coprocessor, "I2A" the way back
#define MBOX_A2I_CONTROL		0x110
#define MBOX_I2A_CONTROL		0x114
#define  MBOX_CONTROL_FULL		(1 << 16)
#define  MBOX_CONTROL_EMPTY		(1 << 17)
#define MBOX_A2I_SEND0			0x800
#define MBOX_A2I_SEND1			0x808
#define MBOX_I2A_RECV0			0x830
#define MBOX_I2A_RECV1			0x838
#define MBOX_SIZE				0x4000

// system endpoints
#define EP_MANAGEMENT			0
#define EP_CRASHLOG				1
#define EP_SYSLOG				2
#define EP_DEBUG				3
#define EP_IOREPORT				4
#define EP_OSLOG				8
#define EP_FIRST_APPLICATION	32

// every message of a system endpoint has its type here
#define MSG_TYPE(message)		(((message) >> 52) & 0xff)
#define MSG_MAKE(type, data)	(((uint64)(type) << 52) | (data))

// management endpoint
#define MGMT_HELLO				1
#define MGMT_HELLO_ACK			2
#define MGMT_START_ENDPOINT		5
#define  MGMT_START_ENDPOINT_FLAG	(1 << 1)
#define MGMT_COPROCESSOR_POWER	6
#define MGMT_COPROCESSOR_POWER_ACK	7
#define MGMT_ENDPOINT_MAP		8
#define  MGMT_ENDPOINT_MAP_LAST	(1ULL << 51)
#define  MGMT_ENDPOINT_MAP_MORE	(1ULL << 0)
#define MGMT_MAIN_POWER			0xb
#define MGMT_MAIN_POWER_ACK		0xb

// the protocol versions this talks
#define RTKIT_MIN_VERSION		11
#define RTKIT_MAX_VERSION		12

// power states
#define POWER_OFF				0x00
#define POWER_SLEEP				0x01
#define POWER_QUIESCED			0x10
#define POWER_ON				0x20
#define POWER_INIT				0x220
	// asked for to wake the firmware up; it answers with POWER_ON

// crash log, syslog and I/O report endpoints: the firmware asks for a buffer
#define MSG_BUFFER_REQUEST		1
#define  BUFFER_REQUEST_PAGES(message)		(((message) >> 44) & 0xff)
#define  BUFFER_REQUEST_ADDRESS(message)	((message) & 0x3ffffffffffULL)
#define MSG_SYSLOG_LOG			5
#define MSG_SYSLOG_INIT			8
#define MSG_IOREPORT_UNKNOWN1	8
#define MSG_IOREPORT_UNKNOWN2	0xc

#define RTKIT_PAGE_SIZE			4096
#define RTKIT_BUFFER_ALIGNMENT	16384
	// the coprocessors' own page size

#define SEND_TIMEOUT			200000
#define HELLO_TIMEOUT			2000000
#define POWER_TIMEOUT			5000000

struct syslog_entry {
	uint32	header;
	uint32	unknown;
	char	context[24];
	char	message[];
};

struct crashlog_header {
	uint32	type;
	uint32	version;
	uint32	total_size;
	uint32	flags;
	uint8	padding[16];
};

struct crashlog_entry {
	uint32	type;
	uint32	padding;
	uint32	flags;
	uint32	length;
	uint8	payload[];
};

#define CRASHLOG_HEADER			0x434c4845	// 'CLHE'
#define CRASHLOG_STRING			0x43737472	// 'Cstr'


AppleRTKitMemory::~AppleRTKitMemory()
{
}


AppleRTKit::AppleRTKit(const char* name)
	:
	fCPUArea(-1),
	fCPU(NULL),
	fMailboxArea(-1),
	fMailbox(NULL),
	fMemory(NULL),
	fCoprocessorPower(POWER_OFF),
	fMainPower(POWER_OFF),
	fEndpoints(0),
	fCrashed(false),
	fHandler(NULL),
	fHandlerCookie(NULL),
	fLogEntries(0),
	fLogEntrySize(0)
{
	strlcpy(fName, name, sizeof(fName));
	memset(&fLogBuffer, 0, sizeof(fLogBuffer));
	memset(&fCrashBuffer, 0, sizeof(fCrashBuffer));
	memset(&fReportBuffer, 0, sizeof(fReportBuffer));
	fLogBuffer.area = fCrashBuffer.area = fReportBuffer.area = -1;
}


AppleRTKit::~AppleRTKit()
{
	// The firmware may still write to its buffers unless it was put to
	// sleep: they are only given back by Sleep(), and leak otherwise.
	if (fCPUArea >= 0)
		delete_area(fCPUArea);
	if (fMailboxArea >= 0)
		delete_area(fMailboxArea);
}


status_t
AppleRTKit::Init(phys_addr_t cpuControl, phys_addr_t mailbox,
	AppleRTKitMemory* memory)
{
	fMemory = memory;

	void* address;
	fCPUArea = map_physical_memory("apple rtkit cpu", cpuControl,
		ASC_CPU_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (fCPUArea < 0)
		return fCPUArea;
	fCPU = (volatile uint32*)address;

	fMailboxArea = map_physical_memory("apple rtkit mailbox", mailbox,
		MBOX_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (fMailboxArea < 0)
		return fMailboxArea;
	fMailbox = (volatile uint8*)address;
	return B_OK;
}


bool
AppleRTKit::IsRunning() const
{
	return (fCPU[ASC_CPU_CONTROL / 4] & ASC_CPU_CONTROL_RUN) != 0;
}


//	#pragma mark - mailbox


bool
AppleRTKit::_Receive(uint64& message, uint32& endpoint)
{
	if ((*(volatile uint32*)(fMailbox + MBOX_I2A_CONTROL)
			& MBOX_CONTROL_EMPTY) != 0) {
		return false;
	}
	message = *(volatile uint64*)(fMailbox + MBOX_I2A_RECV0);
	endpoint = (uint32)*(volatile uint64*)(fMailbox + MBOX_I2A_RECV1);
	return true;
}


status_t
AppleRTKit::_Send(uint32 endpoint, uint64 message)
{
	bigtime_t deadline = system_time() + SEND_TIMEOUT;
	while ((*(volatile uint32*)(fMailbox + MBOX_A2I_CONTROL)
			& MBOX_CONTROL_FULL) != 0) {
		if (system_time() > deadline) {
			TRACE_ALWAYS("%s: the mailbox stays full: is the coprocessor "
				"stuck?\n", fName);
			return B_TIMED_OUT;
		}
		spin(10);
	}

	// whatever the message points to has to be in memory before it
	memory_write_barrier();
	*(volatile uint64*)(fMailbox + MBOX_A2I_SEND0) = message;
	*(volatile uint64*)(fMailbox + MBOX_A2I_SEND1) = endpoint;
	return B_OK;
}


status_t
AppleRTKit::_SendManagement(uint32 type, uint64 data)
{
	return _Send(EP_MANAGEMENT, MSG_MAKE(type, data));
}


//	#pragma mark - protocol


status_t
AppleRTKit::_HandleManagement(uint64 message)
{
	switch (MSG_TYPE(message)) {
		case MGMT_HELLO:
		{
			uint32 minVersion = message & 0xffff;
			uint32 maxVersion = (message >> 16) & 0xffff;
			if (minVersion > RTKIT_MAX_VERSION
				|| maxVersion < RTKIT_MIN_VERSION) {
				TRACE_ALWAYS("%s: the firmware talks RTKit %" B_PRIu32 " to %"
					B_PRIu32 ", this driver %d to %d\n", fName, minVersion,
					maxVersion, RTKIT_MIN_VERSION, RTKIT_MAX_VERSION);
				return B_NOT_SUPPORTED;
			}
			uint32 version = min_c(RTKIT_MAX_VERSION, maxVersion);
			TRACE_ALWAYS("%s: RTKit protocol version %" B_PRIu32 "\n", fName,
				version);
			return _SendManagement(MGMT_HELLO_ACK,
				version | ((uint64)version << 16));
		}

		case MGMT_ENDPOINT_MAP:
		{
			// 32 endpoints per message
			uint32 base = (message >> 32) & 0x7;
			uint32 bitmap = (uint32)message;
			if (base < 2)
				fEndpoints |= (uint64)bitmap << (base * 32);
			bool last = (message & MGMT_ENDPOINT_MAP_LAST) != 0;

			status_t status = _SendManagement(MGMT_ENDPOINT_MAP,
				((uint64)base << 32)
					| (last ? MGMT_ENDPOINT_MAP_LAST : MGMT_ENDPOINT_MAP_MORE));
			if (status != B_OK || !last)
				return status;

			// The firmware only goes on once its system endpoints have been
			// started. The others belong to whoever uses the coprocessor.
			TRACE_ALWAYS("%s: endpoints %#" B_PRIx64 "\n", fName, fEndpoints);
			static const uint8 kSystemEndpoints[] = {
				EP_DEBUG, EP_CRASHLOG, EP_SYSLOG, EP_IOREPORT, EP_OSLOG
			};
			for (size_t i = 0; i < B_COUNT_OF(kSystemEndpoints); i++) {
				uint32 endpoint = kSystemEndpoints[i];
				if ((fEndpoints & (1ULL << endpoint)) == 0)
					continue;
				status = _SendManagement(MGMT_START_ENDPOINT,
					((uint64)endpoint << 32) | MGMT_START_ENDPOINT_FLAG);
				if (status != B_OK)
					return status;
			}
			return B_OK;
		}

		case MGMT_COPROCESSOR_POWER_ACK:
			fCoprocessorPower = message & 0xffff;
			return B_OK;

		case MGMT_MAIN_POWER_ACK:
			fMainPower = message & 0xffff;
			return B_OK;

		default:
			TRACE_ALWAYS("%s: unknown management message %#" B_PRIx64 "\n",
				fName, message);
			return B_OK;
	}
}


/*!	The firmware asks for \a pages of memory for its log, its crash report or
	its I/O statistics, and waits for the answer.
*/
status_t
AppleRTKit::_HandleBufferRequest(uint32 endpoint, uint64 message,
	Buffer& buffer)
{
	size_t pages = BUFFER_REQUEST_PAGES(message);
	uint64 address = BUFFER_REQUEST_ADDRESS(message);
	if (address != 0) {
		// A buffer the firmware brought along: coprocessors behind an IOMMU
		// do that, and nothing here reads those yet.
		TRACE_ALWAYS("%s: endpoint %" B_PRIu32 " has its own buffer at %#"
			B_PRIx64 "\n", fName, endpoint, address);
		return B_OK;
	}
	if (pages == 0 || buffer.area >= 0 || fMemory == NULL)
		return B_BAD_DATA;

	size_t size = ROUNDUP(pages * RTKIT_PAGE_SIZE, RTKIT_BUFFER_ALIGNMENT);
	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.alignment = RTKIT_BUFFER_ALIGNMENT;
	void* virtualAddress;
	area_id area = create_area_etc(B_SYSTEM_TEAM, "apple rtkit buffer", size,
		B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0, 0,
		&virtualRestrictions, &physicalRestrictions, &virtualAddress);
	if (area < 0)
		return area;
	physical_entry entry;
	status_t status = get_memory_map(virtualAddress, size, &entry, 1);
	uint64 deviceAddress = 0;
	if (status == B_OK)
		status = fMemory->Map(entry.address, size, &deviceAddress);
	if (status != B_OK) {
		delete_area(area);
		return status;
	}

	buffer.area = area;
	buffer.address = (uint8*)virtualAddress;
	buffer.physical_address = entry.address;
	buffer.size = size;

	return _Send(endpoint, MSG_MAKE(MSG_BUFFER_REQUEST,
		((uint64)pages << 44) | deviceAddress));
}


void
AppleRTKit::_PrintLogEntry(uint64 message)
{
	size_t stride = sizeof(syslog_entry) + fLogEntrySize;
	size_t index = message & 0xff;
	if (fLogBuffer.area < 0 || fLogEntrySize == 0 || index >= fLogEntries
		|| (index + 1) * stride > fLogBuffer.size) {
		return;
	}
	const syslog_entry* entry
		= (const syslog_entry*)(fLogBuffer.address + index * stride);
	memory_full_barrier();

	char context[sizeof(entry->context) + 1];
	strlcpy(context, entry->context, sizeof(context));
	char text[256];
	strlcpy(text, entry->message, min_c(sizeof(text), fLogEntrySize + 1));
	size_t length = strlen(text);
	while (length > 0 && (text[length - 1] == '\n' || text[length - 1] == '\r'
			|| text[length - 1] == ' ')) {
		text[--length] = '\0';
	}
	TRACE_ALWAYS("%s: firmware log: [%s] %s\n", fName, context, text);
}


void
AppleRTKit::_PrintCrashReport()
{
	TRACE_ALWAYS("%s: the firmware has crashed\n", fName);
	memory_full_barrier();
	const crashlog_header* header
		= (const crashlog_header*)fCrashBuffer.address;
	if (fCrashBuffer.area < 0 || header->type != CRASHLOG_HEADER) {
		TRACE_ALWAYS("%s: no crash report\n", fName);
		return;
	}

	size_t offset = sizeof(crashlog_header);
	while (offset + sizeof(crashlog_entry) <= fCrashBuffer.size) {
		const crashlog_entry* entry
			= (const crashlog_entry*)(fCrashBuffer.address + offset);
		if (entry->type == CRASHLOG_HEADER
			|| entry->length < sizeof(crashlog_entry)
			|| entry->length > fCrashBuffer.size - offset) {
			break;
		}
		if (entry->type == CRASHLOG_STRING
			&& entry->length > sizeof(crashlog_entry) + 4) {
			// lines of text after a number
			char text[512];
			size_t length = min_c(sizeof(text),
				entry->length - sizeof(crashlog_entry) - 4 + 1);
			strlcpy(text, (const char*)entry->payload + 4, length);
			char* line = text;
			while (line != NULL && *line != '\0') {
				char* end = strchr(line, '\n');
				if (end != NULL)
					*end++ = '\0';
				TRACE_ALWAYS("%s: crash: %s\n", fName, line);
				line = end;
			}
		} else {
			TRACE_ALWAYS("%s: crash report entry %#" B_PRIx32 ", %" B_PRIu32
				" bytes\n", fName, entry->type, entry->length);
		}
		offset += entry->length;
	}
}


status_t
AppleRTKit::_Handle(uint32 endpoint, uint64 message)
{
	uint32 type = MSG_TYPE(message);
	switch (endpoint) {
		case EP_MANAGEMENT:
			return _HandleManagement(message);

		case EP_CRASHLOG:
			if (type != MSG_BUFFER_REQUEST)
				break;
			if (fCrashBuffer.area < 0)
				return _HandleBufferRequest(endpoint, message, fCrashBuffer);
			// asking a second time is how the firmware says it crashed
			fCrashed = true;
			_PrintCrashReport();
			return B_DEV_NOT_READY;

		case EP_SYSLOG:
			if (type == MSG_BUFFER_REQUEST)
				return _HandleBufferRequest(endpoint, message, fLogBuffer);
			if (type == MSG_SYSLOG_INIT) {
				fLogEntries = message & 0xffff;
				fLogEntrySize = (message >> 24) & 0xffff;
				return B_OK;
			}
			if (type == MSG_SYSLOG_LOG) {
				_PrintLogEntry(message);
				// the firmware waits for its message to come back
				return _Send(endpoint, message);
			}
			break;

		case EP_IOREPORT:
			if (type == MSG_BUFFER_REQUEST)
				return _HandleBufferRequest(endpoint, message, fReportBuffer);
			// of unknown meaning, and have to be sent back
			if (type == MSG_IOREPORT_UNKNOWN1 || type == MSG_IOREPORT_UNKNOWN2)
				return _Send(endpoint, message);
			break;

		default:
			if (endpoint >= EP_FIRST_APPLICATION && fHandler != NULL) {
				fHandler(fHandlerCookie, endpoint, message);
				return B_OK;
			}
			break;
	}

	TRACE_ALWAYS("%s: unhandled message %#" B_PRIx64 " for endpoint %" B_PRIu32
		"\n", fName, message, endpoint);
	return B_OK;
}


status_t
AppleRTKit::StartEndpoint(uint32 endpoint)
{
	if (endpoint < EP_FIRST_APPLICATION || endpoint >= 64)
		return B_BAD_VALUE;
	if ((fEndpoints & (1ULL << endpoint)) == 0) {
		TRACE_ALWAYS("%s: the firmware has no endpoint %" B_PRIu32 "\n", fName,
			endpoint);
		return B_NAME_NOT_FOUND;
	}
	return _SendManagement(MGMT_START_ENDPOINT,
		((uint64)endpoint << 32) | MGMT_START_ENDPOINT_FLAG);
}


status_t
AppleRTKit::Send(uint32 endpoint, uint64 message)
{
	if (fCrashed)
		return B_DEV_NOT_READY;
	if (fMailbox == NULL)
		return B_NO_INIT;
	return _Send(endpoint, message);
}


void
AppleRTKit::SetHandler(apple_rtkit_handler handler, void* cookie)
{
	fHandler = handler;
	fHandlerCookie = cookie;
}


status_t
AppleRTKit::Poll()
{
	if (fCrashed)
		return B_DEV_NOT_READY;
	if (fMailbox == NULL)
		return B_NO_INIT;

	uint64 message;
	uint32 endpoint;
	while (_Receive(message, endpoint)) {
		status_t status = _Handle(endpoint, message);
		if (status != B_OK) {
			if (!fCrashed) {
				TRACE_ALWAYS("%s: message %#" B_PRIx64 " for endpoint %"
					B_PRIu32 ": %s\n", fName, message, endpoint,
					strerror(status));
			}
			return status;
		}
	}
	return B_OK;
}


status_t
AppleRTKit::_WaitFor(uint16& state, uint16 wanted, bigtime_t timeout)
{
	bigtime_t deadline = system_time() + timeout;
	while (true) {
		status_t status = Poll();
		if (status != B_OK)
			return status;
		if (state == wanted)
			return B_OK;
		if (system_time() > deadline)
			return B_TIMED_OUT;
		snooze(100);
	}
}


status_t
AppleRTKit::Boot()
{
	if (fMailbox == NULL)
		return B_NO_INIT;

	fCoprocessorPower = POWER_OFF;
	fMainPower = POWER_OFF;
	fEndpoints = 0;
	fCrashed = false;

	fCPU[ASC_CPU_CONTROL / 4] |= ASC_CPU_CONTROL_RUN;

	// Wakes the firmware up. It says hello, lists its endpoints, asks for its
	// buffers once those are started, and then reports its power state:
	// _HandleManagement() answers each step.
	status_t status = _SendManagement(MGMT_COPROCESSOR_POWER, POWER_INIT);
	if (status != B_OK)
		return status;

	bigtime_t deadline = system_time() + HELLO_TIMEOUT;
	uint64 message;
	uint32 endpoint;
	while (!_Receive(message, endpoint)) {
		if (system_time() > deadline) {
			TRACE_ALWAYS("%s: the firmware does not say hello\n", fName);
			return B_TIMED_OUT;
		}
		snooze(100);
	}
	if (endpoint != EP_MANAGEMENT || MSG_TYPE(message) != MGMT_HELLO) {
		TRACE_ALWAYS("%s: expected a hello, got %#" B_PRIx64 " for endpoint %"
			B_PRIu32 "\n", fName, message, endpoint);
		return B_BAD_DATA;
	}
	status = _Handle(endpoint, message);
	if (status != B_OK)
		return status;

	status = _WaitFor(fCoprocessorPower, POWER_ON, POWER_TIMEOUT);
	if (status != B_OK) {
		TRACE_ALWAYS("%s: the firmware did not come up: %s (power state %#x)\n",
			fName, strerror(status), fCoprocessorPower);
		return status;
	}

	// the firmware starts to log once it knows the main CPU is up
	status = _SendManagement(MGMT_MAIN_POWER, POWER_ON);
	if (status == B_OK)
		status = _WaitFor(fMainPower, POWER_ON, POWER_TIMEOUT);
	if (status != B_OK) {
		TRACE_ALWAYS("%s: main CPU power state not taken: %s\n", fName,
			strerror(status));
	}
	return status;
}


void
AppleRTKit::_FreeBuffer(Buffer& buffer)
{
	if (buffer.area < 0)
		return;
	if (fMemory != NULL)
		fMemory->Unmap(buffer.physical_address, buffer.size);
	delete_area(buffer.area);
	buffer.area = -1;
	buffer.address = NULL;
}


status_t
AppleRTKit::Sleep()
{
	if (fMailbox == NULL)
		return B_NO_INIT;

	status_t status = B_DEV_NOT_READY;
	if (!fCrashed) {
		// the main CPU's state first: a restart does not work otherwise
		status = _SendManagement(MGMT_MAIN_POWER, POWER_QUIESCED);
		if (status == B_OK)
			status = _WaitFor(fMainPower, POWER_QUIESCED, POWER_TIMEOUT);
		if (status == B_OK)
			status = _SendManagement(MGMT_COPROCESSOR_POWER, POWER_SLEEP);
		if (status == B_OK)
			status = _WaitFor(fCoprocessorPower, POWER_SLEEP, POWER_TIMEOUT);
		if (status != B_OK) {
			TRACE_ALWAYS("%s: the firmware did not go to sleep: %s\n", fName,
				strerror(status));
		}
	}

	fCPU[ASC_CPU_CONTROL / 4] &= ~ASC_CPU_CONTROL_RUN;

	// with its CPU stopped the firmware is done with the buffers
	_FreeBuffer(fLogBuffer);
	_FreeBuffer(fCrashBuffer);
	_FreeBuffer(fReportBuffer);
	fLogEntries = 0;
	fLogEntrySize = 0;
	return status;
}
