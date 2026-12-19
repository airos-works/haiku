/*
 * Copyright 2026 Akakor. All rights reserved.
 * Distributed under the terms of the MIT license.
 * SPDX-License-Identifier: MIT
 */


/*!	The "sdio" bus of the FreeBSD compat layer: finds the SDIO functions that
	the mmc bus manager has published, offers them to the drivers, and gives
	the drivers access to them (dev/sdio/sdio_haiku.h).
*/


extern "C" {
#include <sys/bus.h>
#include <sys/systm.h>

#include <dev/sdio/sdio_haiku.h>

#include "device.h"
}

#include <stdlib.h>
#include <string.h>

#include <KernelExport.h>
#include <device_manager.h>

#include <sdio.h>


struct sdio_func {
	device_node*			node;
		// acquired while the device exists
	sdio_function_interface* sdio;
	void*					cookie;
	uint8					number;
	uint16					blockSize;
	bool					interruptSet;
};

struct compat_sdio_device {
	struct sdio_func		func;
	struct sdio_attach_args	args;
};


static device_manager_info* sDeviceManager;


//	#pragma mark - access


static int
sdio_error(status_t status)
{
	switch (status) {
		case B_OK:
			return 0;
		case B_TIMED_OUT:
			return ETIMEDOUT;
		case B_NO_MEMORY:
			return ENOMEM;
		case B_BAD_VALUE:
			return EINVAL;
		default:
			return EIO;
	}
}


static status_t
direct_io(struct sdio_func* func, bool isWrite, uint8 function,
	uint32_t address, uint8 value, uint8* _result)
{
	if (isWrite)
		return func->sdio->write_byte(func->cookie, function, address, value,
			_result);
	return func->sdio->read_byte(func->cookie, function, address, _result);
}


/*!	CMD53: the MMC bus sends whole blocks of the function's block size in
	block mode (one command for up to 511 of them) and the rest in byte mode,
	so a transfer of whole blocks is one command, as a FIFO needs it.
*/
static int
extended_io(struct sdio_func* func, bool isWrite, uint32_t address,
	uint8* buffer, size_t length, bool incrementAddress)
{
	status_t status = isWrite
		? func->sdio->write(func->cookie, func->number, address,
			incrementAddress, buffer, length)
		: func->sdio->read(func->cookie, func->number, address,
			incrementAddress, buffer, length);
	return sdio_error(status);
}


extern "C" struct sdio_func*
sdio_get_function(device_t dev)
{
	struct sdio_attach_args* args
		= (struct sdio_attach_args*)device_get_ivars(dev);
	return args != NULL ? args->func : NULL;
}


extern "C" uint8_t
sdio_read_1(struct sdio_func* func, uint32_t addr, int* err)
{
	uint8 value = 0xff;
	status_t status = direct_io(func, false, func->number, addr, 0, &value);
	if (err != NULL)
		*err = status == B_OK ? 0 : EIO;
	return value;
}


extern "C" void
sdio_write_1(struct sdio_func* func, uint32_t addr, uint8_t value, int* err)
{
	status_t status = direct_io(func, true, func->number, addr, value, NULL);
	if (err != NULL)
		*err = status == B_OK ? 0 : EIO;
}


extern "C" uint8_t
sdio_f0_read_1(struct sdio_func* func, uint32_t addr, int* err)
{
	uint8 value = 0xff;
	status_t status = direct_io(func, false, 0, addr, 0, &value);
	if (err != NULL)
		*err = status == B_OK ? 0 : EIO;
	return value;
}


extern "C" void
sdio_f0_write_1(struct sdio_func* func, uint32_t addr, uint8_t value,
	int* err)
{
	status_t status = direct_io(func, true, 0, addr, value, NULL);
	if (err != NULL)
		*err = status == B_OK ? 0 : EIO;
}


extern "C" uint16_t
sdio_read_2(struct sdio_func* func, uint32_t addr, int* err)
{
	uint8 bytes[4] = {};
	int result = sdio_read_bytes(func, addr, bytes, 2, true);
	if (err != NULL)
		*err = result;
	return bytes[0] | (bytes[1] << 8);
}


extern "C" void
sdio_write_2(struct sdio_func* func, uint32_t addr, uint16_t value, int* err)
{
	uint8 bytes[2] = { (uint8)value, (uint8)(value >> 8) };
	int result = sdio_write_bytes(func, addr, bytes, 2, true);
	if (err != NULL)
		*err = result;
}


extern "C" uint32_t
sdio_read_4(struct sdio_func* func, uint32_t addr, int* err)
{
	uint8 bytes[4] = {};
	int result = sdio_read_bytes(func, addr, bytes, 4, true);
	if (err != NULL)
		*err = result;
	return bytes[0] | (bytes[1] << 8) | (bytes[2] << 16)
		| ((uint32)bytes[3] << 24);
}


extern "C" void
sdio_write_4(struct sdio_func* func, uint32_t addr, uint32_t value, int* err)
{
	uint8 bytes[4] = { (uint8)value, (uint8)(value >> 8),
		(uint8)(value >> 16), (uint8)(value >> 24) };
	int result = sdio_write_bytes(func, addr, bytes, 4, true);
	if (err != NULL)
		*err = result;
}


extern "C" int
sdio_read_bytes(struct sdio_func* func, uint32_t addr, void* buffer,
	size_t length, bool incrementAddress)
{
	return extended_io(func, false, addr, (uint8*)buffer, length,
		incrementAddress);
}


extern "C" int
sdio_write_bytes(struct sdio_func* func, uint32_t addr, const void* buffer,
	size_t length, bool incrementAddress)
{
	return extended_io(func, true, addr, (uint8*)buffer, length,
		incrementAddress);
}


/*!	Sets IOEx of the function in the CCCR and waits for IORx, as long as the
	function's CIS allows (SDIO Simplified Specification 3.00, 6.9).
*/
extern "C" int
sdio_enable_func(struct sdio_func* func)
{
	status_t status = func->sdio->enable_function(func->cookie, func->number,
		true);
	if (status != B_OK)
		dprintf("sdio: function %u did not get ready: %s\n", func->number,
			strerror(status));
	return sdio_error(status);
}


extern "C" int
sdio_disable_func(struct sdio_func* func)
{
	return sdio_error(func->sdio->enable_function(func->cookie, func->number,
		false));
}


/*!	Sets the I/O block size of the function in its FBR (6.10). */
extern "C" int
sdio_set_block_size(struct sdio_func* func, uint16_t size)
{
	if (size == 0 || size > 2048)
		return EINVAL;

	status_t status = func->sdio->set_block_size(func->cookie, func->number,
		size);
	if (status == B_OK)
		func->blockSize = size;
	return sdio_error(status);
}


extern "C" uint16_t
sdio_get_block_size(struct sdio_func* func)
{
	return func->blockSize;
}


//	#pragma mark - interrupts


/*!	Enables the interrupt of the function (IENx and IENM) and calls
	\a handler in a thread of the MMC bus whenever the function has one
	pending. The card interrupt stays masked until the handler returns.
*/
extern "C" int
sdio_setup_intr(struct sdio_func* func, void (*handler)(void*), void* arg)
{
	if (handler == NULL)
		return EINVAL;
	if (func->interruptSet)
		return EBUSY;

	status_t status = func->sdio->set_interrupt_handler(func->cookie,
		func->number, handler, arg);
	if (status != B_OK)
		return status == B_NOT_SUPPORTED ? EOPNOTSUPP : sdio_error(status);
	func->interruptSet = true;
	return 0;
}


/*!	Returns once the handler is no longer running: not to be called with a
	lock held that the handler takes.
*/
extern "C" void
sdio_teardown_intr(struct sdio_func* func)
{
	if (!func->interruptSet)
		return;

	func->sdio->set_interrupt_handler(func->cookie, func->number, NULL, NULL);
	func->interruptSet = false;
}


//	#pragma mark - bus


status_t
init_sdio()
{
	if (sDeviceManager != NULL)
		return B_OK;

	return get_module(B_DEVICE_MANAGER_MODULE_NAME,
		(module_info**)&sDeviceManager);
}


void
uninit_sdio()
{
	if (sDeviceManager == NULL)
		return;

	put_module(B_DEVICE_MANAGER_MODULE_NAME);
	sDeviceManager = NULL;
}


static void
free_compat_sdio_device(void* cookie)
{
	compat_sdio_device* device = (compat_sdio_device*)cookie;
	if (device == NULL)
		return;
	if (device->func.node != NULL && sDeviceManager != NULL)
		sDeviceManager->put_node(device->func.node);
	free(device);
}


static void
prepare_sdio_attach(void* cookie, device_t device)
{
	compat_sdio_device* compat = (compat_sdio_device*)cookie;
	device_set_ivars(device, &compat->args);
}


/*!	Fills in \a device for the SDIO function \a node (which stays acquired
	by the caller).
*/
static bool
get_sdio_function(device_node* node, compat_sdio_device* device)
{
	uint8 function;
	uint16 vendor;
	uint16 deviceId;
	if (sDeviceManager->get_attr_uint8(node, SDIO_FUNCTION_ATTRIBUTE,
			&function, false) != B_OK
		|| sDeviceManager->get_attr_uint16(node, SDIO_VENDOR_ATTRIBUTE,
			&vendor, false) != B_OK
		|| sDeviceManager->get_attr_uint16(node, SDIO_DEVICE_ATTRIBUTE,
			&deviceId, false) != B_OK
		|| function == 0 || function >= SDIO_MAX_FUNCTIONS) {
		return false;
	}
	uint8 classCode = 0;
	sDeviceManager->get_attr_uint8(node, SDIO_CLASS_ATTRIBUTE, &classCode,
		false);

	sdio_function_interface* sdio;
	void* cookie;
	if (sDeviceManager->get_driver(node, (driver_module_info**)&sdio,
			&cookie) != B_OK || cookie == NULL) {
		return false;
	}

	memset(device, 0, sizeof(*device));
	device->func.sdio = sdio;
	device->func.cookie = cookie;
	device->func.number = function;
	sdio_card_info info;
	if (sdio->get_card_info(cookie, &info) == B_OK)
		device->func.blockSize = info.block_size[function];
	device->args.vendor = vendor;
	device->args.device = deviceId;
	device->args.function = function;
	device->args.class_code = classCode;
	device->args.func = &device->func;
	return true;
}


status_t
_fbsd_init_hardware_sdio(driver_t* drivers[])
{
	status_t status = init_sdio();
	if (status != B_OK)
		return status;

	device_t root;
	status = init_root_device(&root, root_device_softc::BUS_sdio);
	if (status != B_OK) {
		uninit_sdio();
		return status;
	}

	// Every published function (headers/private/drivers/sdio.h) goes to the
	// drivers' probe methods. The device manager has no call to acquire a
	// node once more: a node that a device keeps stays acquired by the search
	// that found it, and the search starts over, skipping the nodes already
	// seen, instead of going on from it, which would release it.
	device_node* seen[MAX_DEVICES * 2];
	int seenCount = 0;
	bool found = false;
	device_node* rootNode = sDeviceManager->get_root_node();
	for (uint8 function = 1; function < SDIO_MAX_FUNCTIONS; function++) {
		device_attr attributes[] = {
			{ SDIO_FUNCTION_ATTRIBUTE, B_UINT8_TYPE, { .ui8 = function } },
			{}
		};
		device_node* node = NULL;
		while (true) {
			if (seenCount == (int)B_COUNT_OF(seen)) {
				if (node != NULL)
					sDeviceManager->put_node(node);
				break;
			}
			if (sDeviceManager->find_child_node(rootNode, attributes, &node)
					!= B_OK) {
				// (the node found last is released)
				break;
			}
			bool known = false;
			for (int i = 0; i < seenCount && !known; i++)
				known = seen[i] == node;
			if (known)
				continue;
			seen[seenCount++] = node;

			compat_sdio_device probe;
			if (!get_sdio_function(node, &probe))
				continue;
			dprintf("sdio: function %u of %04x:%04x\n", probe.args.function,
				probe.args.vendor, probe.args.device);

			struct device device = {};
			device.parent = root;
			device.root = root;
			device_set_ivars(&device, &probe.args);
			driver_t* driver = __haiku_probe_drivers(&device, drivers);
			if (driver == NULL)
				continue;

			compat_sdio_device* compat = (compat_sdio_device*)malloc(
				sizeof(compat_sdio_device));
			if (compat == NULL)
				continue;
			*compat = probe;
			compat->args.func = &compat->func;
			compat->func.node = node;
			report_probed_device(root_device_softc::BUS_sdio, compat, driver,
				prepare_sdio_attach, free_compat_sdio_device);
			found = true;

			// the device keeps the node: search again from the start
			node = NULL;
		}
	}
	sDeviceManager->put_node(rootNode);

	device_delete_child(NULL, root);

	if (found)
		return B_OK;

	uninit_sdio();
	return B_NOT_SUPPORTED;
}
