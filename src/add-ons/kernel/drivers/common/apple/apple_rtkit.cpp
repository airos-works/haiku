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

// the oslog endpoint has a format of its own: type in bits 56 to 63, size in
// bytes in 36 to 55, the address in pages in 0 to 35
#define OSLOG_TYPE(message)			((message) >> 56)
#define OSLOG_SIZE(message)			(((message) >> 36) & 0xfffff)
#define OSLOG_ADDRESS(message)		(((message) & 0xfffffffffULL) << 12)
#define OSLOG_BUFFER_REQUEST		1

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


status_t
AppleRTKitMemory::Lookup(uint64 deviceAddress, size_t size,
	phys_addr_t* _address)
{
	return B_UNSUPPORTED;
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
	fQueueHead(0),
	fQueueCount(0),
	fQueueLost(0),
	fInterruptMessages(0),
	fQueueSem(-1),
	fVector(-1),
	fLogEntries(0),
	fLogEntrySize(0),
	fHaveCrashBuffer(false),
	fMainPowerAtMap(false),
	fTrace(false)
{
	strlcpy(fName, name, sizeof(fName));
	memset(&fLogBuffer, 0, sizeof(fLogBuffer));
	memset(&fCrashBuffer, 0, sizeof(fCrashBuffer));
	memset(&fReportBuffer, 0, sizeof(fReportBuffer));
	memset(&fOSLogBuffer, 0, sizeof(fOSLogBuffer));
	fLogBuffer.area = fCrashBuffer.area = fReportBuffer.area
		= fOSLogBuffer.area = -1;
	B_INITIALIZE_SPINLOCK(&fQueueLock);
}


AppleRTKit::~AppleRTKit()
{
	DisableInterrupt();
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
AppleRTKit::_ReadMailbox(uint64& message, uint32& endpoint)
{
	if ((*(volatile uint32*)(fMailbox + MBOX_I2A_CONTROL)
			& MBOX_CONTROL_EMPTY) != 0) {
		return false;
	}
	message = *(volatile uint64*)(fMailbox + MBOX_I2A_RECV0);
	endpoint = (uint32)*(volatile uint64*)(fMailbox + MBOX_I2A_RECV1);
	return true;
}


/*!	The next message, in the order it came: what the interrupt handler has
	queued first, then the mailbox.
*/
bool
AppleRTKit::_Receive(uint64& message, uint32& endpoint)
{
	// (what the interrupt handler queued is taken after DisableInterrupt(),
	// too)
	if (fVector < 0 && fQueueCount == 0)
		return _ReadMailbox(message, endpoint);

	cpu_status state = disable_interrupts();
	acquire_spinlock(&fQueueLock);
	bool found = false;
	if (fQueueCount > 0) {
		const Message& queued = fQueue[fQueueHead];
		message = queued.message;
		endpoint = queued.endpoint;
		fQueueHead = (fQueueHead + 1) % B_COUNT_OF(fQueue);
		fQueueCount--;
		found = true;
	} else
		found = _ReadMailbox(message, endpoint);
	release_spinlock(&fQueueLock);
	restore_interrupts(state);
	return found;
}


int32
AppleRTKit::_HandleInterrupt(void* data)
{
	AppleRTKit* rtkit = (AppleRTKit*)data;
	int32 received = 0;
	acquire_spinlock(&rtkit->fQueueLock);
	while (true) {
		if (rtkit->fQueueCount == B_COUNT_OF(rtkit->fQueue)) {
			// Nobody takes them: the oldest goes. The interrupt is a
			// level and would come back at once while the mailbox is full.
			rtkit->fQueueHead = (rtkit->fQueueHead + 1)
				% B_COUNT_OF(rtkit->fQueue);
			rtkit->fQueueCount--;
			rtkit->fQueueLost++;
		}
		uint32 index = (rtkit->fQueueHead + rtkit->fQueueCount)
			% B_COUNT_OF(rtkit->fQueue);
		Message& queued = rtkit->fQueue[index];
		if (!rtkit->_ReadMailbox(queued.message, queued.endpoint))
			break;
		rtkit->fQueueCount++;
		rtkit->fInterruptMessages++;
		received++;
	}
	release_spinlock(&rtkit->fQueueLock);
	if (received == 0)
		return B_UNHANDLED_INTERRUPT;
	release_sem_etc(rtkit->fQueueSem, 1, B_DO_NOT_RESCHEDULE);
	return B_INVOKE_SCHEDULER;
}


status_t
AppleRTKit::EnableInterrupt(uint32 vector)
{
	if (fMailbox == NULL)
		return B_NO_INIT;
	if (fVector >= 0)
		return B_OK;
	fQueueSem = create_sem(0, "apple rtkit mailbox");
	if (fQueueSem < 0)
		return fQueueSem;
	fVector = vector;
	status_t status = install_io_interrupt_handler(vector, &_HandleInterrupt,
		this, 0);
	if (status != B_OK) {
		fVector = -1;
		delete_sem(fQueueSem);
		fQueueSem = -1;
	}
	return status;
}


void
AppleRTKit::DisableInterrupt()
{
	if (fVector < 0)
		return;
	remove_io_interrupt_handler(fVector, &_HandleInterrupt, this);
	// what was queued stays, and is taken by the next Poll()
	cpu_status state = disable_interrupts();
	acquire_spinlock(&fQueueLock);
	int32 vector = fVector;
	fVector = -1;
	release_spinlock(&fQueueLock);
	restore_interrupts(state);
	(void)vector;
	delete_sem(fQueueSem);
	fQueueSem = -1;
}


bool
AppleRTKit::HasReceived()
{
	if (fMailbox == NULL)
		return false;
	return fQueueCount > 0
		|| (*(volatile uint32*)(fMailbox + MBOX_I2A_CONTROL)
			& MBOX_CONTROL_EMPTY) == 0;
}


void
AppleRTKit::Wake()
{
	if (fQueueSem >= 0)
		release_sem_etc(fQueueSem, 1, B_DO_NOT_RESCHEDULE);
}


status_t
AppleRTKit::WaitForMessage(bigtime_t timeout)
{
	if (fVector < 0) {
		snooze(min_c(timeout, 1000));
		return B_OK;
	}
	status_t status = acquire_sem_etc(fQueueSem, 1, B_RELATIVE_TIMEOUT,
		timeout);
	// one release may stand for many messages, and Poll() takes them all
	int32 count;
	if (status == B_OK && get_sem_count(fQueueSem, &count) == B_OK
		&& count > 0) {
		acquire_sem_etc(fQueueSem, count, B_RELATIVE_TIMEOUT, 0);
	}
	return status;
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

	if (fTrace) {
		TRACE_ALWAYS("%s: -> %#" B_PRIx64 " endpoint %" B_PRIu32 "\n", fName,
			message, endpoint);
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
			if (fMainPowerAtMap) {
				// A firmware that starts by itself (BootStarted()) waits
				// for the main CPU's "on" here, as m1n1 sends it.
				return _SendManagement(MGMT_MAIN_POWER, POWER_ON);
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
		// A buffer the firmware brought along (coprocessors behind an IOMMU
		// do that): mapped if the owner knows where it is, and never
		// answered.
		phys_addr_t physical = 0;
		status_t status = B_UNSUPPORTED;
		size_t size = ROUNDUP(pages * RTKIT_PAGE_SIZE, B_PAGE_SIZE);
		if (fMemory != NULL && buffer.area < 0 && pages != 0)
			status = fMemory->Lookup(address, size, &physical);
		if (status == B_OK) {
			phys_addr_t base = ROUNDDOWN(physical, B_PAGE_SIZE);
			void* mapped;
			area_id area = map_physical_memory("apple rtkit firmware buffer",
				base, ROUNDUP(physical + size, B_PAGE_SIZE) - base,
				B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &mapped);
			if (area >= 0) {
				buffer.area = area;
				buffer.address = (uint8*)mapped + (physical - base);
				buffer.physical_address = physical;
				buffer.size = size;
				buffer.borrowed = true;
			} else
				status = area;
		}
		TRACE_ALWAYS("%s: endpoint %" B_PRIu32 " brought its own buffer at %#"
			B_PRIx64 " (%" B_PRIuSIZE " pages)%s%s\n", fName, endpoint,
			address, pages, status == B_OK ? ", mapped" : ": ",
			status == B_OK ? "" : strerror(status));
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
	buffer.borrowed = false;

	// the address field has 44 bits: a GPU's kernel half address
	// (0xffffffae00000000) goes without its upper bits, as Linux sends it
	return _Send(endpoint, MSG_MAKE(MSG_BUFFER_REQUEST,
		((uint64)pages << 44) | (deviceAddress & ((1ULL << 44) - 1))));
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
	if (fTrace) {
		TRACE_ALWAYS("%s: <- %#" B_PRIx64 " endpoint %" B_PRIu32 "\n", fName,
			message, endpoint);
	}
	switch (endpoint) {
		case EP_MANAGEMENT:
			return _HandleManagement(message);

		case EP_CRASHLOG:
			if (type != MSG_BUFFER_REQUEST)
				break;
			if (!fHaveCrashBuffer) {
				// mapped here or not, the firmware has one now
				fHaveCrashBuffer = true;
				return _HandleBufferRequest(endpoint, message, fCrashBuffer);
			}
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

		case EP_OSLOG:
			return _HandleOSLog(message);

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


/*!	The oslog endpoint asks for its buffer in a format of its own. One the
	firmware brought along is not answered (as for the other endpoints).
*/
status_t
AppleRTKit::_HandleOSLog(uint64 message)
{
	if (OSLOG_TYPE(message) != OSLOG_BUFFER_REQUEST) {
		TRACE_ALWAYS("%s: oslog message %#" B_PRIx64 "\n", fName, message);
		return B_OK;
	}
	size_t size = OSLOG_SIZE(message);
	uint64 address = OSLOG_ADDRESS(message);
	if (address != 0) {
		TRACE_ALWAYS("%s: oslog brought its own buffer at %#" B_PRIx64 " (%"
			B_PRIuSIZE " bytes)\n", fName, address, size);
		return B_OK;
	}
	if (size == 0 || fOSLogBuffer.area >= 0 || fMemory == NULL)
		return B_BAD_DATA;

	size_t allocated = ROUNDUP(size, RTKIT_BUFFER_ALIGNMENT);
	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.alignment = RTKIT_BUFFER_ALIGNMENT;
	void* virtualAddress;
	area_id area = create_area_etc(B_SYSTEM_TEAM, "apple rtkit oslog",
		allocated, B_CONTIGUOUS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0,
		0, &virtualRestrictions, &physicalRestrictions, &virtualAddress);
	if (area < 0)
		return area;
	physical_entry entry;
	status_t status = get_memory_map(virtualAddress, allocated, &entry, 1);
	uint64 deviceAddress = 0;
	if (status == B_OK)
		status = fMemory->Map(entry.address, allocated, &deviceAddress);
	if (status != B_OK) {
		delete_area(area);
		return status;
	}
	fOSLogBuffer.area = area;
	fOSLogBuffer.address = (uint8*)virtualAddress;
	fOSLogBuffer.physical_address = entry.address;
	fOSLogBuffer.size = allocated;
	fOSLogBuffer.borrowed = false;
	return _Send(EP_OSLOG, ((uint64)OSLOG_BUFFER_REQUEST << 56)
		| ((uint64)size << 36) | (deviceAddress >> 12));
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


status_t
AppleRTKit::BootStarted()
{
	if (fMailbox == NULL)
		return B_NO_INIT;
	if (!IsRunning())
		return B_NOT_ALLOWED;

	fCoprocessorPower = POWER_OFF;
	fMainPower = POWER_OFF;
	fEndpoints = 0;
	fCrashed = false;

	// No "init": the firmware says hello by itself once its CPU runs, and
	// lists its endpoints; the main CPU's "on" goes with the answer to the
	// list (_HandleManagement()), and both sides report "on".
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
	fMainPowerAtMap = true;
	status_t status = _Handle(endpoint, message);
	if (status == B_OK)
		status = _WaitFor(fMainPower, POWER_ON, POWER_TIMEOUT);
	if (status == B_OK)
		status = _WaitFor(fCoprocessorPower, POWER_ON, POWER_TIMEOUT);
	fMainPowerAtMap = false;
	if (status != B_OK) {
		TRACE_ALWAYS("%s: the firmware did not come up: %s (power states %#x/"
			"%#x)\n", fName, strerror(status), fCoprocessorPower, fMainPower);
	}
	return status;
}


void
AppleRTKit::_FreeBuffer(Buffer& buffer)
{
	if (buffer.area < 0)
		return;
	if (fMemory != NULL && !buffer.borrowed)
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
	_FreeBuffer(fOSLogBuffer);
	fHaveCrashBuffer = false;
	fLogEntries = 0;
	fLogEntrySize = 0;
	return status;
}


status_t
AppleRTKit::_SetPowerState(uint32 type, uint16& state, uint16 wanted)
{
	status_t status = _SendManagement(type, wanted);
	if (status == B_OK)
		status = _WaitFor(state, wanted, POWER_TIMEOUT);
	return status;
}


status_t
AppleRTKit::Quiesce()
{
	if (fMailbox == NULL)
		return B_NO_INIT;
	if (fCrashed)
		return B_DEV_NOT_READY;

	// the main CPU's state first: a restart does not work otherwise
	status_t status = _SetPowerState(MGMT_MAIN_POWER, fMainPower,
		POWER_QUIESCED);
	if (status == B_OK) {
		status = _SetPowerState(MGMT_COPROCESSOR_POWER, fCoprocessorPower,
			POWER_QUIESCED);
	}
	if (status != B_OK) {
		TRACE_ALWAYS("%s: the firmware did not quiesce: %s (power states %#x,"
			" %#x)\n", fName, strerror(status), fMainPower, fCoprocessorPower);
	}
	// Woken again, the firmware asks for all of its buffers anew (Linux
	// gives them back here too); its CPU runs on but no longer uses them.
	if (status == B_OK) {
		_FreeBuffer(fLogBuffer);
		_FreeBuffer(fCrashBuffer);
		_FreeBuffer(fReportBuffer);
		_FreeBuffer(fOSLogBuffer);
		fHaveCrashBuffer = false;
		fLogEntries = 0;
		fLogEntrySize = 0;
	}
	return status;
}
