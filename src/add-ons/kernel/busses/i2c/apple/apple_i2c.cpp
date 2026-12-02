/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The I2C controllers of Apple's M1 family ("apple,i2c"), the SMBus
	controller of the PA Semi PWRficient that Apple kept. On an M1 iMac bus 0
	has the two USB Type-C port controllers (0x38, 0x3f) and bus 1 the
	headphone jack's codec (0x48).

	Written after OpenBSD's apliic(4) (sys/arch/arm64/dev/apliic.c, ISC) and
	m1n1's src/i2c.c (MIT): the register layout, and the way a transfer is
	written into the transmit FIFO as a whole (the address with a start flag,
	the bytes, a stop flag on the last one, or a read command with a count)
	and then waited for.

	Nothing here has run on hardware yet. The driver therefore attaches only
	if its settings file says so:

		/boot/home/config/settings/kernel/drivers/apple_i2c
			enable true
			# trace true		logs every transfer

	It polls: a transfer of a few bytes takes a millisecond at 100 kHz, and
	the callers are threads. The controller's interrupt is left alone.
	The pins are used as the firmware left them (m1n1 talks to the port
	controllers over bus 0 before it starts a payload).

	Devices: every enabled child node of the controller's node in the
	device tree becomes an I2C device node with the "fdt/..." attributes
	(i2c.h), which is what a device's driver matches.
*/


#include <new>
#include <stdio.h>
#include <string.h>

#include <KernelExport.h>
#include <bus/FDT.h>
#include <device_manager.h>
#include <driver_settings.h>
#include <i2c.h>
#include <lock.h>

#include "apple_soc.h"

extern "C" {
#include <libfdt.h>
}


#define APPLE_I2C_DRIVER_MODULE_NAME "busses/i2c/apple_i2c/driver_v1"
#define APPLE_I2C_SETTINGS "apple_i2c"

#define TRACE(x...) do { if (sTrace) dprintf("apple_i2c: " x); } while (0)
#define INFO(x...) dprintf("apple_i2c: " x)
#define ERROR(x...) dprintf("apple_i2c: " x)

// registers
#define I2C_MTXFIFO				0x00
#define  I2C_MTXFIFO_DATA_MASK	0xff
#define  I2C_MTXFIFO_START		(1 << 8)
#define  I2C_MTXFIFO_STOP		(1 << 9)
#define  I2C_MTXFIFO_READ		(1 << 10)
#define I2C_MRXFIFO				0x04
#define  I2C_MRXFIFO_DATA_MASK	0xff
#define  I2C_MRXFIFO_EMPTY		(1 << 8)
#define I2C_SMSTA				0x14
#define  I2C_SMSTA_MTN			(1 << 21)	// no acknowledge
#define  I2C_SMSTA_XEN			(1 << 27)	// transfer ended
#define  I2C_SMSTA_XBUSY		(1 << 28)	// transfer in progress
#define I2C_CTL					0x1c
#define  I2C_CTL_CLK_MASK		0xff
#define  I2C_CTL_MTR			(1 << 9)	// empties the transmit FIFO
#define  I2C_CTL_MRR			(1 << 10)	// empties the receive FIFO
#define  I2C_CTL_EN				(1 << 11)	// revision 6 and later
#define I2C_REV					0x28
#define I2C_REGISTERS_SIZE		0x2c

// A read's length is a byte in the FIFO entry that starts it. Nothing says
// how deep the transmit FIFO is: the references write whole transfers of up
// to 66 bytes into it (the port controllers' registers), so that is as far
// as a write goes here.
#define I2C_MAX_READ			255
#define I2C_MAX_WRITE			72

// A transfer is over within its length at 100 kHz (90 us a byte); the
// references wait 50 and 100 ms.
#define I2C_TRANSFER_TIMEOUT	100000
#define I2C_POLL_INTERVAL		100


extern void* gFDT;

static device_manager_info* sDeviceManager;
static i2c_for_controller_interface* sI2C;
static bool sTrace;


struct apple_i2c_bus {
	device_node*		node;
	i2c_bus				bus;
	int					fdt_node;
	char				name[32];

	area_id				area;
	volatile uint8*		registers;
	uint32				revision;
	uint32				divider;

	mutex				lock;
	int32				busy;
};


static inline uint32
read32(apple_i2c_bus* bus, uint32 offset)
{
	return *(volatile uint32*)(bus->registers + offset);
}


static inline void
write32(apple_i2c_bus* bus, uint32 offset, uint32 value)
{
	*(volatile uint32*)(bus->registers + offset) = value;
	memory_full_barrier();
}


static bool
settings_enabled()
{
	// On by default since 2026-12-02: run on the M1 iMac (both buses
	// scanned; the USB-C port controllers and the headphone codec on them
	// work). "enable false" turns it off.
	void* settings = load_driver_settings(APPLE_I2C_SETTINGS);
	bool enabled = get_driver_boolean_parameter(settings, "enable", true,
		true);
	sTrace = get_driver_boolean_parameter(settings, "trace", false, true);
	unload_driver_settings(settings);
	return enabled;
}


static bool
fdt_has_string(fdt_device_module_info* fdt, fdt_device* device,
	const char* property, const char* value)
{
	int length;
	const char* data = (const char*)fdt->get_prop(device, property, &length);
	while (data != NULL && length > 0) {
		const char* end = (const char*)memchr(data, 0, length);
		if (end == NULL)
			return false;
		if (strcmp(data, value) == 0)
			return true;
		length -= end - data + 1;
		data = end + 1;
	}
	return false;
}


static bool
fdt_node_enabled(int node)
{
	int length;
	const char* status = (const char*)fdt_getprop(gFDT, node, "status",
		&length);
	return status == NULL || strcmp(status, "okay") == 0
		|| strcmp(status, "ok") == 0;
}


// #pragma mark - transfers


/*!	Empties both FIFOs and clears what the last transfer left in the status
	register (m1n1 does both before every transfer, OpenBSD the second).
*/
static void
reset_transfer(apple_i2c_bus* bus)
{
	write32(bus, I2C_CTL, read32(bus, I2C_CTL) | I2C_CTL_MTR | I2C_CTL_MRR);
	write32(bus, I2C_SMSTA, read32(bus, I2C_SMSTA));
}


/*!	Waits for the transfer in the FIFO to end. B_DEV_NOT_READY: nobody
	acknowledged (no device at the address, or one that refused a byte).
*/
static status_t
wait_for_transfer(apple_i2c_bus* bus)
{
	bigtime_t deadline = system_time() + I2C_TRANSFER_TIMEOUT;
	uint32 status;
	while (true) {
		status = read32(bus, I2C_SMSTA);
		if ((status & (I2C_SMSTA_XEN | I2C_SMSTA_MTN)) != 0)
			break;
		if (system_time() > deadline) {
			// once more: the thread may have been away for long
			status = read32(bus, I2C_SMSTA);
			break;
		}
		snooze(I2C_POLL_INTERVAL);
	}

	if ((status & I2C_SMSTA_MTN) != 0) {
		TRACE("%s: no acknowledge (status %#" B_PRIx32 ")\n", bus->name,
			status);
		reset_transfer(bus);
		return B_DEV_NOT_READY;
	}
	if ((status & I2C_SMSTA_XEN) == 0) {
		ERROR("%s: transfer timed out (status %#" B_PRIx32 ")\n", bus->name,
			status);
		reset_transfer(bus);
		return B_TIMED_OUT;
	}

	write32(bus, I2C_SMSTA, I2C_SMSTA_XEN);
	return B_OK;
}


/*!	One transfer: the command bytes are written first; then, for a read,
	a repeated start and \a dataLength bytes read, for a write the data
	bytes follow the command's. Always ends with a stop: the controller
	takes a transfer as a whole.
*/
static status_t
transfer(apple_i2c_bus* bus, i2c_op op, i2c_addr address, const uint8* command,
	size_t commandLength, uint8* data, size_t dataLength)
{
	if (!IS_STOP_OP(op))
		return B_NOT_SUPPORTED;
	if (address > 0x7f)
		return B_BAD_VALUE;
	if (commandLength == 0 && dataLength == 0)
		return B_BAD_VALUE;
	if (IS_READ_OP(op)) {
		if (dataLength > I2C_MAX_READ || commandLength > I2C_MAX_WRITE)
			return B_BAD_VALUE;
	} else if (commandLength + dataLength > I2C_MAX_WRITE)
		return B_BAD_VALUE;

	reset_transfer(bus);

	if (commandLength > 0) {
		write32(bus, I2C_MTXFIFO, I2C_MTXFIFO_START | (address << 1));
		for (size_t i = 0; i + 1 < commandLength; i++)
			write32(bus, I2C_MTXFIFO, command[i]);
		write32(bus, I2C_MTXFIFO, command[commandLength - 1]
			| (dataLength == 0 ? I2C_MTXFIFO_STOP : 0));
	}

	if (dataLength == 0)
		return wait_for_transfer(bus);

	if (IS_READ_OP(op)) {
		write32(bus, I2C_MTXFIFO, I2C_MTXFIFO_START | (address << 1) | 1);
		write32(bus, I2C_MTXFIFO, I2C_MTXFIFO_READ | dataLength
			| I2C_MTXFIFO_STOP);
		status_t status = wait_for_transfer(bus);
		if (status != B_OK)
			return status;
		for (size_t i = 0; i < dataLength; i++) {
			uint32 value = read32(bus, I2C_MRXFIFO);
			if ((value & I2C_MRXFIFO_EMPTY) != 0) {
				ERROR("%s: address %#x: %" B_PRIuSIZE " of %" B_PRIuSIZE
					" bytes received\n", bus->name, address, i, dataLength);
				reset_transfer(bus);
				return B_IO_ERROR;
			}
			data[i] = value & I2C_MRXFIFO_DATA_MASK;
		}
		return B_OK;
	}

	if (commandLength == 0)
		write32(bus, I2C_MTXFIFO, I2C_MTXFIFO_START | (address << 1));
	for (size_t i = 0; i + 1 < dataLength; i++)
		write32(bus, I2C_MTXFIFO, data[i]);
	write32(bus, I2C_MTXFIFO, data[dataLength - 1] | I2C_MTXFIFO_STOP);
	return wait_for_transfer(bus);
}


// #pragma mark - controller interface


static void
set_i2c_bus(i2c_bus_cookie cookie, i2c_bus bus)
{
	((apple_i2c_bus*)cookie)->bus = bus;
}


static status_t
exec_command(i2c_bus_cookie cookie, i2c_op op, i2c_addr slaveAddress,
	const void* cmdBuffer, size_t cmdLength, void* dataBuffer,
	size_t dataLength)
{
	apple_i2c_bus* bus = (apple_i2c_bus*)cookie;
	if ((cmdLength > 0 && cmdBuffer == NULL)
		|| (dataLength > 0 && dataBuffer == NULL)) {
		return B_BAD_VALUE;
	}

	// A device's driver holds the bus (acquire_bus) around its transfers;
	// this catches one that does not.
	if (atomic_test_and_set(&bus->busy, 1, 0) != 0)
		return B_BUSY;

	status_t status = transfer(bus, op, slaveAddress, (const uint8*)cmdBuffer,
		cmdLength, (uint8*)dataBuffer, dataLength);

	if (sTrace) {
		const uint8* command = (const uint8*)cmdBuffer;
		const uint8* data = (const uint8*)dataBuffer;
		dprintf("apple_i2c: %s: %s %#x, command %" B_PRIuSIZE " [%02x], data %"
			B_PRIuSIZE " [%02x %02x %02x %02x]: %s\n", bus->name,
			IS_READ_OP(op) ? "read" : "write", slaveAddress, cmdLength,
			cmdLength > 0 ? command[0] : 0, dataLength,
			dataLength > 0 ? data[0] : 0, dataLength > 1 ? data[1] : 0,
			dataLength > 2 ? data[2] : 0, dataLength > 3 ? data[3] : 0,
			strerror(status));
	}

	atomic_set(&bus->busy, 0);
	return status;
}


/*!	The devices on the bus are the child nodes of the controller's node. */
static status_t
scan_bus(i2c_bus_cookie cookie)
{
	apple_i2c_bus* bus = (apple_i2c_bus*)cookie;
	if (bus->bus == NULL || gFDT == NULL)
		return B_NO_INIT;

	int count = 0;
	int child;
	fdt_for_each_subnode(child, gFDT, bus->fdt_node) {
		const char* name = fdt_get_name(gFDT, child, NULL);
		if (name == NULL)
			name = "";
		if (!fdt_node_enabled(child))
			continue;

		int length;
		const fdt32_t* reg = (const fdt32_t*)fdt_getprop(gFDT, child, "reg",
			&length);
		if (reg == NULL || length < 4)
			continue;
		uint32 address = fdt32_to_cpu(reg[0]);
		if (address > 0x7f) {
			ERROR("%s: %s: address %#" B_PRIx32 " is not a 7 bit address\n",
				bus->name, name, address);
			continue;
		}

		const char* compatible = (const char*)fdt_getprop(gFDT, child,
			"compatible", &length);
		if (compatible == NULL || length <= 0)
			continue;

		status_t status = sI2C->register_fdt_device(bus->bus, address, child,
			name, compatible, length);
		INFO("%s: device %s at %#" B_PRIx32 " (%s): %s\n", bus->name, name,
			address, compatible, strerror(status));
		if (status == B_OK)
			count++;
	}

	TRACE("%s: %d devices\n", bus->name, count);
	return B_OK;
}


static status_t
acquire_bus(i2c_bus_cookie cookie)
{
	return mutex_lock(&((apple_i2c_bus*)cookie)->lock);
}


static void
release_bus(i2c_bus_cookie cookie)
{
	mutex_unlock(&((apple_i2c_bus*)cookie)->lock);
}


// #pragma mark - driver


static float
supports_device(device_node* parent)
{
	// nothing for any other machine
	if (!apple_soc_present())
		return 0.0f;

	const char* busName;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &busName, false)
			!= B_OK) {
		return -1.0f;
	}
	if (strcmp(busName, "fdt") != 0)
		return 0.0f;

	fdt_device_module_info* fdt;
	fdt_device* device;
	if (sDeviceManager->get_driver(parent, (driver_module_info**)&fdt,
			(void**)&device) != B_OK) {
		return 0.0f;
	}
	if (!fdt_has_string(fdt, device, "compatible", "apple,i2c"))
		return 0.0f;
	if (fdt->get_prop(device, "status", NULL) != NULL
		&& !fdt_has_string(fdt, device, "status", "okay")
		&& !fdt_has_string(fdt, device, "status", "ok")) {
		return 0.0f;
	}

	// not yet run on hardware: only when asked for
	if (!settings_enabled())
		return 0.0f;

	return 0.8f;
}


static status_t
register_device(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "Apple I2C controller" } },
		{ B_DEVICE_FIXED_CHILD, B_STRING_TYPE,
			{ .string = I2C_FOR_CONTROLLER_MODULE_NAME } },
		{}
	};
	return sDeviceManager->register_node(parent, APPLE_I2C_DRIVER_MODULE_NAME,
		attrs, NULL, NULL);
}


static status_t
init_driver(device_node* node, void** _cookie)
{
	if (gFDT == NULL)
		return B_NO_INIT;

	device_node* parent = sDeviceManager->get_parent_node(node);
	if (parent == NULL)
		return B_ERROR;

	fdt_device_module_info* fdt;
	fdt_device* device;
	status_t status = sDeviceManager->get_driver(parent,
		(driver_module_info**)&fdt, (void**)&device);
	uint32 fdtNode = 0;
	if (status == B_OK) {
		status = sDeviceManager->get_attr_uint32(parent, "fdt/node", &fdtNode,
			false);
	}
	uint64 base = 0;
	uint64 size = 0;
	if (status == B_OK && !fdt->get_reg(device, 0, &base, &size))
		status = B_BAD_DATA;
	const char* name = status == B_OK ? fdt->get_name(device) : NULL;

	apple_i2c_bus* bus = NULL;
	if (status == B_OK && size < I2C_REGISTERS_SIZE)
		status = B_BAD_DATA;
	if (status == B_OK) {
		bus = new(std::nothrow) apple_i2c_bus;
		if (bus == NULL)
			status = B_NO_MEMORY;
	}
	sDeviceManager->put_node(parent);
	if (status != B_OK)
		return status;

	bus->node = node;
	bus->bus = NULL;
	bus->fdt_node = fdtNode;
	strlcpy(bus->name, name != NULL ? name : "i2c", sizeof(bus->name));
	bus->busy = 0;

	// Reading the registers of a controller without power is a fatal bus
	// error: the power domain comes first.
	status = apple_pmgr_power_on(bus->fdt_node, bus->name);
	if (status != B_OK) {
		ERROR("%s: no power: %s\n", bus->name, strerror(status));
		delete bus;
		return status;
	}

	void* address;
	bus->area = map_physical_memory("apple i2c", base, size,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&address);
	if (bus->area < 0) {
		status = bus->area;
		delete bus;
		return status;
	}
	bus->registers = (volatile uint8*)address;

	// The clock divider: the firmware's if it set one (m1n1 uses bus 0 that
	// way), else what the tree asks for, as OpenBSD computes it: the
	// reference clock over 16 times the bus frequency, rounded up.
	uint32 control = read32(bus, I2C_CTL);
	bus->revision = read32(bus, I2C_REV);
	bus->divider = control & I2C_CTL_CLK_MASK;
	uint32 computed = 0;
	{
		uint32 busFrequency = 100000;
		int length;
		const fdt32_t* cell = (const fdt32_t*)fdt_getprop(gFDT, bus->fdt_node,
			"clock-frequency", &length);
		if (cell != NULL && length == 4 && fdt32_to_cpu(*cell) != 0)
			busFrequency = fdt32_to_cpu(*cell);

		uint32 clockFrequency = 0;
		cell = (const fdt32_t*)fdt_getprop(gFDT, bus->fdt_node, "clocks",
			&length);
		if (cell != NULL && length >= 4) {
			int clock = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(*cell));
			if (clock >= 0) {
				cell = (const fdt32_t*)fdt_getprop(gFDT, clock,
					"clock-frequency", &length);
				if (cell != NULL && length == 4)
					clockFrequency = fdt32_to_cpu(*cell);
			}
		}
		if (clockFrequency != 0) {
			uint64 divisor = (uint64)busFrequency * 16;
			computed = (clockFrequency + divisor - 1) / divisor;
		}
	}
	if (bus->divider == 0) {
		if (computed == 0 || computed > I2C_CTL_CLK_MASK) {
			ERROR("%s: no clock divider (the firmware set none, the device "
				"tree gives %" B_PRIu32 ")\n", bus->name, computed);
			delete_area(bus->area);
			delete bus;
			return B_BAD_DATA;
		}
		bus->divider = computed;
	}

	write32(bus, I2C_CTL, bus->divider | I2C_CTL_MTR | I2C_CTL_MRR
		| (bus->revision >= 6 ? I2C_CTL_EN : 0));
	write32(bus, I2C_SMSTA, read32(bus, I2C_SMSTA));

	mutex_init(&bus->lock, "apple i2c bus");

	INFO("%s: registers %#" B_PRIx64 ", revision %" B_PRIu32 ", control %#"
		B_PRIx32 " -> %#" B_PRIx32 ", clock divider %" B_PRIu32 " (the device "
		"tree's: %" B_PRIu32 "), status %#" B_PRIx32 "\n", bus->name, base,
		bus->revision, control, read32(bus, I2C_CTL), bus->divider, computed,
		read32(bus, I2C_SMSTA));

	*_cookie = bus;
	return B_OK;
}


static void
uninit_driver(void* cookie)
{
	apple_i2c_bus* bus = (apple_i2c_bus*)cookie;
	mutex_lock(&bus->lock);
	mutex_destroy(&bus->lock);
	delete_area(bus->area);
	delete bus;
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


static i2c_sim_interface sAppleI2CDriver = {
	{
		{
			APPLE_I2C_DRIVER_MODULE_NAME,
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
	},

	set_i2c_bus,
	exec_command,
	scan_bus,
	acquire_bus,
	release_bus,
	NULL,	// install_interrupt_handler
	NULL,	// uninstall_interrupt_handler
};


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{ I2C_FOR_CONTROLLER_MODULE_NAME, (module_info**)&sI2C },
	{}
};

module_info* modules[] = {
	(module_info*)&sAppleI2CDriver,
	NULL
};
