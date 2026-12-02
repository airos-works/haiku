/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*	The power button of Apple Silicon Macs, published as
	/dev/power/button/power in acpi_button's form: a read gives a value
	other than 0 once after a press, and select() reports one; power_daemon
	then has the registrar shut the system down, as for the power button of
	every other machine.

	The press comes as a notification of the system management controller
	(the apple_smc module hands them over): type 0x7201, "power button" (1,
	or 6 where it is also the Touch ID sensor) pressed (1) or released (0);
	"held a moment" (0xfe) while it stays down; "held long" (0) just before
	the controller cuts the power by itself, about four seconds later
	(Linux' macsmc-input.c, GPL-2.0-only OR MIT, used under MIT; OpenBSD's
	aplsmc.c).

	A press reads as 2, not 1: "ask the user first". On these machines a
	system that switched itself off stays off until someone presses the
	button again (there is no "power on after a power failure" for it), so
	power_daemon shows the registrar's "Shut down?" dialog instead of going
	ahead, and without a desktop to show it on, does nothing. A long press
	is the hardware's own: the controller switches off whatever the system
	does; the file systems are synced in the seconds that are left.

	A press is also the wake event that ends a sleep (suspend to idle,
	arch_s2idle.cpp): the apple_smc module hands the notification over from
	the sleeping thread then. power_daemon does not take the press that
	woke the machine for one that asks to shut it down.

	Settings (/boot/home/config/settings/kernel/drivers/apple_smc_button):
		enable false	the controller's notifications stay off
*/


#include <stdio.h>
#include <string.h>

#include <Drivers.h>
#include <KernelExport.h>
#include <driver_settings.h>
#include <fs/select_sync_pool.h>
#include <kdevice_manager.h>
#include <lock.h>
#include <syscalls.h>
#include <util/AutoLock.h>

#include "apple_smc.h"

extern "C" {
#include <libfdt.h>
}


extern void* gFDT;

int32 api_version = B_CUR_DRIVER_API_VERSION;

#define TRACE(x...) dprintf("apple_smc_button: " x)

// what the notification's middle byte says
#define BUTTON_POWER			0x01
#define BUTTON_TOUCH_ID			0x06
#define BUTTON_HELD_A_MOMENT	0xfe
#define BUTTON_HELD_LONG		0x00

// what a read gives (power_button_monitor.cpp)
#define PRESSED_ASK_FIRST		2

static const char* sDeviceNames[] = { "power/button/power", NULL };

static apple_smc_module_info* sSMC;
static mutex sLock = MUTEX_INITIALIZER("apple smc button");
static uint8 sPressed;
static select_sync_pool* sSelectPool;
static int32 sPresses;


static bool
button_notification(void* cookie, uint32 event)
{
	if (APPLE_SMC_EVENT_TYPE(event) != APPLE_SMC_EVENT_BUTTON)
		return false;

	uint32 button = APPLE_SMC_EVENT_SUBTYPE(event);
	bool down = APPLE_SMC_EVENT_STATE(event) != 0;
	switch (button) {
		case BUTTON_POWER:
		case BUTTON_TOUCH_ID:
		{
			if (!down)
				return true;
			device_manager_wakeup_event("power button");
			MutexLocker locker(sLock);
			sPressed = PRESSED_ASK_FIRST;
			if (sSelectPool != NULL)
				notify_select_event_pool(sSelectPool, B_SELECT_READ);
			locker.Unlock();
			TRACE("the power button was pressed (%" B_PRId32 ")\n",
				atomic_add(&sPresses, 1) + 1);
			return true;
		}
		case BUTTON_HELD_A_MOMENT:
			TRACE("the power button is held down\n");
			return true;
		case BUTTON_HELD_LONG:
			if (!down)
				return true;
			// the controller cuts the power in a few seconds: what is in
			// the file system caches goes to the disk first
			TRACE("the power button is held long: the machine switches off "
				"in a few seconds; syncing\n");
			_kern_sync();
			TRACE("synced\n");
			return true;
		default:
			return false;
	}
}


//	#pragma mark - device


static status_t
button_open(const char* name, uint32 flags, void** _cookie)
{
	*_cookie = NULL;
	return B_OK;
}


static status_t
button_close(void* cookie)
{
	return B_OK;
}


static status_t
button_free(void* cookie)
{
	return B_OK;
}


static status_t
button_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	return B_DEV_INVALID_IOCTL;
}


static status_t
button_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	if (*_length < 1)
		return B_IO_ERROR;
	MutexLocker locker(sLock);
	if (user_memcpy(buffer, &sPressed, 1) != B_OK)
		return B_BAD_ADDRESS;
	sPressed = 0;
	*_length = 1;
	return B_OK;
}


static status_t
button_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	return B_NOT_ALLOWED;
}


static status_t
button_select(void* cookie, uint8 event, uint32 ref, selectsync* sync)
{
	if (event != B_SELECT_READ)
		return B_BAD_VALUE;
	MutexLocker locker(sLock);
	status_t status = add_select_sync_pool_entry(&sSelectPool, sync, event);
	if (status == B_OK && sPressed != 0)
		notify_select_event(sync, event);
	return status;
}


static status_t
button_deselect(void* cookie, uint8 event, selectsync* sync)
{
	if (event != B_SELECT_READ)
		return B_BAD_VALUE;
	MutexLocker locker(sLock);
	return remove_select_sync_pool_entry(&sSelectPool, sync, event);
}


static device_hooks sDeviceHooks = {
	button_open,
	button_close,
	button_free,
	button_control,
	button_read,
	button_write,
	button_select,
	button_deselect
};


//	#pragma mark - driver


status_t
init_hardware()
{
	if (gFDT == NULL
		|| fdt_node_offset_by_compatible(gFDT, -1, "apple,smc") < 0)
		return B_DEVICE_NOT_FOUND;
	return B_OK;
}


status_t
init_driver()
{
	if (init_hardware() != B_OK)
		return B_DEVICE_NOT_FOUND;

	void* settings = load_driver_settings("apple_smc_button");
	bool enabled = get_driver_boolean_parameter(settings, "enable", true,
		true);
	unload_driver_settings(settings);
	if (!enabled) {
		TRACE("off (settings)\n");
		return B_DEVICE_NOT_FOUND;
	}

	status_t status = get_module(APPLE_SMC_MODULE_NAME, (module_info**)&sSMC);
	if (status != B_OK)
		return status;
	status = sSMC->set_notification_hook(&button_notification, NULL);
	if (status != B_OK) {
		TRACE("no notifications of the controller: %s\n", strerror(status));
		put_module(APPLE_SMC_MODULE_NAME);
		sSMC = NULL;
		return status;
	}
	return B_OK;
}


void
uninit_driver()
{
	if (sSMC != NULL) {
		sSMC->set_notification_hook(NULL, NULL);
		put_module(APPLE_SMC_MODULE_NAME);
		sSMC = NULL;
	}
}


const char**
publish_devices()
{
	return sDeviceNames;
}


device_hooks*
find_device(const char* name)
{
	return &sDeviceHooks;
}
