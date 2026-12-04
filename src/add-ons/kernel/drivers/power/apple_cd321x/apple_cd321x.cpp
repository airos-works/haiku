/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The USB Type-C port controllers of Apple Silicon Macs ("apple,cd321x":
	the CD3217 and CD3218, Apple's variants of TI's TPS6598x), one behind
	each port, on the first I2C bus. A controller does everything the port
	needs by itself: it finds out what was plugged in, negotiates power and
	roles, switches VBUS. This driver only listens: it reads the port's
	status, takes the controller's interrupt, and tells the USB controller
	behind the port when something was plugged in or pulled and which data
	role the port has (usb_role_switch.h). The M1's USB controllers need to
	be told: they notice only the first connection after they were set up.

	Written after OpenBSD's tipd(4) (sys/dev/fdt/tipd.c, ISC) and m1n1's
	src/tps6598x.c (MIT): the registers, the way a register is read (its
	number, then a count byte and the bytes come back), the plug event bit
	of Apple's variant. The fields of the Status and Data Status registers
	are TI's (TPS65981/2/6 Host Interface Technical Reference Manual), as
	Linux' tipd driver also has them.

	Nothing here has run on hardware yet. The driver attaches only if its
	settings file says so:

		/boot/home/config/settings/kernel/drivers/apple_cd321x
			enable true
			# false: never write to the controller, take no interrupt, only
			# read its status every poll_interval
			interrupt true
			# ms between two looks at the status besides the interrupts
			# (0: only with interrupts)
			poll_interval 1000
			# ms a new plug is given to settle before its role is read
			debounce 300
			trace false

	What it does to the controller: with "interrupt true" it sets the
	interrupt mask to the plug event alone (as OpenBSD does) and clears the
	events it has seen; the mask found is put back when the driver goes.
	Nothing else is written: no command, no power state change (m1n1 has
	put the controllers into their running state).

	The interrupt is a pin of the SoC's pin controller that both
	controllers pull low while they have an unmasked event. The handler can
	not talk to them (I2C sleeps), so it disables the pin's interrupt and
	wakes the thread, which reads and clears the events of every controller
	and enables the pin again.

	At its start the driver reports what it finds once, marked as such
	(USB_PORT_ROLE_INITIAL): what is plugged in then was there for the USB
	controller's own start, which acts on it only if told to (its settings:
	"apple_usb3_initial", to bring such a device up at SuperSpeed with the
	plug's orientation known). Afterwards it reports changes
	of the role (cd321x_port_role()): "host" for a new connection where
	the port is the downstream facing one, "nothing" for a pulled plug,
	"device" for anything else that is plugged in, which the USB controller
	leaves alone. A port whose other end is a host (the lab's tether, a
	charger that is also a hub's upstream) never becomes a host through
	this.
*/


#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>
#include <device_manager.h>
#include <driver_settings.h>
#include <i2c.h>
#include <lock.h>
#include <usb_role_switch.h>
#include <util/AutoLock.h>

#include "apple_soc.h"
#include "cd321x_port.h"

extern "C" {
#include <libfdt.h>
}


#define CD321X_DRIVER_MODULE_NAME "drivers/power/apple_cd321x/driver_v1"
#define CD321X_SETTINGS "apple_cd321x"

#define TRACE(x...) do { if (sTrace) dprintf("apple_cd321x: " x); } while (0)
#define INFO(x...) dprintf("apple_cd321x: " x)
#define ERROR(x...) dprintf("apple_cd321x: " x)

// registers
#define TPS_MODE				0x03	// four characters, "APP " when it runs
#define TPS_INT_EVENT_1			0x14
#define TPS_INT_MASK_1			0x16
#define TPS_INT_CLEAR_1			0x18
#define TPS_STATUS				0x1a
#define TPS_SYSTEM_POWER_STATE	0x20	// 0: running (S0)
#define TPS_POWER_STATUS		0x3f
#define TPS_DATA_STATUS			0x5f
// the interrupt bits of Apple's variant are not the TPS6598x's
#define CD_INT_PLUG_EVENT		(1ull << 1)

#define CD321X_MAX_REGISTER		20


extern void* gFDT;

static device_manager_info* sDeviceManager;

struct cd321x_device {
	device_node*			node;
	i2c_device_interface*	i2c;
	i2c_device				i2c_cookie;
	int						fdt_node;
	int						usb_node;
		// the USB controller behind the port, or negative
	char					name[32];
	char					label[40];

	uint32					status;
	uint32					data_status;
	bool					data_status_valid;
	cd321x_role				role;
		// the last one told (or found at the start)
	bool					initial_told;
	uint64					saved_mask;
	bool					mask_changed;
	int32					read_errors;
	bool					on_interrupt_line;

	cd321x_device*			next;
};

// settings
static bool sTrace;
static bool sDPAltMode;
	// "dp_alt_mode true": DisplayPort alternate mode looked at, logged and
	// told to the USB controller (its PHY); off by default (apple-dpalt)
static bool sUseInterrupt = true;
static bigtime_t sPollInterval = 1000000;
static bigtime_t sDebounce = 300000;

// the devices and the thread that looks after them
static mutex sLock = MUTEX_INITIALIZER("apple cd321x");
static cd321x_device* sDevices;
static thread_id sWorker = -1;
static sem_id sWakeSem = -1;
	// deleted to end the thread

// the interrupt line the controllers share
static apple_gpio_interrupt sInterrupt = { -1, NULL, 0, 0, -1 };
static bool sInterruptInstalled;
static int sInterruptController = -1;
static spinlock sInterruptLock = B_SPINLOCK_INITIALIZER;
static int32 sInterruptCount;
static int32 sPolledEvents;
static int32 sIdleInterrupts;
	// in a row without an event to show for them
static bool sInterruptGivenUp;

// An interrupt that keeps coming without an event that could be cleared
// would keep the thread busy for nothing: after this many in a row the
// pin's interrupt stays off, and the ports are looked at by the clock.
#define CD321X_MAX_IDLE_INTERRUPTS	20


// #pragma mark - registers


/*!	A register is read by writing its number; the controller answers with
	the number of bytes it has and then the bytes, low byte first.
*/
static status_t
read_register(cd321x_device* device, uint8 reg, void* buffer, size_t length)
{
	uint8 data[CD321X_MAX_REGISTER + 1];
	if (length > CD321X_MAX_REGISTER)
		return B_BAD_VALUE;

	status_t status = device->i2c->acquire_bus(device->i2c_cookie);
	if (status != B_OK)
		return status;
	status = device->i2c->exec_command(device->i2c_cookie, I2C_OP_READ_STOP,
		&reg, 1, data, length + 1);
	device->i2c->release_bus(device->i2c_cookie);
	if (status != B_OK)
		return status;

	if (data[0] < length) {
		TRACE("%s: register %#x has %u bytes, not %" B_PRIuSIZE "\n",
			device->name, reg, data[0], length);
		return B_IO_ERROR;
	}
	memcpy(buffer, data + 1, length);
	return B_OK;
}


static status_t
write_register(cd321x_device* device, uint8 reg, const void* buffer,
	size_t length)
{
	uint8 data[CD321X_MAX_REGISTER + 1];
	if (length > CD321X_MAX_REGISTER)
		return B_BAD_VALUE;
	data[0] = length;
	memcpy(data + 1, buffer, length);

	status_t status = device->i2c->acquire_bus(device->i2c_cookie);
	if (status != B_OK)
		return status;
	status = device->i2c->exec_command(device->i2c_cookie, I2C_OP_WRITE_STOP,
		&reg, 1, data, length + 1);
	device->i2c->release_bus(device->i2c_cookie);
	return status;
}


static status_t
read_register32(cd321x_device* device, uint8 reg, uint32* _value)
{
	uint8 bytes[4];
	status_t status = read_register(device, reg, bytes, sizeof(bytes));
	if (status == B_OK) {
		*_value = bytes[0] | (bytes[1] << 8) | (bytes[2] << 16)
			| ((uint32)bytes[3] << 24);
	}
	return status;
}


static status_t
read_register64(cd321x_device* device, uint8 reg, uint64* _value)
{
	uint8 bytes[8];
	status_t status = read_register(device, reg, bytes, sizeof(bytes));
	if (status == B_OK) {
		uint64 value = 0;
		for (int i = 7; i >= 0; i--)
			value = (value << 8) | bytes[i];
		*_value = value;
	}
	return status;
}


static status_t
write_register64(cd321x_device* device, uint8 reg, uint64 value)
{
	uint8 bytes[8];
	for (int i = 0; i < 8; i++)
		bytes[i] = value >> (i * 8);
	return write_register(device, reg, bytes, sizeof(bytes));
}


// #pragma mark - the port


static const char*
role_name(cd321x_role role)
{
	switch (role) {
		case CD321X_ROLE_NONE:
			return "nothing plugged in";
		case CD321X_ROLE_HOST:
			return "host";
		default:
			return "device";
	}
}


/*!	Reads the two status registers. A Data Status register that cannot be
	read is reported as such, and the role is then never "host".
*/
static status_t
read_port(cd321x_device* device, uint32* _status, uint32* _dataStatus,
	bool* _dataStatusValid)
{
	status_t status = read_register32(device, TPS_STATUS, _status);
	if (status != B_OK)
		return status;
	*_dataStatus = 0;
	*_dataStatusValid = read_register32(device, TPS_DATA_STATUS, _dataStatus)
		== B_OK;
	return B_OK;
}


static void
log_port(cd321x_device* device, const char* what, uint32 status,
	bool dataStatusValid, uint32 dataStatus)
{
	INFO("%s (%s): %s: status %#" B_PRIx32 " (%s, connection state %" B_PRIu32
		", %s, power %s, data %s), data status %#" B_PRIx32 "%s: %s\n",
		device->name, device->label, what, status,
		(status & TPS_STATUS_PLUG_PRESENT) != 0 ? "plug" : "no plug",
		TPS_STATUS_CONNECTION_STATE(status),
		(status & TPS_STATUS_PLUG_FLIPPED) != 0 ? "flipped" : "not flipped",
		(status & TPS_STATUS_PORT_ROLE_SOURCE) != 0 ? "source" : "sink",
		(status & TPS_STATUS_DATA_ROLE_DFP) != 0 ? "downstream facing"
			: "upstream facing",
		dataStatus, dataStatusValid ? "" : " (not read)",
		role_name(cd321x_port_role(status, dataStatusValid, dataStatus)));
}


/*!	The DisplayPort alternate mode's state, with the DP SID Status register
	(the VDOs of the VESA standard) when the port controller has entered it.
*/
static void
log_dp(cd321x_device* device, const char* what, uint32 dataStatus)
{
	cd321x_dp_sid_status sid;
	bool haveSid = false;
	if ((dataStatus & TPS_DATA_STATUS_DP_CONNECTION) != 0) {
		uint8 bytes[TPS_DP_SID_STATUS_SIZE];
		status_t status = read_register(device, TPS_DP_SID_STATUS, bytes,
			sizeof(bytes));
		if (status == B_OK) {
			cd321x_parse_dp_sid(bytes, &sid);
			haveSid = true;
		} else
			INFO("%s: DP SID status not read: %s\n", device->name,
				strerror(status));
	}
	char line[512];
	cd321x_describe_dp(dataStatus, haveSid ? &sid : NULL, line, sizeof(line));
	INFO("%s (%s): %s: %s\n", device->name, device->label, what, line);
}


/*!	What the USB controller behind a port is to be told: gathered while
	the devices are looked at, delivered when the lock is released (the USB
	controller explores its bus for it, which waits for the device manager,
	which may be waiting for our lock in init_driver()).
*/
struct cd321x_report {
	int			usb_node;
	char		name[32];
	cd321x_role	role;
	bool		flipped;
	bool		initial;
	char		dp_pins;
		// the DisplayPort pin assignment, 0: none (or not looked at)
	bool		dp_hpd;
};

struct cd321x_reports {
	cd321x_report	reports[8];
	int32			count;
};


static void
add_report(cd321x_reports* reports, cd321x_device* device, cd321x_role role,
	bool flipped, bool initial = false)
{
	if (device->usb_node < 0) {
		TRACE("%s: no USB controller in the device tree\n", device->name);
		return;
	}
	if (reports->count >= (int32)B_COUNT_OF(reports->reports))
		return;
	cd321x_report& report = reports->reports[reports->count++];
	report.usb_node = device->usb_node;
	strlcpy(report.name, device->name, sizeof(report.name));
	report.role = role;
	report.flipped = flipped;
	report.initial = initial;
	report.dp_pins = 0;
	report.dp_hpd = false;
	if (sDPAltMode && role == CD321X_ROLE_HOST && device->data_status_valid) {
		report.dp_pins = cd321x_dp_pin_assignment(device->data_status);
		report.dp_hpd = (device->data_status & CD321X_DATA_STATUS_HPD_LEVEL)
			!= 0;
	}
}


/*!	Tells the USB controller behind a port its new role. No lock is held. */
static void
tell_usb_controller(const cd321x_report& report)
{
	usb_role_switch_module_info* roleSwitch;
	status_t status = get_module(USB_ROLE_SWITCH_MODULE_NAME,
		(module_info**)&roleSwitch);
	if (status != B_OK) {
		TRACE("%s: no USB role switch (%s)\n", report.name, strerror(status));
		return;
	}

	uint32 usbRole = report.role == CD321X_ROLE_HOST ? USB_PORT_ROLE_HOST
		: report.role == CD321X_ROLE_DEVICE ? USB_PORT_ROLE_DEVICE
		: USB_PORT_ROLE_NONE;
	uint32 flags = (report.flipped ? USB_PORT_ROLE_FLIPPED : 0)
		| (report.initial ? USB_PORT_ROLE_INITIAL : 0);
	if (report.dp_pins == 'D')
		flags |= USB_PORT_ROLE_DP_USB3;
	else if (report.dp_pins == 'C' || report.dp_pins == 'E')
		flags |= USB_PORT_ROLE_DP_ALL;
	if (report.dp_pins != 0 && report.dp_hpd)
		flags |= USB_PORT_ROLE_DP_HPD;
	status = roleSwitch->set_role(report.usb_node, usbRole, flags);
	put_module(USB_ROLE_SWITCH_MODULE_NAME);

	// B_ENTRY_NOT_FOUND: the USB controller is not ours (the port a
	// hypervisor keeps for itself); B_NOT_ALLOWED: switched off there
	if (status != B_OK && status != B_ENTRY_NOT_FOUND
		&& status != B_NOT_ALLOWED) {
		ERROR("%s: the USB controller did not take \"%s\": %s\n",
			report.name, role_name(report.role), strerror(status));
	} else {
		TRACE("%s: told the USB controller \"%s\": %s\n", report.name,
			role_name(report.role), strerror(status));
	}
}


/*!	Looks at one controller: takes and clears its events (when the
	interrupt is used), reads the port's status, and reports a changed role.
	\a interrupted: an interrupt woke the thread. \a _events is set if the
	controller had events, what the USB controller has to be told is added
	to \a reports. Returns an error if its events could not be
	read or cleared: its interrupt line is then still low.
*/
static status_t
check_device(cd321x_device* device, bool interrupted, bool* _events,
	cd321x_reports* reports)
{
	uint64 events = 0;
	if (sUseInterrupt && device->mask_changed) {
		status_t status = read_register64(device, TPS_INT_EVENT_1, &events);
		if (status == B_OK && events != 0)
			status = write_register64(device, TPS_INT_CLEAR_1, events);
		if (status != B_OK) {
			if (device->read_errors++ < 5) {
				ERROR("%s: events not read or cleared: %s\n", device->name,
					strerror(status));
			}
			return status;
		}
		if (events != 0) {
			*_events = true;
			TRACE("%s: events %#" B_PRIx64 "%s\n", device->name, events,
				interrupted ? "" : " (found without an interrupt)");
			if (!interrupted && (events & CD_INT_PLUG_EVENT) != 0
				&& device->on_interrupt_line
				&& atomic_add(&sPolledEvents, 1) < 5) {
				ERROR("%s: a plug event was found by looking, not by its "
					"interrupt (%" B_PRId32 " interrupts so far)\n",
					device->name, atomic_get(&sInterruptCount));
			}
		}
	}

	uint32 status, dataStatus;
	bool dataStatusValid;
	status_t result = read_port(device, &status, &dataStatus,
		&dataStatusValid);
	if (result != B_OK) {
		if (device->read_errors++ < 5)
			ERROR("%s: status not read: %s\n", device->name, strerror(result));
		return B_OK;
	}

	cd321x_role role = cd321x_port_role(status, dataStatusValid, dataStatus);
	bool plugChanged = ((status ^ device->status) & TPS_STATUS_PLUG_PRESENT)
		!= 0;
	const uint32 kDPBits = TPS_DATA_STATUS_DP_CONNECTION
		| TPS_DATA_STATUS_DP_SINK | (3u << 10) | CD321X_DATA_STATUS_HPD_IRQ
		| CD321X_DATA_STATUS_HPD_LEVEL;
	if (sDPAltMode && dataStatusValid
		&& ((dataStatus ^ device->data_status) & kDPBits) != 0) {
		// a display plugged into the adapter, or its HPD pulse: logged,
		// nothing else happens yet (the display coprocessor would act)
		log_dp(device, "changed", dataStatus);
	}
	if (role == device->role && !plugChanged) {
		device->status = status;
		device->data_status = dataStatus;
		device->data_status_valid = dataStatusValid;
		return B_OK;
	}

	// Something new is plugged in, or the role changed: the controller
	// needs a moment to settle the roles with the other end.
	if (role != CD321X_ROLE_NONE) {
		snooze(sDebounce);
		result = read_port(device, &status, &dataStatus, &dataStatusValid);
		if (result != B_OK) {
			if (device->read_errors++ < 5) {
				ERROR("%s: status not read: %s\n", device->name,
					strerror(result));
			}
			return B_OK;
		}
		role = cd321x_port_role(status, dataStatusValid, dataStatus);
	}

	log_port(device, "changed", status, dataStatusValid, dataStatus);

	// A plug that went and came back within one look (or a role that
	// changed with the plug in place) is an unplug and a new connection.
	cd321x_role previous = device->role;
	device->status = status;
	device->data_status = dataStatus;
	device->data_status_valid = dataStatusValid;
	device->role = role;

	bool flipped = (status & TPS_STATUS_PLUG_FLIPPED) != 0;
	if (role == previous) {
		if (role == CD321X_ROLE_NONE || !plugChanged)
			return B_OK;
		add_report(reports, device, CD321X_ROLE_NONE, false);
	} else if (previous != CD321X_ROLE_NONE && role != CD321X_ROLE_NONE)
		add_report(reports, device, CD321X_ROLE_NONE, false);
	add_report(reports, device, role, flipped);
	return B_OK;
}


// #pragma mark - interrupt and thread


static int32
cd321x_interrupt(void* data)
{
	acquire_spinlock(&sInterruptLock);
	if (!apple_gpio_interrupt_pending(&sInterrupt)) {
		// another pin of the group
		release_spinlock(&sInterruptLock);
		return B_UNHANDLED_INTERRUPT;
	}
	// The line stays low until the events are cleared, which takes I2C:
	// the pin's interrupt is off until the thread has done that.
	apple_gpio_interrupt_disable(&sInterrupt);
	apple_gpio_interrupt_acknowledge(&sInterrupt);
	release_spinlock(&sInterruptLock);

	atomic_add(&sInterruptCount, 1);
	release_sem_etc(sWakeSem, 1, B_DO_NOT_RESCHEDULE);
	return B_INVOKE_SCHEDULER;
}


static int32
cd321x_worker(void* data)
{
	sem_id wakeSem = (sem_id)(addr_t)data;

	while (true) {
		bigtime_t timeout = sPollInterval > 0 ? sPollInterval
			: B_INFINITE_TIMEOUT;
		status_t status = acquire_sem_etc(wakeSem, 1, B_RELATIVE_TIMEOUT,
			timeout);
		if (status == B_BAD_SEM_ID)
			break;
		bool interrupted = status == B_OK;

		MutexLocker locker(sLock);
		if (sWakeSem != wakeSem)
			break;
		// (more interrupts may have come since: one look serves them all)
		int32 count;
		if (get_sem_count(wakeSem, &count) == B_OK && count > 0)
			acquire_sem_etc(wakeSem, count, B_RELATIVE_TIMEOUT, 0);

		bool events = false;
		bool lineClear = true;
		cd321x_reports reports;
		reports.count = 0;
		for (cd321x_device* device = sDevices; device != NULL;
				device = device->next) {
			if (!device->initial_told) {
				// what was found at the start, once
				device->initial_told = true;
				add_report(&reports, device, device->role,
					(device->status & TPS_STATUS_PLUG_FLIPPED) != 0, true);
			}
			if (check_device(device, interrupted, &events, &reports) != B_OK
				&& device->on_interrupt_line) {
				lineClear = false;
			}
		}

		if (sInterruptInstalled && !sInterruptGivenUp) {
			if (events)
				sIdleInterrupts = 0;
			else if (interrupted
				&& ++sIdleInterrupts > CD321X_MAX_IDLE_INTERRUPTS) {
				ERROR("%d interrupts in a row without an event: the "
					"interrupt stays off, the ports are looked at every %"
					B_PRIdBIGTIME " ms\n", CD321X_MAX_IDLE_INTERRUPTS,
					(sPollInterval == 0 ? 1000000 : sPollInterval) / 1000);
				sInterruptGivenUp = true;
				if (sPollInterval == 0)
					sPollInterval = 1000000;
			}
			// A controller that did not let its events be cleared still
			// pulls the line: the interrupt would come back at once. It
			// stays off until a later look gets through.
			if (lineClear && !sInterruptGivenUp) {
				InterruptsSpinLocker interruptLocker(sInterruptLock);
				apple_gpio_interrupt_enable(&sInterrupt);
			}
		}

		locker.Unlock();
		for (int32 i = 0; i < reports.count; i++)
			tell_usb_controller(reports.reports[i]);
	}
	return 0;
}


/*!	The interrupt of \a device: the first device's pin becomes the line,
	a later device is on it if its "interrupts" name the same pin.
	sLock is held.
*/
static void
set_up_interrupt(cd321x_device* device)
{
	if (!sUseInterrupt)
		return;

	apple_gpio_interrupt interrupt = { -1, NULL, 0, 0, -1 };
	if (sInterruptInstalled) {
		// only to compare: which pin of which controller
		int length;
		const fdt32_t* cells = (const fdt32_t*)fdt_getprop(gFDT,
			device->fdt_node, "interrupts", &length);
		const fdt32_t* parent = (const fdt32_t*)fdt_getprop(gFDT,
			device->fdt_node, "interrupt-parent", &length);
		device->on_interrupt_line = cells != NULL && parent != NULL
			&& fdt32_to_cpu(cells[0]) == sInterrupt.pin
			&& fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(*parent))
				== sInterruptController;
		if (!device->on_interrupt_line) {
			INFO("%s: its interrupt is another pin than the first "
				"controller's: looked at every %" B_PRIdBIGTIME " ms only\n",
				device->name, sPollInterval / 1000);
		}
		return;
	}

	status_t status = apple_gpio_interrupt_init(device->fdt_node, 0,
		&interrupt, device->name);
	if (status == B_OK) {
		sInterrupt = interrupt;
		status = install_io_interrupt_handler(sInterrupt.vector,
			cd321x_interrupt, NULL, 0);
		if (status != B_OK)
			apple_gpio_interrupt_uninit(&sInterrupt);
	}
	if (status != B_OK) {
		ERROR("%s: no interrupt (%s): looked at every %" B_PRIdBIGTIME
			" ms only\n", device->name, strerror(status),
			sPollInterval / 1000);
		return;
	}

	int length;
	const fdt32_t* parent = (const fdt32_t*)fdt_getprop(gFDT,
		device->fdt_node, "interrupt-parent", &length);
	sInterruptController = parent != NULL
		? fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(*parent)) : -1;
	sInterruptInstalled = true;
	device->on_interrupt_line = true;
	// (enabled by the thread after its first look)
}


// #pragma mark - driver


static bool
load_settings()
{
	// On by default since 2026-12-02 (the M1 iMac: plugs and unplugs both
	// ways round, with someone at the Mac), reading the ports' status once
	// a second: the interrupt has not been tried on hardware. Without a
	// settings file these are the defaults (a NULL handle gives them).
	void* settings = load_driver_settings(CD321X_SETTINGS);
	bool enabled = get_driver_boolean_parameter(settings, "enable", true,
		true);
	sTrace = get_driver_boolean_parameter(settings, "trace", false, true);
	sDPAltMode = get_driver_boolean_parameter(settings, "dp_alt_mode", false,
		true);
	sUseInterrupt = get_driver_boolean_parameter(settings, "interrupt", false,
		true);
	const char* value = get_driver_parameter(settings, "poll_interval", "1000",
		"1000");
	sPollInterval = (bigtime_t)strtoul(value, NULL, 10) * 1000;
	if (sPollInterval != 0 && sPollInterval < 100000)
		sPollInterval = 100000;
	if (sPollInterval == 0 && !sUseInterrupt)
		sPollInterval = 1000000;
	value = get_driver_parameter(settings, "debounce", "300", "300");
	sDebounce = (bigtime_t)strtoul(value, NULL, 10) * 1000;
	if (sDebounce > 2000000)
		sDebounce = 2000000;
	unload_driver_settings(settings);
	return enabled;
}


static float
supports_device(device_node* parent)
{
	// nothing for any other machine
	if (!apple_soc_present())
		return 0.0f;

	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK) {
		return -1.0f;
	}
	if (strcmp(bus, "i2c") != 0)
		return 0.0f;

	// one "fdt/compatible" attribute for each string of the property
	bool compatible = false;
	device_attr* attr = NULL;
	while (sDeviceManager->get_next_attr(parent, &attr) == B_OK) {
		if (strcmp(attr->name, I2C_DEVICE_FDT_COMPATIBLE_ITEM) == 0
			&& attr->type == B_STRING_TYPE
			&& strcmp(attr->value.string, "apple,cd321x") == 0) {
			compatible = true;
		}
	}
	if (!compatible)
		return 0.0f;

	// not yet run on hardware: only when asked for
	if (!load_settings())
		return 0.0f;

	return 0.8f;
}


static status_t
register_device(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "Apple USB Type-C port controller" } },
		// nothing opens this driver: it has to stay for its interrupt and
		// its thread (and keeps the I2C bus above it initialized)
		{ B_DEVICE_FLAGS, B_UINT32_TYPE, { .ui32 = B_KEEP_DRIVER_LOADED } },
		{}
	};
	return sDeviceManager->register_node(parent, CD321X_DRIVER_MODULE_NAME,
		attrs, NULL, NULL);
}


static status_t
init_driver(device_node* node, void** _cookie)
{
	if (gFDT == NULL)
		return B_NO_INIT;
	load_settings();

	cd321x_device* device = new(std::nothrow) cd321x_device;
	if (device == NULL)
		return B_NO_MEMORY;
	memset(device, 0, sizeof(*device));
	device->node = node;

	device_node* parent = sDeviceManager->get_parent_node(node);
	status_t status = sDeviceManager->get_driver(parent,
		(driver_module_info**)&device->i2c, (void**)&device->i2c_cookie);
	uint32 fdtNode = 0;
	if (status == B_OK) {
		status = sDeviceManager->get_attr_uint32(parent,
			I2C_DEVICE_FDT_NODE_ITEM, &fdtNode, false);
	}
	const char* name = NULL;
	if (status == B_OK) {
		sDeviceManager->get_attr_string(parent, I2C_DEVICE_FDT_NAME_ITEM,
			&name, false);
	}
	strlcpy(device->name, name != NULL ? name : "usb-pd",
		sizeof(device->name));
	sDeviceManager->put_node(parent);
	if (status != B_OK) {
		delete device;
		return status;
	}

	device->fdt_node = fdtNode;
	device->usb_node = cd321x_fdt_usb_controller(gFDT, device->fdt_node);
	const char* label = cd321x_fdt_label(gFDT, device->fdt_node);
	strlcpy(device->label, label != NULL ? label : "no label",
		sizeof(device->label));

	// What the controller says of itself: this is also the first transfer,
	// and the one that fails if the bus or the address is wrong.
	uint8 mode[4];
	status = read_register(device, TPS_MODE, mode, sizeof(mode));
	if (status != B_OK) {
		ERROR("%s: does not answer: %s\n", device->name, strerror(status));
		delete device;
		return status;
	}
	uint8 powerState = 0xff;
	read_register(device, TPS_SYSTEM_POWER_STATE, &powerState, 1);
	uint8 powerStatus[2] = {};
	read_register(device, TPS_POWER_STATUS, powerStatus, sizeof(powerStatus));
	uint64 mask = 0, events = 0;
	status_t maskStatus = read_register64(device, TPS_INT_MASK_1, &mask);
	read_register64(device, TPS_INT_EVENT_1, &events);

	status = read_port(device, &device->status, &device->data_status,
		&device->data_status_valid);
	if (status != B_OK) {
		ERROR("%s: status not read: %s\n", device->name, strerror(status));
		delete device;
		return status;
	}
	device->role = cd321x_port_role(device->status, device->data_status_valid,
		device->data_status);

	char usbName[48] = "none in the device tree";
	if (device->usb_node >= 0) {
		const char* usb = fdt_get_name(gFDT, device->usb_node, NULL);
		strlcpy(usbName, usb != NULL ? usb : "?", sizeof(usbName));
	}
	INFO("%s (%s): mode \"%c%c%c%c\", power state %u, power status %#x, "
		"interrupt mask %#" B_PRIx64 ", events %#" B_PRIx64 ", USB controller "
		"%s\n", device->name, device->label,
		mode[0] >= 0x20 && mode[0] < 0x7f ? mode[0] : '?',
		mode[1] >= 0x20 && mode[1] < 0x7f ? mode[1] : '?',
		mode[2] >= 0x20 && mode[2] < 0x7f ? mode[2] : '?',
		mode[3] >= 0x20 && mode[3] < 0x7f ? mode[3] : '?',
		powerState, powerStatus[0] | (powerStatus[1] << 8), mask, events,
		usbName);
	log_port(device, "at the start", device->status,
		device->data_status_valid, device->data_status);
	if (sDPAltMode && device->data_status_valid)
		log_dp(device, "at the start", device->data_status);

	MutexLocker locker(sLock);

	if (sWorker < 0) {
		sWakeSem = create_sem(0, "apple cd321x wake");
		if (sWakeSem < 0) {
			delete device;
			return sWakeSem;
		}
		sWorker = spawn_kernel_thread(cd321x_worker, "apple cd321x",
			B_NORMAL_PRIORITY, (void*)(addr_t)sWakeSem);
		if (sWorker < 0) {
			status = sWorker;
			delete_sem(sWakeSem);
			sWakeSem = -1;
			sWorker = -1;
			delete device;
			return status;
		}
		sIdleInterrupts = 0;
		sInterruptGivenUp = false;
		resume_thread(sWorker);
	}

	set_up_interrupt(device);

	// Only the plug event may pull the interrupt line (the mask found is
	// what Apple's boot loader left, or nothing where m1n1 keeps the port).
	if (sUseInterrupt && device->on_interrupt_line && maskStatus == B_OK) {
		device->saved_mask = mask;
		status = write_register64(device, TPS_INT_MASK_1, CD_INT_PLUG_EVENT);
		if (status == B_OK)
			device->mask_changed = true;
		else {
			ERROR("%s: interrupt mask not written: %s\n", device->name,
				strerror(status));
		}
	}

	device->next = sDevices;
	sDevices = device;

	// a first look now: it also enables the interrupt
	release_sem(sWakeSem);

	*_cookie = device;
	return B_OK;
}


static void
uninit_driver(void* cookie)
{
	cd321x_device* device = (cd321x_device*)cookie;

	MutexLocker locker(sLock);
	for (cd321x_device** link = &sDevices; *link != NULL;
			link = &(*link)->next) {
		if (*link == device) {
			*link = device->next;
			break;
		}
	}
	if (device->mask_changed)
		write_register64(device, TPS_INT_MASK_1, device->saved_mask);

	if (sDevices == NULL) {
		if (sInterruptInstalled) {
			{
				InterruptsSpinLocker interruptLocker(sInterruptLock);
				apple_gpio_interrupt_disable(&sInterrupt);
			}
			remove_io_interrupt_handler(sInterrupt.vector, cd321x_interrupt,
				NULL);
			apple_gpio_interrupt_uninit(&sInterrupt);
			sInterruptInstalled = false;
			sInterruptController = -1;
		}
		// the thread ends when its semaphore goes
		thread_id worker = sWorker;
		sem_id wakeSem = sWakeSem;
		sWorker = -1;
		sWakeSem = -1;
		locker.Unlock();

		delete_sem(wakeSem);
		if (worker >= 0)
			wait_for_thread(worker, NULL);
	}

	delete device;
}


static status_t
std_ops(int32 op, ...)
{
	switch (op) {
		case B_MODULE_INIT:
		case B_MODULE_UNINIT:
			return B_OK;
		default:
			return B_ERROR;
	}
}


static driver_module_info sCD321xDriver = {
	{
		CD321X_DRIVER_MODULE_NAME,
		0,
		std_ops
	},

	supports_device,
	register_device,
	init_driver,
	uninit_driver,
	NULL,	// register_child_devices
	NULL,	// rescan_child_devices
	NULL,	// device_removed
};


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{}
};

module_info* modules[] = {
	(module_info*)&sCD321xDriver,
	NULL
};
