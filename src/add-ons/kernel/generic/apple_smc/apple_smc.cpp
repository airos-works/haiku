/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The protocol follows m1n1 (src/smc.c; MIT) and OpenBSD's aplsmc(4) (ISC).
 */


/*!	The system management controller (SMC) of Apple Silicon Macs.

	It is a coprocessor with an RTKit firmware that Apple's boot loader has
	started long before any system runs. A client wakes its RTKit, starts
	the "SMC" endpoint and asks where the shared memory is: a 16 KiB piece of
	the controller's own RAM. A command is one 64 bit message (command,
	sequence number, size, key); data longer than four bytes goes through
	the shared memory. The answer comes back as one message.

	Nothing here takes an interrupt: a command is sent and the mailbox polled
	until its answer is there. The controller also sends notifications of its
	own (power button, lid); they are dropped.
*/


#include "apple_smc.h"

#include <string.h>

#include <new>

#include <KernelExport.h>

#include <lock.h>
#include <util/AutoLock.h>

extern "C" {
#include <libfdt.h>
}

#include "apple_rtkit.h"
#include "apple_soc.h"


#define TRACE_ALWAYS(x...)	dprintf("apple_smc: " x)

extern void* gFDT;


#define SMC_ENDPOINT			0x20

// commands
#define SMC_READ_KEY			0x10
#define SMC_WRITE_KEY			0x11
#define SMC_GET_SRAM_ADDRESS	0x17
#define SMC_NOTIFICATION		0x18

// a command: the command in bits 0 to 7, its sequence number in 12 to 15,
// the size of the data in 16 to 23, the key in 32 to 63
#define SMC_MESSAGE(command, id, size, key) \
	((uint64)(command) | (uint64)((id) & 0xf) << 12 \
		| (uint64)((size) & 0xff) << 16 | (uint64)(key) << 32)
// an answer: the result in bits 0 to 7, the sequence number in 12 to 15, the
// size in 16 to 31, a value in 32 to 63
#define SMC_RESULT(message)		((uint32)((message) & 0xff))
#define SMC_RESULT_ID(message)	((uint32)(((message) >> 12) & 0xf))
#define SMC_RESULT_SIZE(message) ((uint32)(((message) >> 16) & 0xffff))
#define SMC_RESULT_VALUE(message) ((uint32)((message) >> 32))
#define SMC_OK					0x00
#define SMC_KEY_NOT_FOUND		0x84

#define SMC_SRAM_SIZE			0x4000
#define SMC_MAX_DATA			0xff
#define SMC_TIMEOUT				1000000

// a GPIO is a key "gP" plus its number in two hexadecimal digits
#define SMC_GPIO_OUTPUT			(1u << 24)


static mutex sLock = MUTEX_INITIALIZER("apple smc");
static AppleRTKit* sRTKit;
static status_t sInitStatus = B_NO_INIT;
static area_id sSramArea = -1;
static volatile uint8* sSram;
static uint32 sNextId;
static bool sAnswered;
static uint64 sAnswer;
static uint32 sWaitingFor;
static uint32 sNotifications;


static void
smc_handle_message(void* cookie, uint32 endpoint, uint64 message)
{
	if (endpoint != SMC_ENDPOINT)
		return;
	if (SMC_RESULT(message) == SMC_NOTIFICATION) {
		// buttons, lid, power source: nobody listens yet
		if (sNotifications++ < 4) {
			TRACE_ALWAYS("notification %#" B_PRIx64 " dropped\n", message);
		}
		return;
	}
	// The answer to "where is the shared memory" is the address alone, with
	// nothing to tell it by; any other answer names its command.
	if (sWaitingFor != SMC_GET_SRAM_ADDRESS
		&& SMC_RESULT_ID(message) != ((sNextId - 1) & 0xf)) {
		TRACE_ALWAYS("stray answer %#" B_PRIx64 "\n", message);
		return;
	}
	sAnswer = message;
	sAnswered = true;
}


/*!	Sends a command and waits for its answer. The lock is held. */
static status_t
smc_command(uint32 command, uint32 key, size_t size, uint64* _answer)
{
	// whatever came in since the last command
	status_t status = sRTKit->Poll();
	if (status != B_OK)
		return status;

	sAnswered = false;
	sWaitingFor = command;
	status = sRTKit->Send(SMC_ENDPOINT,
		SMC_MESSAGE(command, sNextId++, size, key));
	if (status != B_OK)
		return status;

	bigtime_t deadline = system_time() + SMC_TIMEOUT;
	while (!sAnswered) {
		status = sRTKit->Poll();
		if (status != B_OK)
			return status;
		if (sAnswered)
			break;
		if (system_time() > deadline) {
			TRACE_ALWAYS("no answer to command %#" B_PRIx32 ", key %#"
				B_PRIx32 "\n", command, key);
			return B_TIMED_OUT;
		}
		snooze(50);
	}
	*_answer = sAnswer;
	return B_OK;
}


static status_t
smc_result_to_status(uint64 answer)
{
	switch (SMC_RESULT(answer)) {
		case SMC_OK:
			return B_OK;
		case SMC_KEY_NOT_FOUND:
			return B_NAME_NOT_FOUND;
		default:
			return B_IO_ERROR;
	}
}


static status_t
smc_init()
{
	if (gFDT == NULL)
		return B_NOT_SUPPORTED;
	int node = fdt_node_offset_by_compatible(gFDT, -1, "apple,smc");
	if (node < 0)
		return B_NOT_SUPPORTED;

	phys_addr_t base;
	size_t size;
	int length;
	const fdt32_t* phandle = (const fdt32_t*)fdt_getprop(gFDT, node, "mboxes",
		&length);
	int mailboxNode = phandle == NULL || length < 4 ? -1
		: fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(*phandle));
	phys_addr_t mailboxBase;
	size_t mailboxSize;
	if (!apple_fdt_node_reg(node, 0, &base, &size) || mailboxNode < 0
		|| !apple_fdt_node_reg(mailboxNode, 0, &mailboxBase, &mailboxSize)) {
		TRACE_ALWAYS("no registers or mailbox in the device tree\n");
		return B_BAD_DATA;
	}

	status_t status = apple_pmgr_power_on(node, "apple_smc");
	if (status == B_OK)
		status = apple_pmgr_power_on(mailboxNode, "apple_smc mailbox");
	if (status != B_OK)
		return status;

	sRTKit = new(std::nothrow) AppleRTKit("smc");
	if (sRTKit == NULL)
		return B_NO_MEMORY;
	// The firmware brings its own buffers: no memory of ours to map for it.
	status = sRTKit->Init(base, mailboxBase, NULL);
	if (status != B_OK)
		return status;
	bool running = sRTKit->IsRunning();
	sRTKit->SetHandler(&smc_handle_message, NULL);
	status = sRTKit->Boot();
	if (status == B_OK)
		status = sRTKit->StartEndpoint(SMC_ENDPOINT);
	if (status != B_OK) {
		TRACE_ALWAYS("the controller's firmware did not start: %s\n",
			strerror(status));
		return status;
	}

	uint64 answer;
	status = smc_command(SMC_GET_SRAM_ADDRESS, 0, 0, &answer);
	if (status != B_OK)
		return status;
	phys_addr_t sram = answer;
	if (sram == 0 || (sram & (B_PAGE_SIZE - 1)) != 0) {
		TRACE_ALWAYS("odd address of the shared memory: %#" B_PRIx64 "\n",
			answer);
		return B_BAD_DATA;
	}
	void* address;
	sSramArea = map_physical_memory("apple smc shared memory", sram,
		SMC_SRAM_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (sSramArea < 0)
		return sSramArea;
	sSram = (volatile uint8*)address;

	TRACE_ALWAYS("controller at %#" B_PRIxPHYSADDR " (%s), mailbox %#"
		B_PRIxPHYSADDR ", shared memory %#" B_PRIxPHYSADDR "\n", base,
		running ? "was running" : "started", mailboxBase, sram);
	return B_OK;
}


/*!	The first caller starts the firmware's RTKit; it stays up from then on. */
static status_t
smc_ensure_init()
{
	if (sInitStatus == B_NO_INIT)
		sInitStatus = smc_init();
	return sInitStatus;
}


static status_t
smc_read_key(uint32 key, void* data, size_t length, size_t* _length)
{
	MutexLocker locker(sLock);
	status_t status = smc_ensure_init();
	if (status != B_OK)
		return status;
	if (length > SMC_MAX_DATA)
		length = SMC_MAX_DATA;

	uint64 answer;
	status = smc_command(SMC_READ_KEY, key, length, &answer);
	if (status == B_OK)
		status = smc_result_to_status(answer);
	if (status != B_OK)
		return status;

	size_t size = SMC_RESULT_SIZE(answer);
	if (_length != NULL)
		*_length = size;
	if (size > length)
		size = length;
	if (size > 4) {
		for (size_t i = 0; i < size; i++)
			((uint8*)data)[i] = sSram[i];
	} else {
		// short data comes in the answer itself
		uint32 value = SMC_RESULT_VALUE(answer);
		memcpy(data, &value, size);
	}
	return B_OK;
}


static status_t
smc_write_key(uint32 key, const void* data, size_t length)
{
	if (length == 0 || length > SMC_MAX_DATA)
		return B_BAD_VALUE;
	MutexLocker locker(sLock);
	status_t status = smc_ensure_init();
	if (status != B_OK)
		return status;

	for (size_t i = 0; i < length; i++)
		sSram[i] = ((const uint8*)data)[i];
	memory_write_barrier();

	uint64 answer;
	status = smc_command(SMC_WRITE_KEY, key, length, &answer);
	if (status == B_OK)
		status = smc_result_to_status(answer);
	return status;
}


static status_t
smc_set_gpio(uint32 pin, bool high)
{
	if (pin > 0xff)
		return B_BAD_VALUE;
	static const char* const kDigits = "0123456789abcdef";
	uint32 key = APPLE_SMC_KEY('g', 'P', kDigits[pin >> 4], kDigits[pin & 0xf]);
	uint32 value = SMC_GPIO_OUTPUT | (high ? 1 : 0);
	status_t status = smc_write_key(key, &value, sizeof(value));
	TRACE_ALWAYS("GPIO %" B_PRIu32 " (key gP%c%c) set %s: %s\n", pin,
		kDigits[pin >> 4], kDigits[pin & 0xf], high ? "high" : "low",
		strerror(status));
	return status;
}


static status_t
smc_std_ops(int32 op, ...)
{
	switch (op) {
		case B_MODULE_INIT:
			// nothing without the controller; it is started when first used
			if (gFDT == NULL || fdt_node_offset_by_compatible(gFDT, -1,
					"apple,smc") < 0) {
				return B_NOT_SUPPORTED;
			}
			return B_OK;
		case B_MODULE_UNINIT:
			return B_OK;
		default:
			return B_ERROR;
	}
}


static apple_smc_module_info sAppleSmcModule = {
	{
		APPLE_SMC_MODULE_NAME,
		// The firmware's RTKit is woken once; it is not put to sleep again.
		B_KEEP_LOADED,
		smc_std_ops
	},
	smc_read_key,
	smc_write_key,
	smc_set_gpio
};


module_info* modules[] = {
	(module_info*)&sAppleSmcModule,
	NULL
};
