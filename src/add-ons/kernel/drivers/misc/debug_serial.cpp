/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The kernel's serial debug port as a byte stream for user land:
	/dev/misc/debug_serial. What is written goes out on the port, between the
	kernel's own messages; what is read is what came in (the kernel polls the
	port, see serial_break_hook() in the kernel's debug.cpp, and still enters
	the kernel debugger on "+++").

	A lab image runs a shell on it (tools/apple-silicon/serial_shell.cpp):
	the way to run commands on a machine that has a serial port, or the
	virtual one of m1n1's hypervisor, and no network yet. It is in no
	regular image: a shell without a password on a wire.
*/


#include <Drivers.h>
#include <KernelExport.h>

#include <debug.h>
#include <kernel.h>


#define DEVICE_NAME "misc/debug_serial"

// the port's FIFO holds 16 characters: look often while someone listens
#define ACTIVE_POLL_INTERVAL	5000
#define IDLE_POLL_INTERVAL		200000

int32 api_version = B_CUR_DRIVER_API_VERSION;

static int32 sOpenCount;


static status_t
debug_serial_open(const char* name, uint32 flags, void** cookie)
{
	if (atomic_add(&sOpenCount, 1) != 0) {
		atomic_add(&sOpenCount, -1);
		return B_BUSY;
	}
	status_t status = debug_serial_input_set_interval(ACTIVE_POLL_INTERVAL);
	if (status != B_OK) {
		atomic_add(&sOpenCount, -1);
		return status;
	}
	*cookie = NULL;
	return B_OK;
}


static status_t
debug_serial_close(void* cookie)
{
	return B_OK;
}


static status_t
debug_serial_free(void* cookie)
{
	debug_serial_input_set_interval(IDLE_POLL_INTERVAL);
	atomic_add(&sOpenCount, -1);
	return B_OK;
}


static status_t
debug_serial_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	char data[256];
	size_t wanted = min_c(*_length, sizeof(data));
	if (wanted == 0)
		return B_OK;

	while (true) {
		ssize_t count = debug_serial_input_read(data, wanted);
		if (count > 0) {
			*_length = count;
			return user_memcpy(buffer, data, count);
		}
		status_t status = snooze_etc(ACTIVE_POLL_INTERVAL, B_SYSTEM_TIMEBASE,
			B_RELATIVE_TIMEOUT | B_CAN_INTERRUPT);
		if (status == B_INTERRUPTED) {
			*_length = 0;
			return status;
		}
	}
}


static status_t
debug_serial_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	char data[256];
	size_t left = *_length;
	const char* source = (const char*)buffer;
	while (left > 0) {
		size_t count = min_c(left, sizeof(data));
		status_t status = user_memcpy(data, source, count);
		if (status != B_OK)
			return status;
		debug_serial_output_write(data, count);
		source += count;
		left -= count;
	}
	return B_OK;
}


static status_t
debug_serial_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	return B_DEV_INVALID_IOCTL;
}


static device_hooks sHooks = {
	debug_serial_open,
	debug_serial_close,
	debug_serial_free,
	debug_serial_control,
	debug_serial_read,
	debug_serial_write,
};


status_t
init_hardware()
{
	return B_OK;
}


status_t
init_driver()
{
	return B_OK;
}


void
uninit_driver()
{
}


const char**
publish_devices()
{
	static const char* sDevices[] = { DEVICE_NAME, NULL };
	return sDevices;
}


device_hooks*
find_device(const char* name)
{
	return &sHooks;
}
