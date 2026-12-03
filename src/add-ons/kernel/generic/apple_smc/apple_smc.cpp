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
	own (power button, lid) once the key "NTAP" says so; that is switched on
	while a driver has a hook for them (apple_smc_button), and a thread of
	this module then looks at the mailbox every 100 ms and hands them over.
	Without a hook they are not asked for and, if they come anyway, dropped.
	The protocol of the notifications: Linux' macsmc.c and macsmc-input.c
	(GPL-2.0-only OR MIT, used under MIT), OpenBSD's aplsmc.c.

	In a suspend to idle (arch_s2idle.cpp) no thread of this module runs:
	the power button that is to end the sleep is a notification all the
	same. The module gives the kernel hooks for it: for the sleep the
	mailbox's "recv-not-empty" interrupt is switched on, which wakes the
	boot CPU, and the sleeping thread itself takes what came in and hands
	the notifications to the hook (apple_smc_button reports a press as the
	wake event). OpenBSD's aplsmc(4) wakes the same way.

	The controller is also the machine's clock and its power switch, which
	the kernel gets as its platform hooks (arch_platform_hooks.h):

	- The clock is the key "CLKM", a counter of 48 bits that runs at 32768 Hz
	  and cannot be set. What makes a time of it is an offset the power
	  management chip keeps (the cell "rtc_offset" of the node "rtc", see
	  apple_spmi.h): time = (counter + offset) / 32768, seconds since 1970,
	  UTC. Setting the clock writes a new offset. macOS and Linux read the
	  same two values.
	- Switching off and restarting is the key "MBSE": a warning first ("offw"
	  or "rest"), then "off1" or "phra". "off1" alone restarts the machine:
	  it stays off only if the chip's "shutdown_flag" was set before. The
	  chip also has the stage the boot has reached and two counters of
	  failed boots, which Apple's boot loader looks at; a system clears the
	  counters and says that it runs, as Linux and OpenBSD do.
*/


#include "apple_smc.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <new>

#include <KernelExport.h>
#include <driver_settings.h>

#include <kdevice_manager.h>
#include <lock.h>
#include <util/AutoLock.h>

extern "C" {
#include <libfdt.h>
}

#include <arch/arm64/arch_platform_hooks.h>

#include "apple_rtkit.h"
#include "apple_soc.h"
#include "apple_spmi.h"


#define TRACE_ALWAYS(x...)	dprintf("apple_smc: " x)

extern void* gFDT;


#define SMC_ENDPOINT			0x20

// commands
#define SMC_READ_KEY			0x10
#define SMC_WRITE_KEY			0x11
#define SMC_GET_KEY_INFO		0x13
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

// notifications: on while the key is 1
#define SMC_KEY_NOTIFICATIONS	APPLE_SMC_KEY('N', 'T', 'A', 'P')
#define SMC_NOTIFICATION_QUEUE	16
#define SMC_NOTIFICATION_POLL	100000
#define SMC_NOTIFICATION_KINDS	16

// a GPIO is a key "gP" plus its number in two hexadecimal digits
#define SMC_GPIO_OUTPUT			(1u << 24)

// the clock: a counter of 48 bits at 32768 Hz
#define SMC_KEY_CLOCK			APPLE_SMC_KEY('C', 'L', 'K', 'M')
#define SMC_CLOCK_LENGTH		6
#define SMC_CLOCK_MASK			((1ull << 48) - 1)
#define SMC_CLOCK_SHIFT			15

// power: what is written to the key "MBSE"
#define SMC_KEY_POWER			APPLE_SMC_KEY('M', 'B', 'S', 'E')
#define SMC_POWER_OFF_WARNING	APPLE_SMC_KEY('o', 'f', 'f', 'w')
#define SMC_POWER_OFF			APPLE_SMC_KEY('o', 'f', 'f', '1')
#define SMC_RESTART_WARNING		APPLE_SMC_KEY('r', 'e', 's', 't')
#define SMC_RESTART				APPLE_SMC_KEY('p', 'h', 'r', 'a')

// the boot stage cell of the power management chip
#define BOOT_STAGE_SHUTDOWN			0x00
#define BOOT_STAGE_KERNEL_STARTED	0x30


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
// notifications: queued while the lock is held (whoever polls the mailbox),
// handed to the hook by the notification thread without it
static uint32 sQueue[SMC_NOTIFICATION_QUEUE];
static uint32 sQueued;
static uint32 sQueueOverflows;
static apple_smc_notification_hook sHook;
static void* sHookCookie;
static thread_id sNotificationThread = -1;
static sem_id sNotificationSem = -1;
static volatile bool sNotificationQuit;
static uint32 sKindsSeen[SMC_NOTIFICATION_KINDS];
static uint32 sKindsSeenCount;
static int sRtcNode = -1;
static int sRebootNode = -1;
static arm64_platform_hooks sPlatformHooks;

// suspend to idle: the mailbox's "recv-not-empty" interrupt, on for the sleep
static int32 sMailboxVector = -1;
static bool sSleepInterrupt;
static uint32 sSleepInterruptMessages;
static uint32 sSleepNotifications;
// the test of the wake interrupt: a command whose answer ends the sleep
static bool sKickPending;
static bool sKickAnswered;
static uint32 sKickId;
static bigtime_t sKickSent;
static bigtime_t sKickAnsweredAt;
// power domains of devices nobody uses, off for the sleep ("sleep_power_off"
// in the module's settings, read before the devices suspend)
#define SMC_SLEEP_DOMAINS		32
static int sSleepDomains[SMC_SLEEP_DOMAINS];
static int32 sSleepDomainCount;
static bool sSleepDomainOff[SMC_SLEEP_DOMAINS];


static void
smc_handle_message(void* cookie, uint32 endpoint, uint64 message)
{
	if (endpoint != SMC_ENDPOINT)
		return;
	if (sKickPending && SMC_RESULT(message) != SMC_NOTIFICATION
		&& SMC_RESULT_ID(message) == sKickId) {
		// the test's answer (arch_s2idle.cpp), which nobody waits for
		sKickPending = false;
		sKickAnswered = true;
		sKickAnsweredAt = system_time();
		return;
	}
	if (SMC_RESULT(message) == SMC_NOTIFICATION) {
		// buttons, lid, power source: for the hook, if there is one
		if (sHook == NULL) {
			if (sNotifications++ < 4) {
				TRACE_ALWAYS("notification %#" B_PRIx64 " dropped\n",
					message);
			}
			return;
		}
		if (sQueued < SMC_NOTIFICATION_QUEUE)
			sQueue[sQueued++] = SMC_RESULT_VALUE(message);
		else
			sQueueOverflows++;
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

	// the mailbox's "recv-not-empty" interrupt, for a suspend to idle
	int index = fdt_stringlist_search(gFDT, mailboxNode, "interrupt-names",
		"recv-not-empty");
	const fdt32_t* interrupts = (const fdt32_t*)fdt_getprop(gFDT, mailboxNode,
		"interrupts", &length);
	if (index >= 0 && interrupts != NULL && length >= (index + 1) * 12
		&& fdt32_to_cpu(interrupts[index * 3]) == 0) {
		sMailboxVector = 32 + fdt32_to_cpu(interrupts[index * 3 + 1]);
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


/*!	The lock is held, the controller is up. */
static status_t
smc_write_key_locked(uint32 key, const void* data, size_t length)
{
	for (size_t i = 0; i < length; i++)
		sSram[i] = ((const uint8*)data)[i];
	memory_write_barrier();

	uint64 answer;
	status_t status = smc_command(SMC_WRITE_KEY, key, length, &answer);
	if (status == B_OK)
		status = smc_result_to_status(answer);
	return status;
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
	return smc_write_key_locked(key, data, length);
}


/*!	What the controller says of a key: in the shared memory, its size (one
	byte), its type (four) and flags (one), as OpenBSD reads it.
*/
static status_t
smc_get_key_info(uint32 key, uint8* _size, uint32* _type)
{
	MutexLocker locker(sLock);
	status_t status = smc_ensure_init();
	if (status != B_OK)
		return status;

	uint64 answer;
	status = smc_command(SMC_GET_KEY_INFO, key, 0, &answer);
	if (status == B_OK)
		status = smc_result_to_status(answer);
	if (status != B_OK)
		return status;
	*_size = sSram[0];
	*_type = APPLE_SMC_KEY(sSram[1], sSram[2], sSram[3], sSram[4]);
	return B_OK;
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


//	#pragma mark - clock


static uint64
get_le48(const uint8* data)
{
	uint64 value = 0;
	for (int i = SMC_CLOCK_LENGTH - 1; i >= 0; i--)
		value = value << 8 | data[i];
	return value;
}


static status_t
smc_clock_counter(uint64* _counter)
{
	uint8 data[SMC_CLOCK_LENGTH];
	size_t length = 0;
	status_t status = smc_read_key(SMC_KEY_CLOCK, data, sizeof(data),
		&length);
	if (status != B_OK)
		return status;
	if (length != sizeof(data))
		return B_BAD_DATA;
	*_counter = get_le48(data);
	return B_OK;
}


static status_t
smc_get_clock(uint64* _seconds)
{
	uint8 data[SMC_CLOCK_LENGTH];
	status_t status = apple_nvmem_read(sRtcNode, "rtc_offset", data,
		sizeof(data));
	if (status != B_OK)
		return status;
	uint64 counter;
	status = smc_clock_counter(&counter);
	if (status != B_OK)
		return status;
	*_seconds = ((counter + get_le48(data)) & SMC_CLOCK_MASK)
		>> SMC_CLOCK_SHIFT;
	return B_OK;
}


static status_t
smc_set_clock(uint64 seconds)
{
	// The kernel writes back what it has just read, and it has no fractions
	// of a second: a clock that is right already is left alone, or it would
	// lose half a second at every boot.
	uint64 current;
	status_t status = smc_get_clock(&current);
	if (status == B_OK && current + 1 >= seconds && seconds + 1 >= current)
		return B_OK;

	uint64 counter;
	status = smc_clock_counter(&counter);
	if (status != B_OK)
		return status;
	uint64 offset = ((seconds << SMC_CLOCK_SHIFT) - counter) & SMC_CLOCK_MASK;
	uint8 data[SMC_CLOCK_LENGTH];
	for (int i = 0; i < SMC_CLOCK_LENGTH; i++)
		data[i] = offset >> (8 * i);
	status = apple_nvmem_write(sRtcNode, "rtc_offset", data, sizeof(data));
	TRACE_ALWAYS("clock set to %" B_PRIu64 " s (was %" B_PRIu64 "): %s\n",
		seconds, current, strerror(status));
	return status;
}


//	#pragma mark - notifications


/*!	Logs the first notification of each kind (type and subtype) that no hook
	took.
*/
static void
smc_log_unhandled(uint32 event)
{
	uint32 kind = event >> 8;
	for (uint32 i = 0; i < sKindsSeenCount; i++) {
		if (sKindsSeen[i] == kind)
			return;
	}
	if (sKindsSeenCount < SMC_NOTIFICATION_KINDS)
		sKindsSeen[sKindsSeenCount++] = kind;
	TRACE_ALWAYS("notification %#010" B_PRIx32 " (type %#06" B_PRIx32
		", %#04" B_PRIx32 ", state %" B_PRIu32 ") not handled; more of this "
		"kind are not logged\n", event, APPLE_SMC_EVENT_TYPE(event),
		APPLE_SMC_EVENT_SUBTYPE(event), APPLE_SMC_EVENT_STATE(event));
}


static int32
smc_notification_thread(void*)
{
	while (!sNotificationQuit) {
		status_t status = acquire_sem_etc(sNotificationSem, 1,
			B_RELATIVE_TIMEOUT, SMC_NOTIFICATION_POLL);
		if (status != B_OK && status != B_TIMED_OUT)
			break;
		if (sNotificationQuit)
			break;

		uint32 events[SMC_NOTIFICATION_QUEUE];
		uint32 count;
		uint32 overflows;
		apple_smc_notification_hook hook;
		void* cookie;
		{
			MutexLocker locker(sLock);
			// what came in since the last command or look
			if (sRTKit->Poll() != B_OK)
				break;
			count = sQueued;
			memcpy(events, sQueue, count * sizeof(uint32));
			sQueued = 0;
			overflows = sQueueOverflows;
			sQueueOverflows = 0;
			hook = sHook;
			cookie = sHookCookie;
		}

		if (overflows > 0) {
			TRACE_ALWAYS("%" B_PRIu32 " notifications lost\n", overflows);
		}
		for (uint32 i = 0; i < count; i++) {
			if (hook == NULL || !hook(cookie, events[i]))
				smc_log_unhandled(events[i]);
		}
	}
	return 0;
}


static status_t
smc_set_notification_hook(apple_smc_notification_hook hook, void* cookie)
{
	MutexLocker locker(sLock);
	status_t status = smc_ensure_init();
	if (status != B_OK)
		return status;

	if (hook != NULL) {
		if (sHook != NULL)
			return B_BUSY;
		sNotificationSem = create_sem(0, "apple smc notifications");
		if (sNotificationSem < 0)
			return sNotificationSem;
		sNotificationQuit = false;
		sNotificationThread = spawn_kernel_thread(smc_notification_thread,
			"apple smc notifications", B_LOW_PRIORITY, NULL);
		if (sNotificationThread < 0) {
			status = sNotificationThread;
			delete_sem(sNotificationSem);
			sNotificationSem = -1;
			return status;
		}
		sHook = hook;
		sHookCookie = cookie;
		sQueued = 0;
		uint8 on = 1;
		status = smc_write_key_locked(SMC_KEY_NOTIFICATIONS, &on, sizeof(on));
		TRACE_ALWAYS("notifications on: %s\n", strerror(status));
		resume_thread(sNotificationThread);
		return B_OK;
	}

	if (sHook == NULL)
		return B_OK;
	uint8 off = 0;
	status = smc_write_key_locked(SMC_KEY_NOTIFICATIONS, &off, sizeof(off));
	TRACE_ALWAYS("notifications off: %s\n", strerror(status));
	sHook = NULL;
	sHookCookie = NULL;
	sQueued = 0;
	thread_id thread = sNotificationThread;
	sNotificationThread = -1;
	sNotificationQuit = true;
	delete_sem(sNotificationSem);
	sNotificationSem = -1;
	locker.Unlock();

	// (after this, the hook is not called again)
	wait_for_thread(thread, NULL);
	return B_OK;
}


//	#pragma mark - power


static status_t
smc_shutdown(bool reboot)
{
	TRACE_ALWAYS("%s\n", reboot ? "restart" : "power off");

	// no notifications from here on, as Linux does it: nobody would take
	// them (the thread may still look at the mailbox)
	if (sHook != NULL) {
		uint8 off = 0;
		smc_write_key(SMC_KEY_NOTIFICATIONS, &off, sizeof(off));
	}

	uint32 value = reboot ? SMC_RESTART_WARNING : SMC_POWER_OFF_WARNING;
	status_t status = smc_write_key(SMC_KEY_POWER, &value, sizeof(value));
	if (status != B_OK)
		TRACE_ALWAYS("the warning was not taken: %s\n", strerror(status));

	// a clean end, for Apple's boot loader
	uint8 stage = BOOT_STAGE_SHUTDOWN;
	apple_nvmem_write(sRebootNode, "boot_stage", &stage, sizeof(stage));
	// and whether the machine is to stay off
	uint8 flag = reboot ? 0 : 1;
	status = apple_nvmem_write(sRebootNode, "shutdown_flag", &flag,
		sizeof(flag));
	if (status != B_OK) {
		TRACE_ALWAYS("shutdown flag not written: %s\n", strerror(status));
		if (!reboot) {
			// the machine would come straight back
			return status;
		}
	}

	value = reboot ? SMC_RESTART : SMC_POWER_OFF;
	status = smc_write_key(SMC_KEY_POWER, &value, sizeof(value));
	if (status != B_OK && status != B_TIMED_OUT)
		return status;
	// the controller takes a moment
	snooze(5000000);
	return B_ERROR;
}


//	#pragma mark - sensors


/*!	An IEEE 754 single as thousandths, without floating point. */
static int64
float_to_milli(uint32 bits)
{
	int exponent = (int)((bits >> 23) & 0xff) - 127;
	if (exponent < -20)
		return 0;
	if (exponent > 30)
		exponent = 30;
	int64 mantissa = (int64)((bits & 0x7fffff) | 0x800000) * 1000;
	int64 value = exponent < 23 ? mantissa >> (23 - exponent)
		: mantissa << (exponent - 23);
	return (bits >> 31) != 0 ? -value : value;
}


/*!	Logs what the device tree lists of the controller's sensors (the node
	"hwmon": power, temperature, voltage, current; each a key of the type
	"flt "), once. The apple_smc_sensors driver publishes them.
*/
static void
smc_log_sensors(int smcNode)
{
	int hwmon = fdt_subnode_offset(gFDT, smcNode, "hwmon");
	if (hwmon < 0)
		return;
	int sensor;
	fdt_for_each_subnode(sensor, gFDT, hwmon) {
		int length;
		const char* key = (const char*)fdt_getprop(gFDT, sensor,
			"apple,key-id", &length);
		if (key == NULL || length < 5)
			continue;
		const char* label = (const char*)fdt_getprop(gFDT, sensor, "label",
			&length);
		const char* name = fdt_get_name(gFDT, sensor, NULL);
		const char* unit = "";
		if (name != NULL) {
			if (strncmp(name, "power-", 6) == 0)
				unit = "W";
			else if (strncmp(name, "temperature-", 12) == 0)
				unit = "\xc2\xb0""C";
			else if (strncmp(name, "voltage-", 8) == 0)
				unit = "V";
			else if (strncmp(name, "current-", 8) == 0)
				unit = "A";
		}

		uint32 bits = 0;
		size_t size = 0;
		status_t status = smc_read_key(APPLE_SMC_KEY(key[0], key[1], key[2],
			key[3]), &bits, sizeof(bits), &size);
		if (status != B_OK || size != sizeof(bits)) {
			TRACE_ALWAYS("sensor %.4s (%s): %s\n", key,
				label != NULL ? label : "?", strerror(status));
			continue;
		}
		int64 milli = float_to_milli(bits);
		TRACE_ALWAYS("sensor %.4s (%s): %s%" B_PRId64 ".%03" B_PRId64
			" %s\n", key, label != NULL ? label : "?", milli < 0 ? "-" : "",
			(milli < 0 ? -milli : milli) / 1000,
			(milli < 0 ? -milli : milli) % 1000, unit);
	}
}


//	#pragma mark - suspend to idle


/*!	The power button can end a sleep: its driver has a hook for the
	notifications. */
static bool
smc_sleep_can_wake()
{
	return sInitStatus == B_OK && sHook != NULL;
}


/*!	The power manager's domains that are on, into the syslog: what keeps
	power in the sleep. */
static void
smc_log_power_domains(const char* when)
{
	const size_t size = 4096;
	char* buffer = (char*)malloc(size);
	if (buffer == NULL)
		return;
	int32 count = apple_pmgr_list_on(buffer, size);
	TRACE_ALWAYS("power domains on %s (%" B_PRId32 ", without the always-on "
		"ones):\n", when, count);
	// in pieces: the syslog's lines are short
	char* line = buffer;
	while (*line != '\0') {
		size_t length = strlen(line);
		if (length > 200) {
			length = 200;
			while (length > 0 && line[length] != ' ')
				length--;
			if (length == 0)
				length = 200;
		}
		TRACE_ALWAYS("  %.*s\n", (int)length, line);
		line += length;
		while (*line == ' ')
			line++;
	}
	free(buffer);
}


/*!	Which power domains go off in the sleep: "sleep_power_off <label> ..."
	in the settings file "apple_smc" (children before their parents), or
	the default list. Read before the devices are suspended (the file is on
	the internal SSD, whose controller sleeps too).
*/
static void
smc_sleep_prepare()
{
	// Domains the boot loaders leave on and nothing in air/OS uses (Linux
	// has them off while it runs): the second display coprocessor (for an
	// external display; disabled in the device tree), the neural engine,
	// the SoC's on-chip logic analyser.
	static const char* const kDefault[] = {
		"dispext_cpu0", "dispext_fe", "ane_sys", "pmgr_soc_ocla", NULL
	};

	sSleepDomainCount = 0;
	void* handle = load_driver_settings("apple_smc");
	const driver_settings* settings = get_driver_settings(handle);
	const driver_parameter* list = NULL;
	for (int32 i = 0; settings != NULL && i < settings->parameter_count;
			i++) {
		if (strcmp(settings->parameters[i].name, "sleep_power_off") == 0)
			list = &settings->parameters[i];
	}
	int32 count = list != NULL ? list->value_count : 0;
	for (int32 i = 0; list != NULL ? i < count : kDefault[i] != NULL; i++) {
		const char* label = list != NULL ? list->values[i] : kDefault[i];
		if (strcmp(label, "none") == 0 || strcmp(label, "false") == 0)
			continue;
		int domain = apple_pmgr_find_domain(label);
		if (domain < 0) {
			TRACE_ALWAYS("sleep: no power domain \"%s\"\n", label);
			continue;
		}
		if (sSleepDomainCount < SMC_SLEEP_DOMAINS)
			sSleepDomains[sSleepDomainCount++] = domain;
	}
	unload_driver_settings(handle);
}


static void
smc_sleep_domains_off()
{
	char done[256];
	size_t length = 0;
	done[0] = '\0';
	for (int32 i = 0; i < sSleepDomainCount; i++) {
		int domain = sSleepDomains[i];
		const char* label = (const char*)fdt_getprop(gFDT, domain, "label",
			NULL);
		sSleepDomainOff[i] = false;
		status_t status = B_OK;
		if (apple_pmgr_domain_is_on(domain)) {
			status = apple_pmgr_domain_off(domain, label);
			sSleepDomainOff[i] = status == B_OK;
		} else
			status = B_ENTRY_NOT_FOUND;
		int written = snprintf(done + length, sizeof(done) - length, " %s%s",
			label, status == B_OK ? "" : status == B_ENTRY_NOT_FOUND
				? " (was off)" : status == B_BUSY ? " (busy)" : " (failed)");
		if (written > 0)
			length = min_c(length + written, sizeof(done) - 1);
	}
	if (sSleepDomainCount > 0)
		TRACE_ALWAYS("power domains off for the sleep:%s\n", done);
}


static void
smc_sleep_domains_on()
{
	for (int32 i = sSleepDomainCount - 1; i >= 0; i--) {
		if (!sSleepDomainOff[i])
			continue;
		const char* label = (const char*)fdt_getprop(gFDT, sSleepDomains[i],
			"label", NULL);
		apple_pmgr_domain_on(sSleepDomains[i], label);
		sSleepDomainOff[i] = false;
	}
}


static status_t
smc_sleep_begin()
{
	smc_sleep_domains_off();
	smc_log_power_domains("in the sleep");

	MutexLocker locker(sLock);
	if (sInitStatus != B_OK)
		return sInitStatus;
	sSleepNotifications = 0;
	sSleepInterruptMessages = sRTKit->InterruptMessages();
	sKickPending = false;
	sKickAnswered = false;
	if (sMailboxVector < 0)
		return B_NOT_SUPPORTED;
	status_t status = sRTKit->EnableInterrupt(sMailboxVector);
	sSleepInterrupt = status == B_OK;
	device_manager_suspend_trace("apple_smc: the mailbox's interrupt (vector %"
		B_PRId32 ") for the sleep: %s", sMailboxVector, strerror(status));
	return status;
}


static bool
smc_sleep_pending()
{
	// (interrupts are disabled: no lock)
	return sRTKit != NULL && sRTKit->HasReceived();
}


/*!	Takes what came in and hands the notifications to the hook (the power
	button's driver reports a press as a wake event). (A thread that holds
	the lock gets the CPU while this one waits for it: the module's own
	thread, frozen in the middle of a look.)
*/
static void
smc_take_notifications()
{
	uint32 events[SMC_NOTIFICATION_QUEUE];
	uint32 count;
	apple_smc_notification_hook hook;
	void* cookie;
	bool kickAnswered = false;
	{
		MutexLocker locker(sLock);
		if (sInitStatus != B_OK || sRTKit->Poll() != B_OK)
			return;
		count = sQueued;
		memcpy(events, sQueue, count * sizeof(uint32));
		sQueued = 0;
		hook = sHook;
		cookie = sHookCookie;
		if (sKickAnswered) {
			sKickAnswered = false;
			kickAnswered = true;
		}
	}

	for (uint32 i = 0; i < count; i++) {
		sSleepNotifications++;
		device_manager_suspend_trace("apple_smc: notification %#010" B_PRIx32
			" in the sleep", events[i]);
		if (hook == NULL || !hook(cookie, events[i]))
			smc_log_unhandled(events[i]);
	}
	if (kickAnswered) {
		device_manager_suspend_trace("apple_smc: the test command was "
			"answered %" B_PRIdBIGTIME " us after it was sent",
			sKickAnsweredAt - sKickSent);
		device_manager_wakeup_event("test: the controller's answer");
	}
}


static bigtime_t
smc_sleep_poll()
{
	smc_take_notifications();
	// With the interrupt a look by the clock is only a safety net.
	return sSleepInterrupt ? 1000000 : SMC_NOTIFICATION_POLL;
}


static void
smc_sleep_end()
{
	// what came in until now, before the interrupt goes
	smc_take_notifications();
	smc_sleep_domains_on();

	MutexLocker locker(sLock);
	if (sInitStatus != B_OK)
		return;
	uint32 messages = sRTKit->InterruptMessages() - sSleepInterruptMessages;
	if (sSleepInterrupt) {
		sRTKit->DisableInterrupt();
		sSleepInterrupt = false;
	}
	sKickPending = false;
	device_manager_suspend_trace("apple_smc: %" B_PRIu32 " messages came "
		"through the interrupt in the sleep, %" B_PRIu32 " notifications",
		messages, sSleepNotifications);
}


/*!	Sends a command without waiting for its answer, which then has to wake
	the sleeping CPU through the mailbox's interrupt. */
static status_t
smc_sleep_test_kick()
{
	MutexLocker locker(sLock);
	if (sInitStatus != B_OK)
		return sInitStatus;
	sKickAnswered = false;
	sKickId = sNextId & 0xf;
	sKickPending = true;
	sKickSent = system_time();
	status_t status = sRTKit->Send(SMC_ENDPOINT,
		SMC_MESSAGE(SMC_READ_KEY, sNextId++, 1, SMC_KEY_NOTIFICATIONS));
	if (status != B_OK)
		sKickPending = false;
	return status;
}


/*!	The machine's power ("PSTR", total system power) in milliwatts. */
static status_t
smc_read_power(int32* _milliwatts)
{
	uint32 bits = 0;
	size_t size = 0;
	status_t status = smc_read_key(APPLE_SMC_KEY('P', 'S', 'T', 'R'), &bits,
		sizeof(bits), &size);
	if (status != B_OK)
		return status;
	if (size != sizeof(bits))
		return B_BAD_DATA;
	*_milliwatts = (int32)float_to_milli(bits);
	return B_OK;
}


//	#pragma mark - module


/*!	Starts the controller and gives the kernel its clock and its power
	switch. Without the controller the module still loads: its callers get
	the error then.
*/
static void
smc_register_platform()
{
	MutexLocker locker(sLock);
	status_t status = smc_ensure_init();
	locker.Unlock();
	if (status != B_OK) {
		TRACE_ALWAYS("not started: %s\n", strerror(status));
		return;
	}

	int node = fdt_node_offset_by_compatible(gFDT, -1, "apple,smc");
	sRtcNode = fdt_subnode_offset(gFDT, node, "rtc");
	sRebootNode = fdt_subnode_offset(gFDT, node, "reboot");

	if (sRebootNode >= 0) {
		// Apple's boot loader counts boots that did not get this far
		uint8 errors = 0, panics = 0;
		if (apple_nvmem_read(sRebootNode, "boot_error_count", &errors, 1)
				== B_OK
			&& apple_nvmem_read(sRebootNode, "panic_count", &panics, 1)
				== B_OK
			&& (errors != 0 || panics != 0)) {
			TRACE_ALWAYS("%u boot errors and %u panics were counted; "
				"cleared\n", errors, panics);
			uint8 zero = 0;
			apple_nvmem_write(sRebootNode, "panic_count", &zero, 1);
			apple_nvmem_write(sRebootNode, "boot_error_count", &zero, 1);
		}
		uint8 stage = 0;
		status = apple_nvmem_read(sRebootNode, "boot_stage", &stage, 1);
		uint8 started = BOOT_STAGE_KERNEL_STARTED;
		if (status == B_OK) {
			status = apple_nvmem_write(sRebootNode, "boot_stage", &started,
				1);
		}
		TRACE_ALWAYS("boot stage %#x -> %#x: %s\n", stage, started,
			strerror(status));
		if (status == B_OK)
			sPlatformHooks.shutdown = &smc_shutdown;
	}

	uint64 seconds;
	if (sRtcNode >= 0) {
		status = smc_get_clock(&seconds);
		if (status == B_OK) {
			sPlatformHooks.get_clock = &smc_get_clock;
			sPlatformHooks.set_clock = &smc_set_clock;
		} else
			TRACE_ALWAYS("no clock: %s\n", strerror(status));
	}

	sPlatformHooks.sleep_can_wake = &smc_sleep_can_wake;
	sPlatformHooks.sleep_prepare = &smc_sleep_prepare;
	sPlatformHooks.sleep_begin = &smc_sleep_begin;
	sPlatformHooks.sleep_pending = &smc_sleep_pending;
	sPlatformHooks.sleep_poll = &smc_sleep_poll;
	sPlatformHooks.sleep_end = &smc_sleep_end;
	sPlatformHooks.sleep_test_kick = &smc_sleep_test_kick;
	sPlatformHooks.read_power = &smc_read_power;
	sPlatformHooks.name = "Apple SMC";

	smc_log_sensors(node);
	arm64_set_platform_hooks(&sPlatformHooks);
}


static status_t
smc_std_ops(int32 op, ...)
{
	switch (op) {
		case B_MODULE_INIT:
			// nothing without the controller
			if (gFDT == NULL || fdt_node_offset_by_compatible(gFDT, -1,
					"apple,smc") < 0) {
				return B_NOT_SUPPORTED;
			}
			smc_register_platform();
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
	smc_set_gpio,
	smc_get_key_info,
	smc_set_notification_hook
};


module_info* modules[] = {
	(module_info*)&sAppleSmcModule,
	NULL
};
