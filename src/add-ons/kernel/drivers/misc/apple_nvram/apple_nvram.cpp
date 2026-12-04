/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The NVRAM of Apple Silicon Macs, read only: /dev/misc/apple_nvram reads
 * as the raw bytes of the "nvram" partition of the SPI NOR flash (1 MiB at
 * 0x700000 on the M1; the device tree's alias "nvram", which m1n1 fills in
 * from Apple's). The `nvram` command makes variables of them.
 *
 * There is NO WRITE PATH: the device opens read-only, its write hook
 * refuses, and the only command this driver ever sends to the flash is
 * READ (0x03). Nothing here can program, erase or change the flash's
 * status or protection: no write-enable, erase or program command exists
 * in this file.
 *
 * The SPI controller ("apple,spi") is driven as OpenBSD's aplspi.c (ISC,
 * Mark Kettenis, 2021) does: chip select by hand, programmed I/O through
 * the 16-byte FIFOs.
 */


#include <new>
#include <stdlib.h>
#include <string.h>

#include <Drivers.h>
#include <KernelExport.h>
#include <kernel.h>
#include <lock.h>
#include <util/AutoLock.h>

extern "C" {
#include <libfdt.h>
}

#include "apple_soc.h"


#define TRACE_ALWAYS(x...)	dprintf("apple_nvram: " x)

#define DEVICE_NAME			"misc/apple_nvram"

// the SPI controller (aplspi.c)
#define SPI_CLKCFG			0x00
#define SPI_CLKCFG_EN		0xd
#define SPI_CONFIG			0x04
#define SPI_CONFIG_EN		(1 << 18)
#define SPI_CONFIG_PIOEN	(1 << 5)
#define SPI_STATUS			0x08
#define SPI_PIN				0x0c
#define SPI_PIN_CS			(1 << 1)
#define SPI_TXDATA			0x10
#define SPI_RXDATA			0x20
#define SPI_CLKDIV			0x30
#define SPI_CLKDIV_MIN		2
#define SPI_CLKDIV_MAX		2047
#define SPI_RXCNT			0x34
#define SPI_CLKIDLE			0x38
#define SPI_TXCNT			0x4c
#define SPI_AVAIL			0x10c
#define SPI_AVAIL_TX(a)		(((a) >> 8) & 0xff)
#define SPI_AVAIL_RX(a)		(((a) >> 24) & 0xff)
#define SPI_SHIFTCFG		0x150
#define SPI_SHIFTCFG_OVERRIDE_CS	(1 << 24)
#define SPI_PINCFG			0x154
#define SPI_PINCFG_KEEP_CS	(1 << 1)
#define SPI_PINCFG_CS_IDLE_VAL	(1 << 9)
#define SPI_FIFO_SIZE		16
#define SPI_REGISTERS_SIZE	0x4000

// the one command: READ (JEDEC, 24-bit address, no dummy cycles)
#define FLASH_READ			0x03
#define READ_CHUNK			4096

#define MAX_PARTITION_SIZE	(4 * 1024 * 1024)
#define SPI_TIMEOUT			1000000


int32 api_version = B_CUR_DRIVER_API_VERSION;

extern void* gFDT;

static const char* sDeviceNames[] = { DEVICE_NAME, NULL };

static mutex sLock = MUTEX_INITIALIZER("apple_nvram");
static int sController = -1;
static int sDomain = -1;
static uint32 sPartitionOffset;
static uint32 sPartitionSize;
static uint32 sClockDivider;
static int32 sOpenCount;
static uint8* sData;
	// the partition as read at the first open, until the last close


static inline uint32
spi_read(volatile uint32* registers, uint32 offset)
{
	return registers[offset / 4];
}


static inline void
spi_write(volatile uint32* registers, uint32 offset, uint32 value)
{
	registers[offset / 4] = value;
}


/*!	One transfer with the chip selected throughout: \a out's bytes go out
	(zeros where \a out is NULL), what comes in lands in \a in (when not
	NULL). The chip stays selected when \a keepSelected. */
static status_t
spi_transfer(volatile uint32* registers, const uint8* out, uint8* in,
	uint32 length, bool keepSelected)
{
	spi_write(registers, SPI_PIN, 0);
		// chip select asserted (active low, by hand)
	spi_write(registers, SPI_TXCNT, length);
	spi_write(registers, SPI_RXCNT, length);
	spi_write(registers, SPI_CONFIG, SPI_CONFIG_EN | SPI_CONFIG_PIOEN);

	bigtime_t deadline = system_time() + SPI_TIMEOUT;
	uint32 toSend = length;
	uint32 toReceive = length;
	status_t status = B_OK;
	while (toSend > 0 || toReceive > 0) {
		uint32 avail = spi_read(registers, SPI_AVAIL);
		uint32 count = SPI_AVAIL_RX(avail);
		while (toReceive > 0 && count > 0) {
			uint32 data = spi_read(registers, SPI_RXDATA);
			if (in != NULL)
				*in++ = (uint8)data;
			toReceive--;
			avail = spi_read(registers, SPI_AVAIL);
			count = SPI_AVAIL_RX(avail);
		}
		count = SPI_FIFO_SIZE - SPI_AVAIL_TX(avail);
		while (toSend > 0 && count > 0) {
			spi_write(registers, SPI_TXDATA, out != NULL ? *out++ : 0);
			toSend--;
			count--;
		}
		if (system_time() > deadline) {
			status = B_TIMED_OUT;
			break;
		}
	}

	spi_write(registers, SPI_CONFIG, SPI_CONFIG_EN);
	spi_write(registers, SPI_STATUS, spi_read(registers, SPI_STATUS));
	if (!keepSelected || status != B_OK)
		spi_write(registers, SPI_PIN, SPI_PIN_CS);
	return status;
}


/*!	The flash's READ command: \a length bytes from \a address. This is the
	only command the driver sends. */
static status_t
flash_read(volatile uint32* registers, uint32 address, uint8* buffer,
	uint32 length)
{
	const uint8 command[4] = { FLASH_READ, (uint8)(address >> 16),
		(uint8)(address >> 8), (uint8)address };
	status_t status = spi_transfer(registers, command, NULL,
		sizeof(command), true);
	if (status != B_OK)
		return status;
	return spi_transfer(registers, NULL, buffer, length, false);
}


/*!	Powers the controller, reads the whole partition into \a data, and
	switches the power domain off again if it was off. */
static status_t
read_partition(uint8* data)
{
	phys_addr_t base;
	size_t size;
	if (!apple_fdt_node_reg(sController, 0, &base, &size)
		|| size < SPI_REGISTERS_SIZE) {
		return B_BAD_DATA;
	}

	bool wasOn = sDomain < 0 || apple_pmgr_domain_is_on(sDomain);
	status_t status = apple_pmgr_power_on(sController, "apple_nvram");
	if (status != B_OK)
		return status;
	apple_pinctrl_select(sController, "apple_nvram");

	void* address;
	area_id area = map_physical_memory("apple_nvram spi", base,
		SPI_REGISTERS_SIZE, B_ANY_KERNEL_ADDRESS | B_UNCACHED_MEMORY,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (area < 0)
		return area;
	volatile uint32* registers = (volatile uint32*)address;

	// chip select by hand (aplspi_attach()), the clock (aplspi_config())
	spi_write(registers, SPI_PIN, SPI_PIN_CS);
	spi_write(registers, SPI_SHIFTCFG,
		spi_read(registers, SPI_SHIFTCFG) & ~SPI_SHIFTCFG_OVERRIDE_CS);
	spi_write(registers, SPI_PINCFG,
		(spi_read(registers, SPI_PINCFG) & ~SPI_PINCFG_CS_IDLE_VAL)
			| SPI_PINCFG_KEEP_CS);
	spi_write(registers, SPI_CLKCFG, 0);
	spi_write(registers, SPI_CLKDIV, sClockDivider << 1);
	spi_write(registers, SPI_CLKIDLE, 0);
	spi_write(registers, SPI_CONFIG, SPI_CONFIG_EN);
	spi_write(registers, SPI_CLKCFG, SPI_CLKCFG_EN);
	spi_read(registers, SPI_CONFIG);

	bigtime_t start = system_time();
	for (uint32 done = 0; done < sPartitionSize && status == B_OK; ) {
		uint32 chunk = min_c(sPartitionSize - done, (uint32)READ_CHUNK);
		status = flash_read(registers, sPartitionOffset + done, data + done,
			chunk);
		done += chunk;
	}

	spi_write(registers, SPI_CLKCFG, 0);
	delete_area(area);
	if (!wasOn)
		apple_pmgr_domain_off(sDomain, "apple_nvram");

	if (status != B_OK)
		TRACE_ALWAYS("reading the flash failed: %s\n", strerror(status));
	else {
		TRACE_ALWAYS("%" B_PRIu32 " KiB read in %" B_PRId64 " ms\n",
			sPartitionSize / 1024, (system_time() - start) / 1000);
	}
	return status;
}


/*!	The partition the alias "nvram" names, below a "jedec,spi-nor" flash on
	an "apple,spi" controller. */
static status_t
find_nvram(bool log)
{
	if (gFDT == NULL)
		return B_DEVICE_NOT_FOUND;
	const char* path = fdt_get_alias(gFDT, "nvram");
	if (path == NULL)
		return B_DEVICE_NOT_FOUND;
	int partition = fdt_path_offset(gFDT, path);
	if (partition < 0)
		return B_DEVICE_NOT_FOUND;
	const char* status = (const char*)fdt_getprop(gFDT, partition, "status",
		NULL);
	if (status != NULL && strcmp(status, "okay") != 0)
		return B_DEVICE_NOT_FOUND;

	int partitions = fdt_parent_offset(gFDT, partition);
	int flash = partitions >= 0 ? fdt_parent_offset(gFDT, partitions) : -1;
	int controller = flash >= 0 ? fdt_parent_offset(gFDT, flash) : -1;
	if (controller < 0
		|| fdt_node_check_compatible(gFDT, flash, "jedec,spi-nor") != 0
		|| fdt_node_check_compatible(gFDT, controller, "apple,spi") != 0) {
		return B_DEVICE_NOT_FOUND;
	}

	// "reg": <offset size> (one cell each below "partitions")
	int length;
	const fdt32_t* reg = (const fdt32_t*)fdt_getprop(gFDT, partition, "reg",
		&length);
	if (reg == NULL || length != 8)
		return B_BAD_DATA;
	sPartitionOffset = fdt32_to_cpu(reg[0]);
	sPartitionSize = fdt32_to_cpu(reg[1]);
	if (sPartitionSize == 0 || sPartitionSize > MAX_PARTITION_SIZE
		|| sPartitionOffset + sPartitionSize > 0x1000000) {
		// (beyond what a 24-bit address reaches)
		return B_BAD_DATA;
	}

	// chip select 0 only (the controller's own)
	const fdt32_t* chipSelect = (const fdt32_t*)fdt_getprop(gFDT, flash,
		"reg", &length);
	if (chipSelect == NULL || length != 4 || fdt32_to_cpu(*chipSelect) != 0)
		return B_NOT_SUPPORTED;

	// the clock divider for the flash's frequency (aplspi_clkdiv())
	uint32 frequency = 25000000;
	const fdt32_t* maxFrequency = (const fdt32_t*)fdt_getprop(gFDT, flash,
		"spi-max-frequency", &length);
	if (maxFrequency != NULL && length == 4)
		frequency = fdt32_to_cpu(*maxFrequency);
	const fdt32_t* clocks = (const fdt32_t*)fdt_getprop(gFDT, controller,
		"clocks", &length);
	if (clocks == NULL || length < 4)
		return B_BAD_DATA;
	int clock = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(clocks[0]));
	const fdt32_t* clockFrequency = clock >= 0 ? (const fdt32_t*)fdt_getprop(
		gFDT, clock, "clock-frequency", &length) : NULL;
	if (clockFrequency == NULL || length != 4 || frequency == 0)
		return B_BAD_DATA;
	uint32 input = fdt32_to_cpu(*clockFrequency);
	uint32 divider = (input + frequency - 1) / frequency;
	if (divider < SPI_CLKDIV_MIN)
		divider = SPI_CLKDIV_MIN;
	if (divider > SPI_CLKDIV_MAX)
		divider = SPI_CLKDIV_MAX;
	sClockDivider = divider;

	const fdt32_t* domains = (const fdt32_t*)fdt_getprop(gFDT, controller,
		"power-domains", &length);
	if (domains != NULL && length >= 4)
		sDomain = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(domains[0]));

	sController = controller;
	if (log)
		TRACE_ALWAYS("%s: %" B_PRIu32 " KiB at %#" B_PRIx32 " of the flash, read "
			"at %" B_PRIu32 " kHz; read only\n", path, sPartitionSize / 1024,
			sPartitionOffset, input / divider / 1000);
	return B_OK;
}


//	#pragma mark - device hooks


static status_t
nvram_open(const char* name, uint32 flags, void** _cookie)
{
	// read only, always
	if ((flags & O_ACCMODE) != O_RDONLY)
		return B_NOT_ALLOWED;

	MutexLocker locker(sLock);
	if (sOpenCount == 0) {
		uint8* data = (uint8*)malloc(sPartitionSize);
		if (data == NULL)
			return B_NO_MEMORY;
		status_t status = read_partition(data);
		if (status != B_OK) {
			free(data);
			return status;
		}
		sData = data;
	}
	sOpenCount++;
	*_cookie = NULL;
	return B_OK;
}


static status_t
nvram_close(void* cookie)
{
	return B_OK;
}


static status_t
nvram_free(void* cookie)
{
	MutexLocker locker(sLock);
	if (--sOpenCount == 0) {
		free(sData);
		sData = NULL;
	}
	return B_OK;
}


static status_t
nvram_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	MutexLocker locker(sLock);
	if (sData == NULL || position < 0) {
		*_length = 0;
		return B_NO_INIT;
	}
	if (position >= sPartitionSize) {
		*_length = 0;
		return B_OK;
	}
	size_t length = min_c(*_length, (size_t)(sPartitionSize - position));
	if (user_memcpy(buffer, sData + position, length) != B_OK)
		return B_BAD_ADDRESS;
	*_length = length;
	return B_OK;
}


static status_t
nvram_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	// never
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
nvram_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	if (op == B_GET_DEVICE_SIZE) {
		size_t size = sPartitionSize;
		return user_memcpy(buffer, &size, sizeof(size));
	}
	return B_DEV_INVALID_IOCTL;
}


static device_hooks sDeviceHooks = {
	nvram_open,
	nvram_close,
	nvram_free,
	nvram_control,
	nvram_read,
	nvram_write
};


//	#pragma mark - driver


status_t
init_hardware()
{
	return find_nvram(false);
}


status_t
init_driver()
{
	return find_nvram(true);
}


void
uninit_driver()
{
	free(sData);
	sData = NULL;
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
