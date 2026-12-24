/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Suspend to idle ("S0ix", Modern Standby) for x86 machines whose firmware
	has no S3, like the laptops with AMD's Phoenix (Ryzen 7040). The machine
	stays in S0: nothing loses power, so no state has to be saved. It sleeps
	because nothing runs: the application processors are disabled and idle
	in their deepest C-state, the boot CPU idles in a loop of its own, and
	the firmware is told through the LPS0 device's _DSM (and, on AMD, the
	PMC's "OS hint") that the system is idle and may enter its deepest state.
	The SCI ends the sleep: the lid or the power button (through the
	embedded controller), or the end of a test timeout.

	The firmware raises the SCI for its own business, too (the embedded
	controller reports the battery about once a minute). The sleep only ends
	when a driver reported a wakeup event meanwhile (a button pressed, the
	lid opened) or the lid is open; otherwise the ACPI threads get to handle
	the event and the system sleeps on, as with Linux' acpi_s2idle_wake().

	This is the platform part only: what the devices do is up to their
	drivers' suspend hooks; a device that keeps running keeps the SoC out of
	its deepest state, but not the machine from sleeping.
*/


#include <arch/x86/apic.h>
#include <arch/x86/arch_suspend.h>

#include <algorithm>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ACPI.h>
#include <ByteOrder.h>
#include <PCI.h>

#include <acpi.h>
#include <cpu.h>
#include <debug.h>
#include <elf.h>
#include <driver_settings.h>
#include <interrupts.h>
#include <kdevice_manager.h>
#include <kernel.h>
#include <kscheduler.h>
#include <smp.h>
#include <syscalls.h>
#include <thread.h>
#include <timer.h>
#include <arch/cpu.h>
#include <arch/debug.h>
#include <arch/timer.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

#include "timers/apic_timer.h"

#include <AutoDeleter.h>


#define INFO(x...) do { dprintf("s2idle: " x); \
	device_manager_suspend_trace(x); } while (false)


// The LPS0 device's _DSM: function 0 returns the mask of the others.
static const uint8 kLPS0AMD[16] = {
	// e3f32452-febc-43ce-9039-932122d37721
	0x52, 0x24, 0xf3, 0xe3, 0xbc, 0xfe, 0xce, 0x43,
	0x90, 0x39, 0x93, 0x21, 0x22, 0xd3, 0x77, 0x21
};
static const uint8 kLPS0Intel[16] = {
	// c4eb40a0-6cd2-11e2-bcfd-0800200c9a66
	0xa0, 0x40, 0xeb, 0xc4, 0xd2, 0x6c, 0xe2, 0x11,
	0xbc, 0xfd, 0x08, 0x00, 0x20, 0x0c, 0x9a, 0x66
};
static const uint8 kLPS0Microsoft[16] = {
	// 11e00d56-ce64-47ce-837b-1f898f9aa461
	0x56, 0x0d, 0xe0, 0x11, 0x64, 0xce, 0xce, 0x47,
	0x83, 0x7b, 0x1f, 0x89, 0x8f, 0x9a, 0xa4, 0x61
};

enum {
	LPS0_AMD_ENTRY			= 2,
	LPS0_AMD_EXIT			= 3,
	LPS0_AMD_SCREEN_OFF		= 4,
	LPS0_AMD_SCREEN_ON		= 5,

	// Common to the Intel and Microsoft interfaces
	LPS0_SCREEN_OFF			= 3,
	LPS0_SCREEN_ON			= 4,
	LPS0_ENTRY				= 5,
	LPS0_EXIT				= 6,
	LPS0_MS_STANDBY_ENTRY	= 7,
	LPS0_MS_STANDBY_EXIT	= 8,
	LPS0_MS_TURN_ON_DISPLAY	= 9,
};

// AMD's PMC, and its mailbox to the power management firmware (Linux'
// amd_pmc): the SoC is known by its root complex, 1022:<id>
#define AMD_ROOT_DEVICE_PHOENIX		0x14e8
#define AMD_ROOT_DEVICE_1AH_M20H	0x1507
	// Strix Point
#define AMD_ROOT_DEVICE_1AH_M60H	0x1122
	// Krackan Point (Ryzen AI 5 340), Strix Halo
#define AMD_SMN_INDEX				0x60
#define AMD_SMN_DATA				0x64
#define AMD_PMC_BASE_LO				0x13b102e8
#define AMD_PMC_BASE_HI				0x13b102ec
#define AMD_PMC_BASE_OFFSET			0x10000
#define AMD_PMC_ARGUMENT			0x9bc
#define AMD_PMC_RESPONSE			0x980
#define AMD_PMC_MSG_OS_HINT			0x03
#define AMD_PMC_MSG_LOG_ADDRESS_HI	0x04
#define AMD_PMC_MSG_LOG_ADDRESS_LO	0x05
#define AMD_PMC_MSG_LOG_START		0x06
#define AMD_PMC_MSG_LOG_RESET		0x07
#define AMD_PMC_MSG_LOG_DUMP		0x08
#define AMD_PMC_MSG_ACTIVE_IPS		0x09
#define AMD_PMC_RESPONSE_OK			0x01

// The power management firmware's log of a sleep (Linux' struct smu_metrics):
// above all, for how long each IP block kept the SoC out of S0i3.
struct amd_pmc_metrics {
	uint32	table_version;
	uint32	hint_count;
	uint32	s0i3_last_entry_status;
	uint32	time_in_s0i2;
	uint64	time_entering_s0i3_last;
	uint64	time_entering_s0i3_total;
	uint64	time_to_resume_last;
	uint64	time_to_resume_total;
	uint64	time_in_s0i3_last;
	uint64	time_in_s0i3_total;
	uint64	time_in_sw_drips_last;
	uint64	time_in_sw_drips_total;
	uint64	time_condition_not_met_last[32];
	uint64	time_condition_not_met_total[32];
} _PACKED;

// the IP blocks the log knows on Phoenix and family 1Ah (Linux' soc15_ip_blk:
// Phoenix knows the first 21 of them)
static const char* const kAMDIPBlocks[] = {
	"DISPLAY", "CPU", "GFX", "VDD", "ACP", "VCN", "ISP", "NBIO", "DF",
	"USB3_0", "USB3_1", "LAPIC", "USB3_2", "USB3_3", "USB3_4", "USB4_0",
	"USB4_1", "MPM", "JPEG", "IPU", "UMSCH", "VPE"
};

// ... and on family 1Ah model 70h (Linux' soc15_ip_blk_v2)
static const char* const kAMDIPBlocksV2[] = {
	"DISPLAY", "CPU", "GFX", "VDD", "VDD_CCX", "ACP", "VCN_0", "VCN_1",
	"ISP", "NBIO", "DF", "USB3_0", "USB3_1", "LAPIC", "USB3_2", "USB4_RT0",
	"USB4_RT1", "USB4_0", "USB4_1", "MPM", "JPEG_0", "JPEG_1", "IPU", "UMSCH",
	"VPE"
};

struct amd_pmc_variant {
	uint16				root_device;
	const char*			name;
	uint16				message;
		// the mailbox's message register (argument and response are the
		// same everywhere)
	uint16				idle_mask;
	const char* const*	blocks;
	uint32				block_count;
	bool				deep_steps;
		// the deep sleep's USB4 and disk power-off are known to work here,
		// and run by default (deep_step_wanted())
};

static const amd_pmc_variant kAMDPMCVariants[] = {
	{ AMD_ROOT_DEVICE_PHOENIX, "Phoenix", 0x538, 0xd14, kAMDIPBlocks, 21,
		true },
	{ AMD_ROOT_DEVICE_1AH_M20H, "family 1Ah", 0x938, 0xf14, kAMDIPBlocks,
		B_COUNT_OF(kAMDIPBlocks), false },
	{ AMD_ROOT_DEVICE_1AH_M60H, "family 1Ah", 0x938, 0xf14, kAMDIPBlocks,
		B_COUNT_OF(kAMDIPBlocks), false },
};

// the FCH's S0i3 entry and exit time stamps (48 MHz)
#define AMD_FCH_PM_BASE				0xfed81000
#define AMD_FCH_S0I3_ENTRY			0x130
#define AMD_FCH_S0I3_EXIT			0x138

// The response register of the mailbox ALIB talks to the firmware through
// (SMN address); 0 while a message is pending.
#define AMD_ALIB_RESPONSE			0x03b10578

// AMD's USB4 host interfaces (PCI class 0c0340)
#define USB4_MAX_NHIS				4
#define USB4_CLASS_API				0x40

struct usb4_nhi {
	uint8	bus;
	uint8	device;
	uint8	function;
	uint8	pm_capability;
	char	path[128];
	uint32	config[16];
	bool	off;
	volatile uint8* registers;
		// BAR 0, for ring 0 (the control channel to its host router)
};


static mutex sLock = MUTEX_INITIALIZER("s2idle");

static acpi_module_info* sACPI;
static char sLPS0Path[128];
static uint32 sLPS0MaskAMD;
static uint32 sLPS0MaskIntel;
static uint32 sLPS0MaskMicrosoft;
static bool sLPS0Probed;

static volatile uint8* sPMC;
static const amd_pmc_variant* sPMCVariant;
static const char* const* sPMCBlocks;
static uint32 sPMCBlockCount;
static volatile uint8* sFCH;
static volatile amd_pmc_metrics* sPMCMetrics;
static uint32 sPMCActiveIPs;
static bool sPMCProbed;

static char sLidPath[128];
static bool sLidProbed;

static usb4_nhi sNHIs[USB4_MAX_NHIS];
static int32 sNHICount;
static bool sNHIProbed;

static int32 sSCI = -1;
static int32 sActive;
static int32 sWakeReason;
static int32 sAlarmFired;


//	#pragma mark - LPS0


static status_t
lps0_call(const uint8* uuid, uint32 function, uint32* _mask)
{
	char method[sizeof(sLPS0Path) + 8];
	snprintf(method, sizeof(method), "%s._DSM", sLPS0Path);

	acpi_object_type arguments[4];
	arguments[0].buffer.object_type = ACPI_TYPE_BUFFER;
	arguments[0].buffer.length = 16;
	arguments[0].buffer.buffer = (void*)uuid;
	arguments[1].integer.object_type = ACPI_TYPE_INTEGER;
	arguments[1].integer.integer = uuid == kLPS0Intel ? 1 : 0;
	arguments[2].integer.object_type = ACPI_TYPE_INTEGER;
	arguments[2].integer.integer = function;
	arguments[3].package.object_type = ACPI_TYPE_PACKAGE;
	arguments[3].package.count = 0;
	arguments[3].package.objects = NULL;
	acpi_objects list = { 4, arguments };

	acpi_data result = { ACPI_ALLOCATE_BUFFER, NULL };
	status_t status = sACPI->evaluate_method(NULL, method, &list, &result);
	if (status == B_OK && _mask != NULL) {
		acpi_object_type* object = (acpi_object_type*)result.pointer;
		*_mask = 0;
		if (object == NULL || object->object_type != ACPI_TYPE_BUFFER
			|| object->buffer.length < 1) {
			status = B_BAD_DATA;
		} else {
			const uint8* bytes = (const uint8*)object->buffer.buffer;
			for (uint32 i = 0; i < object->buffer.length && i < 4; i++)
				*_mask |= (uint32)bytes[i] << (i * 8);
		}
	}
	free(result.pointer);
	return status;
}


static void
lps0_probe()
{
	if (sLPS0Probed)
		return;
	sLPS0Probed = true;

	if (sACPI->get_device("PNP0D80", 0, sLPS0Path, sizeof(sLPS0Path))
			!= B_OK) {
		INFO("no LPS0 device\n");
		sLPS0Path[0] = '\0';
		return;
	}

	if (lps0_call(kLPS0AMD, 0, &sLPS0MaskAMD) != B_OK || (sLPS0MaskAMD & 1) == 0)
		sLPS0MaskAMD = 0;
	if (gCPU[0].arch.vendor == VENDOR_INTEL) {
		void* settings = load_driver_settings("suspend");
		bool wanted = get_driver_boolean_parameter(settings, "intel_lps0",
			true, true);
		unload_driver_settings(settings);
		if (wanted && (lps0_call(kLPS0Intel, 0, &sLPS0MaskIntel) != B_OK
				|| (sLPS0MaskIntel & 1) == 0)) {
			sLPS0MaskIntel = 0;
		}
	}
	if (lps0_call(kLPS0Microsoft, 0, &sLPS0MaskMicrosoft) != B_OK
		|| (sLPS0MaskMicrosoft & 1) == 0) {
		sLPS0MaskMicrosoft = 0;
	}
	INFO("LPS0 device %s, AMD functions %#" B_PRIx32 ", Intel %#" B_PRIx32
		", Microsoft %#" B_PRIx32 "\n", sLPS0Path, sLPS0MaskAMD,
		sLPS0MaskIntel, sLPS0MaskMicrosoft);
}


static void
lps0_amd(uint32 function)
{
	if ((sLPS0MaskAMD & (1u << function)) != 0)
		lps0_call(kLPS0AMD, function, NULL);
}


static void
lps0_intel(uint32 function)
{
	if ((sLPS0MaskIntel & (1u << function)) == 0)
		return;

	status_t status = lps0_call(kLPS0Intel, function, NULL);
	if (status != B_OK)
		INFO("Intel LPS0 function %" B_PRIu32 ": %s\n", function, strerror(status));
}


static void
lps0_microsoft(uint32 function)
{
	if ((sLPS0MaskMicrosoft & (1u << function)) != 0)
		lps0_call(kLPS0Microsoft, function, NULL);
}


//	#pragma mark - Intel low power idle residency


// ACPI Low Power Idle Table, native C-state descriptor (type 0).
struct lpit_native {
	uint32		type;
	uint32		length;
	uint16		id;
	uint16		reserved;
	uint32		flags;
	acpi_gas	trigger;
	uint32		minimum_residency;
	uint32		latency;
	acpi_gas	counter;
	uint64		frequency;
} _PACKED;

static volatile const uint32* sSLPS0;
static uint64 sSLPS0Frequency;
static bool sLPITProbed;


static void
lpit_probe()
{
	if (sLPITProbed || gCPU[0].arch.vendor != VENDOR_INTEL)
		return;
	sLPITProbed = true;

	void* table;
	if (sACPI->get_table("LPIT", 0, &table) != B_OK)
		return;
	const acpi_descriptor_header* header = (const acpi_descriptor_header*)table;
	if (header->length < sizeof(*header))
		return;
	const uint8* bytes = (const uint8*)table;
	uint8 checksum = 0;
	for (uint32 i = 0; i < header->length; i++)
		checksum += bytes[i];
	if (checksum != 0)
		return;

	// The system memory counter measures platform sleep. A fixed hardware
	// counter in the same table can measure just the CPU package instead.
	uint32 offset = sizeof(*header);
	while (header->length - offset >= sizeof(lpit_native)) {
		const lpit_native* state = (const lpit_native*)(bytes + offset);
		if (state->length < sizeof(lpit_native)
			|| state->length > header->length - offset) {
			break;
		}
		offset += state->length;
		if (state->type != 0 || state->flags != 0 || state->frequency == 0)
			continue;
		const acpi_gas& counter = state->counter;
		if (counter.address_space_id != ACPI_ADR_SPACE_SYSTEM_MEMORY
			|| counter.bit_width != 32 || counter.bit_offset != 0
			|| (counter.access_size != 0 && counter.access_size != 3)
			|| counter.address == 0 || (counter.address & 3) != 0) {
			continue;
		}

		phys_addr_t page = counter.address & ~(phys_addr_t)(B_PAGE_SIZE - 1);
		void* address;
		if (map_physical_memory("LPIT SLP_S0", page, B_PAGE_SIZE,
				B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &address) < 0) {
			return;
		}
		sSLPS0 = (volatile const uint32*)((uint8*)address
			+ (counter.address - page));
		sSLPS0Frequency = state->frequency;
		INFO("LPIT SLP_S0 counter at %" B_PRIu64 " Hz, trigger %#" B_PRIx64
			"\n", sSLPS0Frequency, state->trigger.address);
		return;
	}
}


// The core can reach C7 while a device keeps the whole package in C2.
// Only sample these model-specific counters on native Tiger Lake-U.
struct intel_idle_sample {
	uint64	tsc;
	uint64	core_c7;
	uint64	package[7];
};


static bool
intel_idle_sample_supported()
{
	const arch_cpu_info& cpu = gCPU[0].arch;
	return sSLPS0 != NULL && cpu.vendor == VENDOR_INTEL && cpu.family == 6
		&& (cpu.model | (cpu.extended_model << 4)) == 0x8c
		&& !x86_check_feature(IA32_FEATURE_EXT_HYPERVISOR, FEATURE_EXT);
}


static void
intel_read_idle(intel_idle_sample& sample)
{
	// Intel SDM vol. 4, MSR_CORE_C7_RESIDENCY, MSR_PKG_Cn_RESIDENCY.
	static const uint32 kPackageMSRs[] = {
		0x60d, 0x3f8, 0x3f9, 0x3fa, 0x630, 0x631, 0x632
	};
	sample.tsc = x86_read_msr(IA32_MSR_TSC);
	sample.core_c7 = x86_read_msr(0x3fe);
	for (uint32 i = 0; i < B_COUNT_OF(kPackageMSRs); i++)
		sample.package[i] = x86_read_msr(kPackageMSRs[i]);
}


static void
intel_report_idle(const intel_idle_sample& before, const intel_idle_sample& after)
{
	if (after.tsc <= before.tsc + 100)
		return;
	uint64 percent = (after.tsc - before.tsc) / 100;
	char states[96] = {};
	static const int kStates[] = { 2, 3, 6, 7, 8, 9, 10 };
	for (uint32 i = 0; i < B_COUNT_OF(kStates); i++) {
		char state[32];
		snprintf(state, sizeof(state), " PC%d %" B_PRIu64 "%%", kStates[i],
			(after.package[i] - before.package[i]) / percent);
		strlcat(states, state, sizeof(states));
	}
	INFO("boot core C7 %" B_PRIu64 "%%, package residency:%s\n",
		(after.core_c7 - before.core_c7) / percent, states);
}


//	#pragma mark - AMD PMC


static uint32
pmc_read(uint32 offset)
{
	return *(volatile uint32*)(sPMC + offset);
}


static void
pmc_write(uint32 offset, uint32 value)
{
	*(volatile uint32*)(sPMC + offset) = value;
}


static status_t
pmc_wait_response(uint32* _response)
{
	bigtime_t end = system_time() + 1000000;
	while (true) {
		uint32 response = pmc_read(AMD_PMC_RESPONSE);
		if (response != 0) {
			*_response = response;
			return B_OK;
		}
		if (system_time() > end)
			return B_TIMED_OUT;
		spin(50);
	}
}


static status_t
pmc_send(uint32 message, uint32 argument, uint32* _data = NULL)
{
	if (sPMC == NULL)
		return B_NO_INIT;

	uint32 response;
	if (pmc_wait_response(&response) != B_OK)
		return B_BUSY;

	pmc_write(AMD_PMC_RESPONSE, 0);
	pmc_write(AMD_PMC_ARGUMENT, argument);
	pmc_write(sPMCVariant->message, message);

	status_t status = pmc_wait_response(&response);
	if (status != B_OK)
		return status;
	if (response != AMD_PMC_RESPONSE_OK) {
		INFO("PMC message %#" B_PRIx32 ": response %#" B_PRIx32 "\n", message,
			response);
		return B_ERROR;
	}
	if (_data != NULL) {
		// the firmware may take a while to put its answer there
		spin(10000);
		*_data = pmc_read(AMD_PMC_ARGUMENT);
	}
	return B_OK;
}


static void
pmc_probe()
{
	if (sPMCProbed)
		return;
	sPMCProbed = true;

	if (gCPU[0].arch.vendor != VENDOR_AMD)
		return;

	// ("amd_pmc false" in the "suspend" kernel settings: sleep without it,
	// so without S0i3)
	void* settings = load_driver_settings("suspend");
	bool wanted = get_driver_boolean_parameter(settings, "amd_pmc", true,
		true);
	unload_driver_settings(settings);
	if (!wanted) {
		INFO("AMD PMC left alone (\"amd_pmc false\")\n");
		return;
	}

	pci_module_info* pci;
	if (get_module(B_PCI_MODULE_NAME, (module_info**)&pci) != B_OK)
		return;

	uint32 id = pci->read_pci_config(0, 0, 0, PCI_device_id, 2);
	const amd_pmc_variant* variant = NULL;
	if (pci->read_pci_config(0, 0, 0, PCI_vendor_id, 2) == 0x1022) {
		for (uint32 i = 0; i < B_COUNT_OF(kAMDPMCVariants); i++) {
			if (kAMDPMCVariants[i].root_device == id)
				variant = &kAMDPMCVariants[i];
		}
	}
	phys_addr_t base = 0;
	if (variant != NULL) {
		InterruptsLocker _;
		pci->write_pci_config(0, 0, 0, AMD_SMN_INDEX, 4, AMD_PMC_BASE_LO);
		uint32 low = pci->read_pci_config(0, 0, 0, AMD_SMN_DATA, 4);
		pci->write_pci_config(0, 0, 0, AMD_SMN_INDEX, 4, AMD_PMC_BASE_HI);
		uint32 high = pci->read_pci_config(0, 0, 0, AMD_SMN_DATA, 4);
		base = ((phys_addr_t)(high & 0xffff) << 32) + (low & 0xfff00000)
			+ AMD_PMC_BASE_OFFSET;
	}
	put_module(B_PCI_MODULE_NAME);

	if (base == 0) {
		INFO("no AMD PMC known for root complex %#" B_PRIx32 "\n", id);
		return;
	}

	void* address;
	if (map_physical_memory("amd pmc", base, B_PAGE_SIZE,
			B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
			&address) < 0) {
		return;
	}
	sPMC = (volatile uint8*)address;
	sPMCVariant = variant;
	sPMCBlocks = variant->blocks;
	sPMCBlockCount = variant->block_count;
	int32 model = (gCPU[0].arch.extended_model << 4) | gCPU[0].arch.model;
	if (variant->root_device != AMD_ROOT_DEVICE_PHOENIX && model == 0x70) {
		sPMCBlocks = kAMDIPBlocksV2;
		sPMCBlockCount = B_COUNT_OF(kAMDIPBlocksV2);
	}

	// The mailbox holds the last command's response (OK, normally): with
	// nothing sensible there, this is not the PMC, and must not be written.
	uint32 response = pmc_read(AMD_PMC_RESPONSE);
	if (response == 0 || response == 0xffffffff) {
		INFO("no AMD PMC at %#" B_PRIxPHYSADDR " (response %#" B_PRIx32 ")\n",
			base, response);
		delete_area(area_for((void*)sPMC));
		sPMC = NULL;
		sPMCVariant = NULL;
		return;
	}

	if (map_physical_memory("amd fch pm", AMD_FCH_PM_BASE, B_PAGE_SIZE,
			B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &address) >= 0) {
		sFCH = (volatile uint8*)address;
	}

	INFO("AMD PMC (%s, root complex %#" B_PRIx32 ") at %#" B_PRIxPHYSADDR
		", idle mask %#" B_PRIx32 "\n", variant->name, id, base,
		pmc_read(variant->idle_mask));

	// the firmware's log, as Linux' amd_pmc_setup_smu_logging()
	uint32 low = 0;
	uint32 high = 0;
	if (pmc_send(AMD_PMC_MSG_ACTIVE_IPS, 0, &sPMCActiveIPs) == B_OK
		&& pmc_send(AMD_PMC_MSG_LOG_ADDRESS_LO, 0, &low) == B_OK
		&& pmc_send(AMD_PMC_MSG_LOG_ADDRESS_HI, 0, &high) == B_OK
		&& (low | high) != 0) {
		phys_addr_t table = ((phys_addr_t)high << 32) | low;
		phys_addr_t page = table & ~(phys_addr_t)(B_PAGE_SIZE - 1);
		size_t size = ROUNDUP(table - page + sizeof(amd_pmc_metrics),
			B_PAGE_SIZE);
		if (map_physical_memory("amd pmc metrics", page, size,
				B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
				&address) >= 0) {
			sPMCMetrics = (volatile amd_pmc_metrics*)((uint8*)address
				+ (table - page));
		}
	}
}


static void
pmc_start_log()
{
	if (sPMCMetrics == NULL)
		return;

	memset((void*)sPMCMetrics, 0, sizeof(amd_pmc_metrics));
	pmc_send(AMD_PMC_MSG_LOG_RESET, 0);
	pmc_send(AMD_PMC_MSG_LOG_START, 0);
}


/*!	Logs which IP blocks kept the SoC out of S0i3, and returns their mask. */
static uint32
pmc_report_log(bigtime_t slept)
{
	if (sPMCMetrics == NULL || pmc_send(AMD_PMC_MSG_LOG_DUMP, 0) != B_OK)
		return 0;

	amd_pmc_metrics metrics;
	memcpy(&metrics, (const void*)sPMCMetrics, sizeof(metrics));

	char blockers[256];
	size_t length = 0;
	blockers[0] = '\0';
	uint32 mask = 0;
	for (uint32 i = 0; i < sPMCBlockCount; i++) {
		uint64 notMet = metrics.time_condition_not_met_last[i];
		if ((sPMCActiveIPs & (1u << i)) == 0 || notMet == 0
			|| notMet > (uint64)slept * 2) {
			// (more than the sleep is junk)
			continue;
		}
		mask |= 1u << i;
		if (length < sizeof(blockers)) {
			length += snprintf(blockers + length, sizeof(blockers) - length,
				" %s %" B_PRIu64 "%%", sPMCBlocks[i],
				slept > 0 ? notMet * 100 / slept : 0);
		}
	}

	INFO("PMC log: S0i3 %s, %" B_PRIu64 " ms in S0i3; kept out by%s\n",
		metrics.s0i3_last_entry_status != 0 ? "reached" : "not reached",
		metrics.time_in_s0i3_last / 1000, mask != 0 ? blockers : " nothing");
	return mask;
}


static uint64
fch_time(uint32 offset)
{
	if (sFCH == NULL)
		return 0;
	uint32 low = *(volatile uint32*)(sFCH + offset);
	uint32 high = *(volatile uint32*)(sFCH + offset + 4);
	return ((uint64)high << 32) | low;
}


//	#pragma mark - fan


/*!	Framework laptops: the Chrome EC memory map at I/O 0xe00 ("EC" at 0xe20)
	has fan 1's speed (rpm) at 0xe10. Returns -1 elsewhere. */
static int32
ec_fan_rpm()
{
	if (in8(0xe20) != 'E' || in8(0xe21) != 'C')
		return -1;
	return in16(0xe10);
}


/*!	The Chrome EC's battery: the remaining capacity (mAh) at 0xe48, the
	flags (AC 0x1, charging 0x8) at 0xe4c. -1 elsewhere. */
static int32
ec_battery_capacity(uint8* _flags)
{
	if (in8(0xe20) != 'E' || in8(0xe21) != 'C')
		return -1;
	*_flags = in8(0xe4c);
	return in32(0xe48);
}


//	#pragma mark - RTC alarm


/*!	In S0i3 the local APIC timer stops with the cores: a timeout needs the
	CMOS clock's alarm, which raises the ACPI RTC fixed event (an SCI), as
	Linux's rtc-cmos wake alarm does.
*/
static uint8
rtc_read(uint8 index)
{
	out8(index, 0x70);
	return in8(0x71);
}


static void
rtc_write(uint8 index, uint8 value)
{
	out8(index, 0x70);
	out8(value, 0x71);
}


static uint32
rtc_alarm_event(void* /*data*/)
{
	atomic_set(&sAlarmFired, 1);
	atomic_test_and_set(&sWakeReason, X86_S2IDLE_WAKE_TIMEOUT, 0);
	return 1;
		// ACPI_INTERRUPT_HANDLED
}


static uint32
rtc_decode(uint8 value, uint8 statusB)
{
	return (statusB & 0x04) != 0 ? value : (value >> 4) * 10 + (value & 0x0f);
}


static uint32
rtc_seconds_of_day(uint8 statusB)
{
	// Don't mix the seconds before a rollover with the new minutes.
	uint8 hourValue, minute, second;
	for (int32 attempt = 0; attempt < 3; attempt++) {
		for (int32 i = 0; i < 10000 && (rtc_read(0x0a) & 0x80) != 0; i++)
			spin(1);
		second = rtc_read(0x00);
		minute = rtc_read(0x02);
		hourValue = rtc_read(0x04);
		if (rtc_read(0x00) == second && (rtc_read(0x0a) & 0x80) == 0)
			break;
	}
	uint32 hour = rtc_decode(hourValue & 0x7f, statusB);
	if ((statusB & 0x02) == 0)
		hour = hour % 12 + ((hourValue & 0x80) != 0 ? 12 : 0);
	return (hour * 60 + rtc_decode(minute, statusB)) * 60
		+ rtc_decode(second, statusB);
}


/*!	Sets the alarm \a seconds (less than a day) from now; the SCI handler
	must be installed. */
static bool
rtc_arm_alarm(uint32 seconds, uint32* _now = NULL)
{
	if (seconds >= 24 * 60 * 60)
		return false;

	// FADT DAY_ALRM, the CMOS index of the day of month alarm (0 none)
	uint8 dayAlarm = 0;
	void* table;
	if (sACPI->get_table("FACP", 0, &table) == B_OK)
		dayAlarm = *((uint8*)table + 106);

	uint8 statusB = rtc_read(0x0b);
	bool binary = (statusB & 0x04) != 0;
	bool twelveHour = (statusB & 0x02) == 0;
	auto toRTC = [binary](uint32 value) {
		return (uint8)(binary ? value : ((value / 10) << 4) | (value % 10));
	};

	uint32 now = rtc_seconds_of_day(statusB);
	if (_now != NULL)
		*_now = now;
	uint32 time = now + seconds;
	uint32 day = rtc_decode(rtc_read(0x07), statusB);
	uint32 month = rtc_decode(rtc_read(0x08), statusB);
	uint32 year = rtc_decode(rtc_read(0x09), statusB);

	if (time >= 24 * 60 * 60) {
		time -= 24 * 60 * 60;
		static const uint8 kDays[] = {
			31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
		uint32 days = month >= 1 && month <= 12 ? kDays[month - 1] : 31;
		if (month == 2 && year % 4 == 0)
			days = 29;
		day = day >= days ? 1 : day + 1;
	}

	uint32 alarmHour = time / 3600;
	uint8 alarmHourValue;
	if (twelveHour) {
		alarmHourValue = toRTC(alarmHour % 12 == 0 ? 12 : alarmHour % 12)
			| (alarmHour >= 12 ? 0x80 : 0);
	} else
		alarmHourValue = toRTC(alarmHour);

	rtc_write(0x0b, statusB & ~0x20);
	rtc_write(0x01, toRTC(time % 60));
	rtc_write(0x03, toRTC(time / 60 % 60));
	rtc_write(0x05, alarmHourValue);
	if (dayAlarm != 0)
		rtc_write(dayAlarm, toRTC(day));
	rtc_read(0x0c);
		// clears a pending alarm flag
	sACPI->reset_fixed_event(ACPI_EVENT_RTC);
	rtc_write(0x0b, statusB | 0x20);
	sACPI->enable_fixed_event(ACPI_EVENT_RTC);
	return true;
}


static void
rtc_disarm_alarm()
{
	sACPI->disable_fixed_event(ACPI_EVENT_RTC);
	rtc_write(0x0b, rtc_read(0x0b) & ~0x20);
	rtc_read(0x0c);
	sACPI->reset_fixed_event(ACPI_EVENT_RTC);
}


/*!	Arms the RTC alarm to wake the machine from S3 after \a seconds. */
bool
x86_suspend_arm_rtc_wake(acpi_module_info* acpi, uint32 seconds)
{
	sACPI = acpi;
	atomic_set(&sAlarmFired, 0);
	if (sACPI->install_fixed_event_handler(ACPI_EVENT_RTC, &rtc_alarm_event,
			NULL) != B_OK) {
		return false;
	}
	if (!rtc_arm_alarm(seconds)) {
		sACPI->remove_fixed_event_handler(ACPI_EVENT_RTC, &rtc_alarm_event);
		return false;
	}
	return true;
}


void
x86_suspend_disarm_rtc_wake()
{
	rtc_disarm_alarm();
	sACPI->remove_fixed_event_handler(ACPI_EVENT_RTC, &rtc_alarm_event);
}


static const uint32 kLidPollSeconds = 30;


/*!	The next alarm: the rest of the timeout (0 none), or the next look at the
	lid if that comes first. */
static uint32
alarm_period(uint32 timeoutLeft, bool pollLid)
{
	if (!pollLid)
		return timeoutLeft;
	return timeoutLeft != 0 ? std::min(timeoutLeft, kLidPollSeconds)
		: kLidPollSeconds;
}


//	#pragma mark - wakeup events


static void
lid_probe()
{
	if (sLidProbed)
		return;
	sLidProbed = true;

	if (sACPI->get_device("PNP0C0D", 0, sLidPath, sizeof(sLidPath)) != B_OK)
		sLidPath[0] = '\0';
}


static bool
lid_is_open()
{
	if (sLidPath[0] == '\0')
		return false;

	char method[sizeof(sLidPath) + 8];
	snprintf(method, sizeof(method), "%s._LID", sLidPath);

	acpi_data result = { ACPI_ALLOCATE_BUFFER, NULL };
	bool open = false;
	if (sACPI->evaluate_method(NULL, method, NULL, &result) == B_OK) {
		acpi_object_type* object = (acpi_object_type*)result.pointer;
		open = object != NULL && object->object_type == ACPI_TYPE_INTEGER
			&& object->integer.integer != 0;
	}
	free(result.pointer);
	return open;
}


/*!	Lets the ACPI threads handle the event that raised the SCI (the embedded
	controller's query, the notifications it sends) and tells whether it is
	one to wake up for. Without timer interrupts in the sleep, the timer runs
	again for that time.
*/
static bool
wakeup_is_real(int32 wakeupEvents, bool ignoreLid)
{
	{
		InterruptsLocker _;
		arch_timer_set_hardware_timer(1000);
	}

	bool real = false;
	for (int32 i = 0; i < 20 && !real; i++) {
		snooze(10000);
		real = device_manager_wakeup_events() != wakeupEvents;
	}
	if (!real && !ignoreLid)
		real = lid_is_open();

	if (!real) {
		InterruptsLocker _;
		arch_timer_clear_hardware_timer();
	}
	return real;
}


/*!	As Linux' amd_pmc_s2idle_check(): after the SoC came out of S0i3 (for
	an SCI that is not one to wake up for), it is given 2.5 s before it may
	go back (against tripping its over-voltage protection).
*/
static void
s0i3_settle(uint64* _lastEntry)
{
	uint64 entry = fch_time(AMD_FCH_S0I3_ENTRY);
	if (entry == *_lastEntry)
		return;
	*_lastEntry = entry;

	{
		InterruptsLocker _;
		arch_timer_set_hardware_timer(1000);
	}
	snooze(2500000);
	{
		InterruptsLocker _;
		arch_timer_clear_hardware_timer();
	}
}


//	#pragma mark - USB4


/*!	Without a USB4 connection manager, the USB4 host routers stay up, and
	with them the USB3 controllers behind them ("USB3_0", "USB3_1" in the
	PMC log): what Linux does in its place is to put the host interfaces
	into D3 in the sleep, and their _PS3 asks the firmware (ALIB function
	0x14) to power the USB4 domain down. Only in a deep sleep, and on by
	default where the PMC is known ("usb4_power_off false" in the "suspend"
	kernel settings turns it off, "true" on elsewhere): it runs after the drivers' suspend hooks and is undone before their
	resume hooks, so the USB3 controllers sleep before their domain goes and
	come back after it.
*/
static status_t
acpi_address(const char* path, uint64* _address)
{
	char method[160];
	snprintf(method, sizeof(method), "%s._ADR", path);

	acpi_data result = { ACPI_ALLOCATE_BUFFER, NULL };
	status_t status = sACPI->evaluate_method(NULL, method, NULL, &result);
	if (status == B_OK) {
		acpi_object_type* object = (acpi_object_type*)result.pointer;
		if (object != NULL && object->object_type == ACPI_TYPE_INTEGER)
			*_address = object->integer.integer;
		else
			status = B_BAD_DATA;
	}
	free(result.pointer);
	return status;
}


/*!	Finds a PCI function's ACPI device: the child (by _ADR) of the root port
	whose secondary bus it is on. */
static bool
pci_acpi_path(pci_module_info* pci, uint8 bus, uint8 deviceNumber,
	uint8 functionNumber, char* path, size_t size)
{
	char root[128];
	if (sACPI->get_device("PNP0A08", 0, root, sizeof(root)) != B_OK)
		return false;

	char bridge[128];
	void* bridgeCounter = NULL;
	while (sACPI->get_next_entry(ACPI_TYPE_DEVICE, root, bridge,
			sizeof(bridge), &bridgeCounter) == B_OK) {
		uint64 address;
		if (acpi_address(bridge, &address) != B_OK)
			continue;
		uint8 device = (address >> 16) & 0x1f;
		uint8 function = address & 0x7;
		if ((pci->read_pci_config(0, device, function, PCI_header_type, 1)
					& PCI_header_type_mask) != PCI_header_type_PCI_to_PCI_bridge
			|| pci->read_pci_config(0, device, function, PCI_secondary_bus, 1)
				!= bus) {
			continue;
		}

		char child[128];
		void* counter = NULL;
		while (sACPI->get_next_entry(ACPI_TYPE_DEVICE, bridge, child,
				sizeof(child), &counter) == B_OK) {
			if (acpi_address(child, &address) == B_OK
				&& address == (((uint64)deviceNumber << 16) | functionNumber)) {
				strlcpy(path, child, size);
				return true;
			}
		}
	}
	return false;
}


static bool
usb4_find_path(pci_module_info* pci, usb4_nhi& nhi)
{
	return pci_acpi_path(pci, nhi.bus, nhi.device, nhi.function, nhi.path,
		sizeof(nhi.path));
}


static void
usb4_probe(pci_module_info* pci)
{
	if (sNHIProbed)
		return;
	sNHIProbed = true;

	pci_info info;
	for (int32 i = 0; pci->get_nth_pci_info(i, &info) == B_OK
			&& sNHICount < USB4_MAX_NHIS; i++) {
		if (info.vendor_id != 0x1022 || info.class_base != PCI_serial_bus
			|| info.class_sub != PCI_usb || info.class_api != USB4_CLASS_API) {
			continue;
		}
		usb4_nhi& nhi = sNHIs[sNHICount];
		nhi.bus = info.bus;
		nhi.device = info.device;
		nhi.function = info.function;
		if (pci->find_pci_capability(nhi.bus, nhi.device, nhi.function,
				PCI_cap_id_pm, &nhi.pm_capability) != B_OK
			|| !usb4_find_path(pci, nhi)) {
			INFO("USB4 host interface %02x:%02x.%x: no power management or "
				"ACPI device\n", nhi.bus, nhi.device, nhi.function);
			continue;
		}
		INFO("USB4 host interface %02x:%02x.%x is %s\n", nhi.bus, nhi.device,
			nhi.function, nhi.path);
		sNHICount++;
	}
}


/*!	The host router's sleep, as Linux' connection manager asks for it
	before the USB4 domain goes down (tb_switch_suspend(): ROUTER_CS_5.SLP,
	then ROUTER_CS_6.SLPR): through ring 0 of the host interface, the
	control channel, polled. Without it, the SoC does not come back from
	S0i3 with the domain off.
*/
#define USB4_RING_TX			0x00000
#define USB4_RING_RX			0x08000
#define USB4_RING_TX_OPTIONS	0x19800
#define USB4_RING_RX_OPTIONS	0x29800
#define USB4_RING_ENABLE		(1u << 31)
#define USB4_RING_RAW			(1u << 30)
#define USB4_DESC_COMPLETED		0x2
#define USB4_DESC_POSTED		0x4
#define USB4_DESC_INTERRUPT		0x8
#define USB4_RING_SIZE			8
#define USB4_FRAME_SIZE			0x100
#define USB4_TX_DESCS			0x0000
#define USB4_RX_DESCS			0x0100
#define USB4_TX_FRAME			0x1000
#define USB4_RX_FRAMES			0x2000
#define USB4_PACKET_READ		1
#define USB4_PACKET_WRITE		2
#define USB4_PACKET_ERROR		3
#define USB4_CS_SPACE_ROUTER	2

static area_id sUSB4RingArea = -1;
static uint8* sUSB4Ring;
static phys_addr_t sUSB4RingPhysical;
static uint32 sUSB4TXHead;
static uint32 sUSB4RXTail;


static uint32
crc32c(const uint8* data, size_t length)
{
	uint32 crc = ~0u;
	for (size_t i = 0; i < length; i++) {
		crc ^= data[i];
		for (int k = 0; k < 8; k++)
			crc = (crc & 1) != 0 ? 0x82f63b78 ^ (crc >> 1) : crc >> 1;
	}
	return ~crc;
}


static inline void
usb4_write(usb4_nhi& nhi, uint32 offset, uint32 value)
{
	*(volatile uint32*)(nhi.registers + offset) = value;
}


static void
usb4_stop_ring(usb4_nhi& nhi)
{
	usb4_write(nhi, USB4_RING_TX_OPTIONS, 0);
	usb4_write(nhi, USB4_RING_RX_OPTIONS, 0);
	for (uint32 i = 0; i < 16; i += 4) {
		usb4_write(nhi, USB4_RING_TX + i, 0);
		usb4_write(nhi, USB4_RING_RX + i, 0);
	}
}


static bool
usb4_start_ring(usb4_nhi& nhi)
{
	if (sUSB4RingArea < 0) {
		sUSB4RingArea = create_area("usb4 ring 0", (void**)&sUSB4Ring,
			B_ANY_KERNEL_ADDRESS, 0x4000, B_32_BIT_CONTIGUOUS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
		if (sUSB4RingArea < 0)
			return false;
		physical_entry entry;
		get_memory_map(sUSB4Ring, 0x4000, &entry, 1);
		sUSB4RingPhysical = entry.address;
	}
	if (nhi.registers == NULL) {
		uint64 bar = nhi.config[4] & ~(uint64)0xf;
		if ((nhi.config[4] & 0x6) == 0x4)
			bar |= (uint64)nhi.config[5] << 32;
		void* address;
		if (map_physical_memory("usb4 host interface", bar, 0x40000,
				B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
				&address) < 0) {
			return false;
		}
		nhi.registers = (volatile uint8*)address;
	}

	usb4_stop_ring(nhi);
	memset(sUSB4Ring, 0, 0x4000);

	uint64 tx = sUSB4RingPhysical + USB4_TX_DESCS;
	usb4_write(nhi, USB4_RING_TX, (uint32)tx);
	usb4_write(nhi, USB4_RING_TX + 4, (uint32)(tx >> 32));
	usb4_write(nhi, USB4_RING_TX + 12, USB4_RING_SIZE);
	usb4_write(nhi, USB4_RING_TX_OPTIONS + 4, 0);
	usb4_write(nhi, USB4_RING_TX_OPTIONS, USB4_RING_ENABLE | USB4_RING_RAW);

	uint64 rx = sUSB4RingPhysical + USB4_RX_DESCS;
	usb4_write(nhi, USB4_RING_RX, (uint32)rx);
	usb4_write(nhi, USB4_RING_RX + 4, (uint32)(rx >> 32));
	usb4_write(nhi, USB4_RING_RX + 12, (USB4_FRAME_SIZE << 16)
		| USB4_RING_SIZE);
	usb4_write(nhi, USB4_RING_RX_OPTIONS + 4, 0xffffffff);
	usb4_write(nhi, USB4_RING_RX_OPTIONS, USB4_RING_ENABLE | USB4_RING_RAW);

	// all receive descriptors but one posted
	for (uint32 i = 0; i < USB4_RING_SIZE - 1; i++) {
		volatile uint32* desc = (uint32*)(sUSB4Ring + USB4_RX_DESCS + i * 16);
		uint64 frame = sUSB4RingPhysical + USB4_RX_FRAMES
			+ i * USB4_FRAME_SIZE;
		desc[0] = (uint32)frame;
		desc[1] = (uint32)(frame >> 32);
		desc[2] = (USB4_DESC_POSTED | USB4_DESC_INTERRUPT) << 20;
		desc[3] = 0;
	}
	memory_full_barrier();
	usb4_write(nhi, USB4_RING_RX + 8, USB4_RING_SIZE - 1);
	sUSB4TXHead = 0;
	sUSB4RXTail = 0;
	return true;
}


/*!	Sends one control packet of \a count words and waits for the reply of
	the same type; returns the number of words in \a reply, or -1. */
static int
usb4_transact(usb4_nhi& nhi, uint32 type, const uint32* words, uint32 count,
	uint32* reply, uint32 maxReply)
{
	uint32* frame = (uint32*)(sUSB4Ring + USB4_TX_FRAME);
	for (uint32 i = 0; i < count; i++)
		frame[i] = B_HOST_TO_BENDIAN_INT32(words[i]);
	frame[count] = B_HOST_TO_BENDIAN_INT32(crc32c((uint8*)frame, count * 4));

	volatile uint32* desc = (uint32*)(sUSB4Ring + USB4_TX_DESCS
		+ sUSB4TXHead * 16);
	uint64 physical = sUSB4RingPhysical + USB4_TX_FRAME;
	desc[0] = (uint32)physical;
	desc[1] = (uint32)(physical >> 32);
	desc[3] = 0;
	desc[2] = (count * 4 + 4) | (type << 12) | (type << 16)
		| ((USB4_DESC_POSTED | USB4_DESC_INTERRUPT) << 20);
	memory_full_barrier();
	sUSB4TXHead = (sUSB4TXHead + 1) % USB4_RING_SIZE;
	usb4_write(nhi, USB4_RING_TX + 8, sUSB4TXHead << 16);

	bigtime_t end = system_time() + 500000;
	while (((desc[2] >> 20) & USB4_DESC_COMPLETED) == 0) {
		if (system_time() > end)
			return -1;
		spin(10);
	}

	while (system_time() < end) {
		volatile uint32* received = (uint32*)(sUSB4Ring + USB4_RX_DESCS
			+ sUSB4RXTail * 16);
		uint32 flags = received[2];
		if (((flags >> 20) & USB4_DESC_COMPLETED) == 0) {
			spin(10);
			continue;
		}
		uint32 size = flags & 0xfff;
		uint32 eof = (flags >> 12) & 0xf;
		uint32* data = (uint32*)(sUSB4Ring + USB4_RX_FRAMES
			+ sUSB4RXTail * USB4_FRAME_SIZE);

		// the descriptor goes back to the ring
		uint32 slot = sUSB4RXTail;
		sUSB4RXTail = (sUSB4RXTail + 1) % USB4_RING_SIZE;
		uint32 posted = (slot + USB4_RING_SIZE - 1) % USB4_RING_SIZE;
		volatile uint32* back = (uint32*)(sUSB4Ring + USB4_RX_DESCS
			+ posted * 16);
		uint64 framePhysical = sUSB4RingPhysical + USB4_RX_FRAMES
			+ posted * USB4_FRAME_SIZE;
		back[0] = (uint32)framePhysical;
		back[1] = (uint32)(framePhysical >> 32);
		back[2] = (USB4_DESC_POSTED | USB4_DESC_INTERRUPT) << 20;
		memory_full_barrier();
		usb4_write(nhi, USB4_RING_RX + 8, slot);

		if (size == 0)
			size = 4096;
		if (size < 8 || size > USB4_FRAME_SIZE
			|| B_BENDIAN_TO_HOST_INT32(data[size / 4 - 1])
				!= crc32c((uint8*)data, size - 4)) {
			continue;
		}
		if (eof == USB4_PACKET_ERROR)
			return -1;
		if (eof != type)
			continue;
		uint32 n = (size - 4) / 4;
		for (uint32 i = 0; i < n && i < maxReply; i++)
			reply[i] = B_BENDIAN_TO_HOST_INT32(data[i]);
		return n;
	}
	return -1;
}


static uint32
usb4_address(uint32 offset, uint32 length, uint32 port, uint32 space)
{
	return (offset & 0x1fff) | ((length & 0x3f) << 13) | ((port & 0x3f) << 19)
		| ((space & 3) << 25);
}


static bool
usb4_router_read(usb4_nhi& nhi, uint32 offset, uint32* value)
{
	// (the host router: route 0)
	uint32 request[3] = { 0, 0,
		usb4_address(offset, 1, 0, USB4_CS_SPACE_ROUTER) };
	uint32 reply[8];
	if (usb4_transact(nhi, USB4_PACKET_READ, request, 3, reply, 8) < 4)
		return false;
	*value = reply[3];
	return true;
}


static bool
usb4_router_write(usb4_nhi& nhi, uint32 offset, uint32 value)
{
	uint32 request[4] = { 0, 0,
		usb4_address(offset, 1, 0, USB4_CS_SPACE_ROUTER), value };
	uint32 reply[8];
	return usb4_transact(nhi, USB4_PACKET_WRITE, request, 4, reply, 8) >= 3;
}


static void
usb4_router_sleep(usb4_nhi& nhi)
{
	if (!usb4_start_ring(nhi)) {
		INFO("USB4 %s: no control channel\n", nhi.path);
		return;
	}
	uint32 cs5 = 0;
	uint32 cs6 = 0;
	bool ready = false;
	if (usb4_router_read(nhi, 5, &cs5)
		&& usb4_router_write(nhi, 5, cs5 | 1)) {
		bigtime_t end = system_time() + 500000;
		while (system_time() < end) {
			if (usb4_router_read(nhi, 6, &cs6) && (cs6 & 1) != 0) {
				ready = true;
				break;
			}
			snooze(10000);
		}
	}
	usb4_stop_ring(nhi);
	INFO("USB4 %s: host router %s (ROUTER_CS_5 %#" B_PRIx32 ", CS_6 %#"
		B_PRIx32 ")\n", nhi.path, ready ? "asleep" : "did not sleep", cs5,
		cs6);
}


static uint32
alib_response(pci_module_info* pci)
{
	InterruptsLocker _;
	pci->write_pci_config(0, 0, 0, AMD_SMN_INDEX, 4, AMD_ALIB_RESPONSE);
	return pci->read_pci_config(0, 0, 0, AMD_SMN_DATA, 4);
}


/*!	The deep sleep's platform steps ("usb4_power_off", "storage_power_off"
	in the "suspend" kernel settings) are there to let the SoC reach S0i3,
	which takes the PMC's OS hint: by default they run where they were tried
	out (amd_pmc_variant::deep_steps), elsewhere only when asked for.
*/
static bool
deep_step_wanted(const char* name)
{
	void* settings = load_driver_settings("suspend");
	bool wanted = get_driver_boolean_parameter(settings, name,
		sPMCVariant != NULL && sPMCVariant->deep_steps, true);
	unload_driver_settings(settings);
	return wanted;
}


static bool
usb4_power_off_wanted()
{
	// (only AMD's host interfaces are probed)
	return deep_step_wanted("usb4_power_off");
}


static void
usb4_power_off()
{
	pci_module_info* pci;
	if (get_module(B_PCI_MODULE_NAME, (module_info**)&pci) != B_OK)
		return;
	usb4_probe(pci);

	for (int32 i = 0; i < sNHICount; i++) {
		usb4_nhi& nhi = sNHIs[i];
		nhi.off = false;

		// a mailbox that never answers would hold the _PS3 for the ACPI
		// loop timeout (and the next message, too)
		uint32 response = alib_response(pci);
		if (response == 0) {
			INFO("USB4 %s: the firmware's mailbox is busy, stays on\n",
				nhi.path);
			continue;
		}

		for (uint32 j = 0; j < B_COUNT_OF(nhi.config); j++) {
			nhi.config[j] = pci->read_pci_config(nhi.bus, nhi.device,
				nhi.function, j * 4, 4);
		}
		usb4_router_sleep(nhi);
		uint16 control = pci->read_pci_config(nhi.bus, nhi.device,
			nhi.function, nhi.pm_capability + PCI_pm_status, 2);
		// with PME on, as Linux leaves it (the routers' wakes come that way)
		pci->write_pci_config(nhi.bus, nhi.device, nhi.function,
			nhi.pm_capability + PCI_pm_status, 2,
			(control & ~PCI_pm_mask) | PCI_pm_status_pme_enable
				| PCI_pm_status_pme_status | PCI_pm_state_d3);
		snooze(10000);
		nhi.off = true;

		char method[sizeof(nhi.path) + 8];
		snprintf(method, sizeof(method), "%s._PS3", nhi.path);
		INFO("USB4 %s: in D3, %s\n", nhi.path, method);
		bigtime_t start = system_time();
		status_t status = sACPI->evaluate_method(NULL, method, NULL, NULL);
		INFO("USB4 %s off: pmcsr %#" B_PRIx32 ", _PS3 %s in %" B_PRIdBIGTIME
			" ms, mailbox %#" B_PRIx32 " -> %#" B_PRIx32 "\n", nhi.path,
			pci->read_pci_config(nhi.bus, nhi.device, nhi.function,
				nhi.pm_capability + PCI_pm_status, 2),
			strerror(status), (system_time() - start) / 1000, response,
			alib_response(pci));
	}
	put_module(B_PCI_MODULE_NAME);
}


static void
usb4_power_on()
{
	pci_module_info* pci;
	if (get_module(B_PCI_MODULE_NAME, (module_info**)&pci) != B_OK)
		return;

	for (int32 i = sNHICount - 1; i >= 0; i--) {
		usb4_nhi& nhi = sNHIs[i];
		if (!nhi.off)
			continue;
		nhi.off = false;

		uint16 control = pci->read_pci_config(nhi.bus, nhi.device,
			nhi.function, nhi.pm_capability + PCI_pm_status, 2);
		pci->write_pci_config(nhi.bus, nhi.device, nhi.function,
			nhi.pm_capability + PCI_pm_status, 2,
			(control & ~(PCI_pm_mask | PCI_pm_status_pme_enable))
				| PCI_pm_status_pme_status);
		snooze(10000);

		char method[sizeof(nhi.path) + 8];
		snprintf(method, sizeof(method), "%s._PS0", nhi.path);
		status_t status = sACPI->evaluate_method(NULL, method, NULL, NULL);

		// D3hot to D0 resets it (No_Soft_Reset is clear): the BARs and the
		// rest of the header come back, the command register last
		for (uint32 j = B_COUNT_OF(nhi.config) - 1; j >= 2; j--) {
			pci->write_pci_config(nhi.bus, nhi.device, nhi.function, j * 4, 4,
				nhi.config[j]);
		}
		pci->write_pci_config(nhi.bus, nhi.device, nhi.function, PCI_command,
			2, nhi.config[1] & 0xffff);

		INFO("USB4 %s on: pmcsr %#" B_PRIx32 ", _PS0 %s, id %#" B_PRIx32
			", bar0 %#" B_PRIx32 "\n", nhi.path,
			pci->read_pci_config(nhi.bus, nhi.device, nhi.function,
				nhi.pm_capability + PCI_pm_status, 2),
			strerror(status),
			pci->read_pci_config(nhi.bus, nhi.device, nhi.function, 0, 4),
			pci->read_pci_config(nhi.bus, nhi.device, nhi.function, 0x10, 4));
	}

	// the USB3 controllers on the same bus (the ones behind the routers)
	for (int32 i = 0; i < sNHICount; i++) {
		if (i > 0 && sNHIs[i].bus == sNHIs[i - 1].bus)
			continue;
		for (uint8 function = 0; function < 8; function++) {
			uint32 id = pci->read_pci_config(sNHIs[i].bus, 0, function, 0, 4);
			if (id == 0xffffffff)
				continue;
			INFO("USB4 domain back: %02x:00.%u id %#" B_PRIx32 " class %#"
				B_PRIx32 "\n", sNHIs[i].bus, function, id,
				pci->read_pci_config(sNHIs[i].bus, 0, function, 8, 4) >> 8);
		}
	}
	put_module(B_PCI_MODULE_NAME);
}


//	#pragma mark - storage


/*!	A disk its driver left in D3hot for the sleep (nvme_disk "s2idle_d3")
	goes to D3cold, as on Linux: its power resources for D3hot (_PR3) are
	turned off. Not for the power: in S0i3 the platform holds the disk in
	reset either way, and only the resources' _ON lets it out again (on the
	Framework 13, \_SB.PCI0.GPP8.P0NV._ON gives back the link and lifts
	PERST#), which its driver then finds in D0, to be reset.
*/
#define STORAGE_MAX_RESOURCES	4

struct storage_power {
	uint8	bus;
	uint8	device;
	uint8	function;
	int32	count;
	char	resources[STORAGE_MAX_RESOURCES][128];
};

static storage_power sStorage[2];
static int32 sStorageCount;


static void
storage_power_off()
{
	sStorageCount = 0;
	pci_module_info* pci;
	if (get_module(B_PCI_MODULE_NAME, (module_info**)&pci) != B_OK)
		return;

	pci_info info;
	for (int32 i = 0; pci->get_nth_pci_info(i, &info) == B_OK
			&& sStorageCount < (int32)B_COUNT_OF(sStorage); i++) {
		if (info.class_base != PCI_mass_storage
			|| info.class_sub != PCI_nvm) {
			continue;
		}
		uint8 pm;
		if (pci->find_pci_capability(info.bus, info.device, info.function,
				PCI_cap_id_pm, &pm) != B_OK
			|| (pci->read_pci_config(info.bus, info.device, info.function,
				pm + PCI_pm_status, 2) & PCI_pm_mask) != PCI_pm_state_d3) {
			continue;
		}
		char path[128];
		if (!pci_acpi_path(pci, info.bus, info.device, info.function, path,
				sizeof(path))) {
			continue;
		}

		char method[160];
		snprintf(method, sizeof(method), "%s._PR3", path);
		acpi_data result = { ACPI_ALLOCATE_BUFFER, NULL };
		if (sACPI->evaluate_method(NULL, method, NULL, &result) != B_OK)
			continue;
		storage_power& storage = sStorage[sStorageCount];
		storage.bus = info.bus;
		storage.device = info.device;
		storage.function = info.function;
		storage.count = 0;
		acpi_object_type* object = (acpi_object_type*)result.pointer;
		if (object != NULL && object->object_type == ACPI_TYPE_PACKAGE) {
			for (uint32 j = 0; j < object->package.count
					&& storage.count < STORAGE_MAX_RESOURCES; j++) {
				acpi_object_type* element = &object->package.objects[j];
				if (element->object_type != ACPI_TYPE_LOCAL_REFERENCE
					|| sACPI->get_name(element->reference.handle, 0,
						storage.resources[storage.count], 128) != B_OK) {
					continue;
				}
				storage.count++;
			}
		}
		free(result.pointer);

		for (int32 j = 0; j < storage.count; j++) {
			snprintf(method, sizeof(method), "%s._OFF",
				storage.resources[j]);
			INFO("storage %02x:%02x.%x (%s): %s: %s\n", info.bus,
				info.device, info.function, path, method,
				strerror(sACPI->evaluate_method(NULL, method, NULL, NULL)));
		}
		if (storage.count > 0)
			sStorageCount++;
	}
	put_module(B_PCI_MODULE_NAME);
}


static void
storage_power_on()
{
	if (sStorageCount == 0)
		return;
	pci_module_info* pci;
	if (get_module(B_PCI_MODULE_NAME, (module_info**)&pci) != B_OK)
		return;

	for (int32 i = sStorageCount - 1; i >= 0; i--) {
		storage_power& storage = sStorage[i];
		for (int32 j = storage.count - 1; j >= 0; j--) {
			char method[160];
			snprintf(method, sizeof(method), "%s._ON", storage.resources[j]);
			status_t status = sACPI->evaluate_method(NULL, method, NULL,
				NULL);
			INFO("storage %02x:%02x.%x: %s: %s\n", storage.bus,
				storage.device, storage.function, method, strerror(status));
		}

		// until it answers again (Linux waits for a second, too)
		bigtime_t start = system_time();
		uint32 id;
		do {
			id = pci->read_pci_config(storage.bus, storage.device,
				storage.function, PCI_vendor_id, 4);
			if (id != 0xffffffff)
				break;
			snooze(10000);
		} while (system_time() - start < 1000000);
		INFO("storage %02x:%02x.%x back: id %#" B_PRIx32 " after %"
			B_PRIdBIGTIME " ms\n", storage.bus, storage.device,
			storage.function, id, (system_time() - start) / 1000);
		// as Linux after a D3cold (d3cold_delay): the function may still
		// be setting itself up, and lose what is written to it before
		snooze(100000);
	}
	sStorageCount = 0;
	put_module(B_PCI_MODULE_NAME);
}


//	#pragma mark - the sleep


/*!	A suspend or resume that does not finish (a driver that never comes
	back) leaves nothing to look at: the machine reboots instead, warm, so
	that the next boot prints the end of the suspend trace. */
/*!	The FCH's watchdog timer resets the machine when the sleep or the way
	out hangs for good (the CPU stops, so the timer below cannot run): with
	every step of the suspend trace kept in a page that a reset leaves
	alone, the next boot prints where it stopped. Opt-in, "hw_watchdog
	<seconds>" in the "suspend" kernel settings; the idle loop kicks it on
	every wake-up (the RTC alarm looks at the lid every kLidPollSeconds),
	and restarts it, as an S0i3 stops it.
	As Linux' sp5100_tco for an EFCH with MMIO.
*/
#define AMD_FCH_ACPI_MMIO			0xfed80000
#define AMD_FCH_PM_DECODE_EN		0x300
#define AMD_FCH_PM_WDT_TIMER_EN		0x80
#define AMD_FCH_WDT_CONTROL			0xb00
#define AMD_FCH_WDT_COUNT			0xb04
#define AMD_FCH_WDT_RUN				0x01
#define AMD_FCH_WDT_FIRED			0x02
#define AMD_FCH_WDT_POWER_OFF		0x04
#define AMD_FCH_WDT_DISABLED		0x08
#define AMD_FCH_WDT_TRIGGER			0x80

static volatile uint8* sFCHWatchdog;
static uint32 sFCHWatchdogSeconds;


static bool
suspend_progress_wanted()
{
	void* settings = load_driver_settings("suspend");
	bool wanted = get_driver_boolean_parameter(settings, "suspend_progress",
		false, true);
	unload_driver_settings(settings);
	return wanted;
}


static uint32
fch_watchdog_wanted()
{
	void* settings = load_driver_settings("suspend");
	const char* value = get_driver_parameter(settings, "hw_watchdog", NULL,
		NULL);
	uint32 seconds = value != NULL ? strtoul(value, NULL, 10) : 0;
	unload_driver_settings(settings);
	return seconds;
}


/*!	Restarts the watchdog after an S0i3, which stops it: decoding, the
	count and the run bit again, quietly. */
static void
fch_watchdog_refresh()
{
	if (sFCHWatchdog == NULL || sFCHWatchdogSeconds == 0)
		return;
	sFCHWatchdog[AMD_FCH_PM_DECODE_EN] |= AMD_FCH_PM_WDT_TIMER_EN;
	volatile uint32* control = (volatile uint32*)(sFCHWatchdog
		+ AMD_FCH_WDT_CONTROL);
	*(volatile uint32*)(sFCHWatchdog + AMD_FCH_WDT_COUNT)
		= sFCHWatchdogSeconds;
	uint32 value = (*control & ~(AMD_FCH_WDT_FIRED | AMD_FCH_WDT_POWER_OFF
		| AMD_FCH_WDT_DISABLED)) | AMD_FCH_WDT_RUN;
	*control = value;
	*control = value | AMD_FCH_WDT_TRIGGER;
}


/*!	Resets the machine now, through the watchdog: a warm reset that leaves
	the suspend trace page alone, and works when a reboot does not. */
static void
fch_watchdog_reset_now()
{
	if (sFCHWatchdog == NULL)
		return;
	sFCHWatchdogSeconds = 1;
	fch_watchdog_refresh();
	for (int i = 0; i < 3000; i++)
		spin(1000);
}


static void
fch_watchdog_arm(uint32 seconds)
{
	if (seconds == 0 || gCPU[0].arch.vendor != VENDOR_AMD)
		return;
	if (sFCHWatchdog == NULL) {
		void* address;
		if (map_physical_memory("amd fch watchdog", AMD_FCH_ACPI_MMIO,
				B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
				B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address) < 0) {
			return;
		}
		sFCHWatchdog = (volatile uint8*)address;
	}

	// decoding the watchdog's registers starts its timer, too
	volatile uint8* decode = sFCHWatchdog + AMD_FCH_PM_DECODE_EN;
	*decode |= AMD_FCH_PM_WDT_TIMER_EN;
	volatile uint32* control = (volatile uint32*)(sFCHWatchdog
		+ AMD_FCH_WDT_CONTROL);
	uint32 value = *control;
	if ((value & AMD_FCH_WDT_DISABLED) != 0) {
		INFO("FCH watchdog disabled (control %#" B_PRIx32 ")\n", value);
		return;
	}
	if ((value & AMD_FCH_WDT_FIRED) != 0)
		INFO("FCH watchdog fired last time\n");

	*(volatile uint32*)(sFCHWatchdog + AMD_FCH_WDT_COUNT) = seconds;
	value = (value & ~(AMD_FCH_WDT_FIRED | AMD_FCH_WDT_POWER_OFF))
		| AMD_FCH_WDT_RUN;
	*control = value;
	// (the trigger has to be a write of its own)
	*control = value | AMD_FCH_WDT_TRIGGER;
	sFCHWatchdogSeconds = seconds;
	INFO("FCH watchdog armed: reset after %" B_PRIu32 " s\n", seconds);
}


static void
fch_watchdog_disarm()
{
	if (sFCHWatchdog == NULL || sFCHWatchdogSeconds == 0)
		return;
	volatile uint32* control = (volatile uint32*)(sFCHWatchdog
		+ AMD_FCH_WDT_CONTROL);
	*control &= ~(AMD_FCH_WDT_RUN | AMD_FCH_WDT_FIRED);
	sFCHWatchdogSeconds = 0;
}


static const bigtime_t kAfterWakeWatchdogTime = 60000000;
static timer sAfterWakeWatchdog;


/*!	The FCH watchdog stays armed for a minute after the sleep, as some of
	the hangs come only once everything is back; this ends it. */
static int32
after_wake_watchdog(timer*)
{
	fch_watchdog_disarm();
	x86_suspend_note_phase(X86_SUSPEND_PROGRESS_AFTER);
	return B_HANDLED_INTERRUPT;
}


static const bigtime_t kResumeWatchdogTimeout = 90000000;
static timer sResumeWatchdog;
static const char* sWatchdogPhase;


static Thread* sSleepThread;


static void
trace_symbol(const char* what, addr_t address)
{
	const char* symbol = NULL;
	const char* image = NULL;
	addr_t base = 0;
	bool exact;
	if (elf_debug_lookup_symbol_address(address, &base, &symbol, &image,
			&exact) == B_OK && symbol != NULL) {
		device_manager_suspend_trace("%s %#" B_PRIxADDR " = %s:%s+%#"
			B_PRIxADDR, what, address, image != NULL ? image : "?", symbol,
			address - base);
	} else
		device_manager_suspend_trace("%s %#" B_PRIxADDR, what, address);
}


static int32
resume_watchdog(timer* /*timer*/)
{
	// where it is stuck: the CPU it spins on, or what the thread waits for
	// (these lines leave the last one before them in the CMOS)
	x86_suspend_hold_progress_text();
	trace_symbol("stuck: interrupted at",
		(addr_t)arch_debug_get_interrupt_pc(NULL));
	Thread* thread = sSleepThread;
	if (thread != NULL) {
		device_manager_suspend_trace("stuck: sleep thread state %d, wait type "
			"%d", thread->state, thread->wait.type);
		trace_symbol("stuck: waits on", (addr_t)thread->wait.object);
	}
	device_manager_suspend_trace("the %s did not finish in %" B_PRIdBIGTIME
		" s: resetting", sWatchdogPhase, kResumeWatchdogTimeout / 1000000);
	x86_suspend_save_trace();
	fch_watchdog_reset_now();
	arch_cpu_shutdown(true);
	return B_HANDLED_INTERRUPT;
}


static int32
sci_wake(void* /*data*/)
{
	if (atomic_get(&sActive) != 0)
		atomic_test_and_set(&sWakeReason, X86_S2IDLE_WAKE_SCI, 0);
	return B_UNHANDLED_INTERRUPT;
}


static int32
find_sci()
{
	void* table;
	if (sACPI->get_table("FACP", 0, &table) != B_OK)
		return -1;
	// SCI_INT, a 16 bit field at offset 46 of the FADT
	return *(uint16*)((uint8*)table + 46);
}


status_t
x86_suspend_enter_s2idle(x86_suspend_s2idle_args* args)
{
	MutexLocker locker(sLock);

	if (get_module(B_ACPI_MODULE_NAME, (module_info**)&sACPI) != B_OK)
		return B_NOT_SUPPORTED;
	BPrivate::CObjectDeleter<const char, status_t, put_module>
		acpiPutter(B_ACPI_MODULE_NAME);

	lps0_probe();
	lpit_probe();
	pmc_probe();
	lid_probe();
	if (sSCI < 0)
		sSCI = find_sci();
	if (sSCI < 0)
		return B_NOT_SUPPORTED;

	uint32 flags = args->flags;
	device_manager_clear_suspend_trace();
	INFO("entering s2idle, flags %#" B_PRIx32 ", timeout %" B_PRIu32 " ms\n",
		flags, args->timeout_ms);
	cancel_timer(&sAfterWakeWatchdog);
	uint32 watchdogSeconds = fch_watchdog_wanted();
	// the trace in CMOS too ("suspend_progress true", or with the watchdog)
	bool progress = watchdogSeconds != 0 || suspend_progress_wanted();
	if (progress) {
		x86_suspend_start_progress();
		device_manager_set_suspend_trace_hook(&x86_suspend_save_trace);
		x86_suspend_save_trace();
	}
	if (watchdogSeconds != 0)
		fch_watchdog_arm(watchdogSeconds);

	// (the syslog daemon gets to write that first: a sleep that never ends
	// leaves it behind)
	snooze(300000);
	_kern_sync();

	// Everything moves to the boot CPU: the others idle (their interrupts
	// go to the boot CPU), the boot CPU runs the loop below.
	int32 cpuCount = smp_get_num_cpus();
	bool wasEnabled[SMP_MAX_CPUS] = {};
	for (int32 cpu = 0; cpu < cpuCount; cpu++)
		wasEnabled[cpu] = !gCPU[cpu].disabled;
	if (!wasEnabled[0])
		cpu_set_enabled(0, true);
	for (int32 cpu = 1; cpu < cpuCount; cpu++) {
		if (wasEnabled[cpu])
			cpu_set_enabled(cpu, false);
	}
	while (smp_get_current_cpu() != 0)
		thread_yield();
	Thread* thread = thread_get_current_thread();
	thread_pin_to_current_cpu(thread);
	sSleepThread = thread;

	// the deepest C-states for the idle CPUs
	int32 oldMode = _user_get_scheduler_mode();
	scheduler_set_operation_mode(SCHEDULER_MODE_POWER_SAVING);

	uint32 deviceFlags = 0;
	if ((flags & X86_SUSPEND_SKIP_POWER_HOOKS) != 0)
		deviceFlags |= DEVICE_MANAGER_SKIP_POWER_HOOKS;
	if ((flags & X86_SUSPEND_SKIP_DEVICE_TREE) != 0)
		deviceFlags |= DEVICE_MANAGER_SKIP_DEVICE_TREE;
	if ((flags & X86_SUSPEND_LIGHT_SLEEP) != 0)
		deviceFlags |= DEVICE_MANAGER_LIGHT_SLEEP;
	// (read before the disks may sleep)
	bool deepSteps = (flags & (X86_SUSPEND_SKIP_DEVICES
		| X86_SUSPEND_LIGHT_SLEEP)) == 0;
	bool usb4Off = deepSteps && gCPU[0].arch.vendor == VENDOR_AMD
		&& usb4_power_off_wanted();
	bool storageOff = deepSteps && deep_step_wanted("storage_power_off");

	sWatchdogPhase = "suspend";
	add_timer(&sResumeWatchdog, &resume_watchdog, kResumeWatchdogTimeout,
		B_ONE_SHOT_RELATIVE_TIMER);
	if ((flags & X86_SUSPEND_SKIP_DEVICES) == 0)
		device_manager_suspend(ACPI_POWER_STATE_ON, deviceFlags);
	if (usb4Off)
		usb4_power_off();
	if (storageOff)
		storage_power_off();

	// as Linux's acpi_s2idle_prepare_late() and amd_pmc_s2idle_prepare()
	if (sLPS0Path[0] != '\0') {
		lps0_amd(LPS0_AMD_SCREEN_OFF);
		lps0_intel(LPS0_SCREEN_OFF);
		lps0_microsoft(LPS0_SCREEN_OFF);
		lps0_amd(LPS0_AMD_ENTRY);
		lps0_microsoft(LPS0_MS_STANDBY_ENTRY);
		lps0_microsoft(LPS0_ENTRY);
		lps0_intel(LPS0_ENTRY);
	}
	device_manager_suspend_trace("LPS0 entry calls done");
	pmc_start_log();
	status_t hintStatus = pmc_send(AMD_PMC_MSG_OS_HINT, 1);
	if (sPMC != NULL)
		device_manager_suspend_trace("OS hint: %s", strerror(hintStatus));
	uint64 entryBefore = fch_time(AMD_FCH_S0I3_ENTRY);

	install_io_interrupt_handler(sSCI, &sci_wake, NULL, 0);
	atomic_set(&sWakeReason, 0);

	// The RTC alarm ends the timeout (rounded up to the next second, after
	// the APIC deadline), and looks at the lid every kLidPollSeconds on the
	// way: the lid's SCI must not be the only way out.
	bool ignoreLid = (flags & X86_SUSPEND_IGNORE_LID) != 0;
	bool pollLid = !ignoreLid && sLidPath[0] != '\0';
	uint32 alarmSeconds = args->timeout_ms != 0
		? ((uint64)args->timeout_ms + 1999) / 1000 : 0;
		// what is left of the timeout, 0 none
	uint32 armedSeconds = 0;
	uint32 armedAt = 0;
	atomic_set(&sAlarmFired, 0);
	bool rtcAlarm = false;
	if ((alarmSeconds != 0 || pollLid)
		&& sACPI->install_fixed_event_handler(ACPI_EVENT_RTC,
			&rtc_alarm_event, NULL) == B_OK) {
		armedSeconds = alarm_period(alarmSeconds, pollLid);
		rtcAlarm = rtc_arm_alarm(armedSeconds, &armedAt);
		if (!rtcAlarm)
			sACPI->remove_fixed_event_handler(ACPI_EVENT_RTC, &rtc_alarm_event);
	}
	uint32 lidPolls = 0;

	// Nothing else runs on the boot CPU while it sleeps.
	int32 oldPriority = thread->priority;
	set_thread_priority(thread->id, B_REAL_TIME_PRIORITY);

	// No timer interrupts: only the SCI (and devices) end the idling, or the
	// one timer interrupt at the end of the timeout. (The kernel's own timers
	// would wake the CPU hundreds of times a second.)
	cancel_timer(&sResumeWatchdog);
	// without a look at the lid or an alarm, nothing kicks it in the sleep
	bool watchdogInSleep = sFCHWatchdogSeconds != 0
		&& (pollLid || alarmSeconds != 0) && rtcAlarm;
	if (sFCHWatchdogSeconds != 0 && !watchdogInSleep)
		fch_watchdog_disarm();
	device_manager_suspend_trace("idling (alarm %" B_PRIu32 " s)",
		armedSeconds);
	bigtime_t start = system_time();
	bigtime_t deadline = args->timeout_ms != 0
			&& (!rtcAlarm || (flags & X86_SUSPEND_RTC_WAKE_ONLY) == 0)
		? start + (bigtime_t)args->timeout_ms * 1000 : 0;
	{
		InterruptsLocker _;
		arch_timer_clear_hardware_timer();
	}

	int32 wakeupEvents = device_manager_wakeup_events();
	// the fan, whenever the CPU wakes up in the sleep
	int32 fanFirst = ec_fan_rpm();
	int32 fanMax = fanFirst;
	int32 fanLast = fanFirst;
	uint32 fanSamples = 0;
	uint8 batteryFlagsFirst = 0;
	int32 batteryFirst = ec_battery_capacity(&batteryFlagsFirst);
	// how often the CPU woke up between two looks at the lid, and since
	// when it does that a lot (each wake-up ends an S0i3)
	uint32 lookRounds = 0;
	uint32 mostLookRounds = 0;
	uint32 busyLooks = 0;
	bigtime_t firstBusyLook = 0;
	uint32 timerRounds = 0;
	bigtime_t ignoredAt[4] = {};
	atomic_set(&sActive, 1);
	uint32 rounds = 0;
	uint32 ignoredWakeups = 0;
	uint64 lastEntry = entryBefore;
	uint32 slpS0Before = sSLPS0 != NULL ? *sSLPS0 : 0;
	intel_idle_sample idleBefore, idleAfter;
	bool sampleIdle = intel_idle_sample_supported();
	if (sampleIdle)
		intel_read_idle(idleBefore);
	while (true) {
		while (atomic_get(&sWakeReason) == 0
			&& atomic_get(&sAlarmFired) == 0) {
			if (deadline != 0) {
				// (any interrupt lets the kernel program the timer for its
				// own next timer; the hardware timer only goes so far, too)
				InterruptsLocker _;
				bigtime_t now = system_time();
				if (now >= deadline) {
					atomic_test_and_set(&sWakeReason, X86_S2IDLE_WAKE_TIMEOUT,
						0);
					break;
				}
				arch_timer_set_hardware_timer(deadline - now);
			} else {
				// An interrupt in the sleep may have had the kernel program
				// the timer for its own timers again (as when it cancels the
				// first one): then the scheduler's quantum timer comes due,
				// and each one sets the next, every few ms, all night.
				InterruptsLocker _;
				if (apic_available() && apic_lvt_current_timer_count() != 0)
					timerRounds++;
				arch_timer_clear_hardware_timer();
			}
			cpu_idle();
			rounds++;
			lookRounds++;
			fch_watchdog_refresh();
			if (progress)
				x86_suspend_note_round(rounds);
			if (rounds <= 64)
				device_manager_suspend_trace("round %" B_PRIu32, rounds);
			if (fanFirst >= 0) {
				fanLast = ec_fan_rpm();
				fanMax = std::max(fanMax, fanLast);
				fanSamples++;
			}
		}
		// (the alarm's SCI may have been taken for another one)
		if (atomic_get(&sAlarmFired) != 0) {
			// Mask and acknowledge the old alarm before clearing our flags.
			// A single alarm can raise the fixed event more than once. Charge
			// the timeout for actual RTC time, even if the TSC stood still.
			rtc_disarm_alarm();
			if (alarmSeconds != 0) {
				uint32 now = rtc_seconds_of_day(rtc_read(0x0b));
				uint32 elapsed = (now + 86400 - armedAt) % 86400;
				alarmSeconds -= std::min(alarmSeconds, elapsed);
				if (alarmSeconds == 0) {
					atomic_set(&sWakeReason, X86_S2IDLE_WAKE_TIMEOUT);
					break;
				}
			}
			atomic_set(&sAlarmFired, 0);
			atomic_set(&sWakeReason, 0);
			lidPolls++;
			mostLookRounds = std::max(mostLookRounds, lookRounds);
			if (lookRounds > 10 && busyLooks++ == 0)
				firstBusyLook = system_time() - start;
			lookRounds = 0;
			if (pollLid && lid_is_open()) {
				atomic_set(&sWakeReason, X86_S2IDLE_WAKE_SCI);
				INFO("the lid is open (the alarm's look)\n");
				break;
			}
			armedSeconds = alarm_period(alarmSeconds, pollLid);
			rtc_arm_alarm(armedSeconds, &armedAt);
			continue;
		}
		if (atomic_get(&sWakeReason) != X86_S2IDLE_WAKE_SCI
			|| wakeup_is_real(wakeupEvents, ignoreLid)) {
			break;
		}

		if (ignoredWakeups < B_COUNT_OF(ignoredAt))
			ignoredAt[ignoredWakeups] = system_time() - start;
		ignoredWakeups++;
		s0i3_settle(&lastEntry);
		atomic_set(&sWakeReason, 0);
	}
	atomic_set(&sActive, 0);
	bigtime_t slept = system_time() - start;
	uint32 slpS0After = sSLPS0 != NULL ? *sSLPS0 : 0;
	if (sampleIdle)
		intel_read_idle(idleAfter);

	// Setting a timer relies on this.
	call_all_cpus_sync(&apic_timer_restore_per_cpu, NULL);
	{
		// the timers that came due get handled now
		InterruptsLocker _;
		arch_timer_set_hardware_timer(1000);
	}

	sWatchdogPhase = "resume";
	add_timer(&sResumeWatchdog, &resume_watchdog, kResumeWatchdogTimeout,
		B_ONE_SHOT_RELATIVE_TIMER);
	device_manager_suspend_trace("awake after %" B_PRIdBIGTIME " ms",
		slept / 1000);
	if (watchdogSeconds != 0) {
		// (after an S0i3, the watchdog stands still)
		if (sFCHWatchdog != NULL) {
			device_manager_suspend_trace("FCH watchdog after the sleep: "
				"control %#" B_PRIx32 ", decode %#x",
				*(volatile uint32*)(sFCHWatchdog + AMD_FCH_WDT_CONTROL),
				sFCHWatchdog[AMD_FCH_PM_DECODE_EN]);
		}
		if (watchdogInSleep)
			fch_watchdog_refresh();
		else
			fch_watchdog_arm(watchdogSeconds);
	}

	set_thread_priority(thread->id, oldPriority);
	if (rtcAlarm) {
		rtc_disarm_alarm();
		sACPI->remove_fixed_event_handler(ACPI_EVENT_RTC, &rtc_alarm_event);
	}
	remove_io_interrupt_handler(sSCI, &sci_wake, NULL);

	status_t exitHintStatus = pmc_send(AMD_PMC_MSG_OS_HINT, 0);
	uint64 entry = fch_time(AMD_FCH_S0I3_ENTRY);
	uint64 exit = fch_time(AMD_FCH_S0I3_EXIT);
	uint32 idleMask = sPMC != NULL ? pmc_read(sPMCVariant->idle_mask) : 0;
	uint32 blockers = pmc_report_log(slept);

	// as Linux's amd_pmc_s2idle_restore() and acpi_s2idle_restore_early()
	if (sLPS0Path[0] != '\0') {
		lps0_amd(LPS0_AMD_EXIT);
		lps0_intel(LPS0_EXIT);
		lps0_microsoft(LPS0_EXIT);
		lps0_microsoft(LPS0_MS_TURN_ON_DISPLAY);
		lps0_microsoft(LPS0_MS_STANDBY_EXIT);
		lps0_microsoft(LPS0_SCREEN_ON);
		lps0_intel(LPS0_SCREEN_ON);
		lps0_amd(LPS0_AMD_SCREEN_ON);
	}

	device_manager_suspend_trace("LPS0 exit calls done");

	if (usb4Off)
		usb4_power_on();
	storage_power_on();
	if ((flags & X86_SUSPEND_SKIP_DEVICES) == 0)
		device_manager_resume(deviceFlags);

	cancel_timer(&sResumeWatchdog);
	if (watchdogSeconds != 0)
		fch_watchdog_arm(watchdogSeconds);
	else
		fch_watchdog_disarm();
	if (progress) {
		add_timer(&sAfterWakeWatchdog, &after_wake_watchdog,
			kAfterWakeWatchdogTime, B_ONE_SHOT_RELATIVE_TIMER);
	}
	scheduler_set_operation_mode((scheduler_mode)oldMode);

	thread_unpin_from_current_cpu(thread);
	for (int32 cpu = 1; cpu < cpuCount; cpu++) {
		if (wasEnabled[cpu])
			cpu_set_enabled(cpu, true);
	}

	// In the SoC's deepest state the cores are without power, too, and what
	// the firmware puts back is its business: have the frequency module
	// write its registers again, as after a suspend to RAM. (They are the
	// values it wrote before; the module's mode did not change above.)
	cpu_set_scheduler_mode((scheduler_mode)oldMode);

	args->wake_reason = atomic_get(&sWakeReason);
	args->slept_us = slept;
	args->idle_rounds = rounds;
	args->pmc_idle_mask = idleMask;
	args->s0i3_entered = entry != entryBefore && exit > entry;
	args->s0i3_us = args->s0i3_entered ? (exit - entry) / 48 : 0;
	args->s0i3_blockers = blockers;

	INFO("woke up (%s%s) after %" B_PRIdBIGTIME " ms, %" B_PRIu32 " rounds, %"
		B_PRIu32 " SCIs slept through\n",
		args->wake_reason == X86_S2IDLE_WAKE_SCI ? "SCI" : "timeout",
		atomic_get(&sAlarmFired) != 0 ? ", RTC alarm"
			: rtcAlarm ? "" : ", no RTC alarm",
		slept / 1000, rounds, ignoredWakeups);
	if (sPMC != NULL) {
		INFO("OS hint %s/%s; S0i3 %s (%" B_PRIu64 " ms of the last); "
			"PMC idle mask %#" B_PRIx32 "\n", strerror(hintStatus),
			strerror(exitHintStatus), args->s0i3_entered ? "entered" : "not entered",
			args->s0i3_us / 1000, idleMask);
	}
	if (sSLPS0 != NULL && slpS0Before != UINT32_MAX && slpS0After != UINT32_MAX) {
		// Unsigned subtraction also handles a wrap during the sleep.
		uint32 ticks = slpS0After - slpS0Before;
		INFO("SLP_S0 residency %" B_PRIu64 " ms (%" B_PRIu32 " ticks)\n",
			(uint64)ticks * 1000 / sSLPS0Frequency, ticks);
	}
	if (sampleIdle)
		intel_report_idle(idleBefore, idleAfter);
	if (lidPolls != 0)
		INFO("looked at the lid %" B_PRIu32 " times\n", lidPolls);
	if (fanFirst >= 0) {
		INFO("fan in the sleep: %" B_PRId32 " rpm at the start, at most %"
			B_PRId32 ", %" B_PRId32 " at the end (%" B_PRIu32 " looks)\n",
			fanFirst, fanMax, fanLast, fanSamples);
	}
	if (lidPolls != 0 || timerRounds != 0) {
		INFO("wake-ups between two looks: at most %" B_PRIu32 ", more than 10 "
			"in %" B_PRIu32 " looks (the first after %" B_PRIdBIGTIME " s); "
			"the timer was set again in %" B_PRIu32 " rounds\n", mostLookRounds,
			busyLooks, firstBusyLook / 1000000, timerRounds);
	}
	if (ignoredWakeups != 0) {
		char times[64];
		size_t length = 0;
		times[0] = '\0';
		for (uint32 i = 0; i < std::min(ignoredWakeups,
				(uint32)B_COUNT_OF(ignoredAt)); i++) {
			length += snprintf(times + length, sizeof(times) - length,
				" %" B_PRIdBIGTIME, ignoredAt[i] / 1000000);
		}
		INFO("SCIs slept through after (s):%s\n", times);
	}
	uint8 batteryFlagsLast = 0;
	int32 batteryLast = ec_battery_capacity(&batteryFlagsLast);
	if (batteryFirst >= 0) {
		INFO("battery: %" B_PRId32 " mAh (flags %#x) at the start, %" B_PRId32
			" mAh (flags %#x) at the end\n", batteryFirst, batteryFlagsFirst,
			batteryLast, batteryFlagsLast);
	}
	if (progress) {
		x86_suspend_note_phase(X86_SUSPEND_PROGRESS_BACK);
		device_manager_set_suspend_trace_hook(NULL);
	}
	return B_OK;
}
