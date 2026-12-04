/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */

/*!	arm64 test driver for #296: aborts of cache maintenance instructions
	("dc ivac") on a driver's own kernel area.

	A writable page is mapped read-only until its first write (the software
	dirty bit of VMSAv8TranslationMap), and a CPU can hold a read-only TLB
	entry of a page another CPU has made writable since (only the local entry
	is dropped, #237). "dc ivac" needs write permission: it takes a permission
	fault there, reported with CM and WnR set. The kernel took it as a read,
	and the fault ended in a panic ("unhandled page fault in kernel space")
	for an area that maps physical memory (vm_map_physical_memory_vecs(), as
	apple_agx's buffers), or in an endless fault loop for a wired area.

	Two devices:

	/dev/misc/cache_maintenance_fault_test/synthetic
		Feeds the kernel's data abort handler the aborts hardware takes (an
		iframe with the ESR of a "dc ivac" permission fault), with a fault
		handler set, so that a kernel without the fix fails the checks
		instead of panicking. Safe anywhere, also under QEMU, which runs
		"dc ivac" without translating the address (no abort at all).

	/dev/misc/cache_maintenance_fault_test/hardware
		Runs real "dc ivac" on such pages: a clean page of a physical-memory
		area, a clean page of a wired area, and a page made writable on one
		CPU while another holds a read-only TLB entry of it. On real hardware
		a kernel without the fix panics (or hangs) here. Under QEMU it shows
		that no abort was taken.

	Read either device ("cat") to run the tests; the report is the content.
*/


#include <stdio.h>
#include <string.h>

#include <Drivers.h>
#include <KernelExport.h>

#include <arch/arm64/arch_thread_types.h>
#include <arch/arm64/arm_registers.h>
#include <kernel.h>
#include <smp.h>
#include <thread.h>
#include <util/AutoLock.h>
#include <util/iovec_support.h>
#include <vm/vm.h>
#include <vm/VMAddressSpace.h>
#include <vm/vm_types.h>
#include <vm/VMTranslationMap.h>


int32 api_version = B_CUR_DRIVER_API_VERSION;

extern "C" void do_sync_handler(iframe* frame);


static const char* sDeviceNames[] = {
	"misc/cache_maintenance_fault_test/synthetic",
	"misc/cache_maintenance_fault_test/hardware",
	NULL
};

// data abort from the current EL (EC 0x25), IL set
static const uint64 kDataAbortEL1 = (0x25UL << 26) | (1UL << 25);
static const uint64 kEsrPermissionL3CM
	= kDataAbortEL1 | ISS_DATA_CM | ISS_DATA_WnR | ISS_DATA_DFSC_PF_L3;
	// 0x9600014f, as seen on the M1 iMac
static const uint64 kEsrTranslationL3CM
	= kDataAbortEL1 | ISS_DATA_CM | ISS_DATA_WnR | ISS_DATA_DFSC_TF_L3;
	// 0x96000147, DC CVAU on a page not mapped yet (#238)

static const size_t kReportSize = 8192;


struct Report {
	char*	text;
	size_t	length;
	int32	failures;

	void Print(const char* format, ...)
	{
		va_list args;
		va_start(args, format);
		char line[256];
		vsnprintf(line, sizeof(line), format, args);
		va_end(args);
		dprintf("cache_maintenance_fault_test: %s", line);
		size_t lineLength = strlen(line);
		if (length + lineLength < kReportSize) {
			memcpy(text + length, line, lineLength);
			length += lineLength;
			text[length] = '\0';
		}
	}

	void Check(bool ok, const char* name, const char* detail)
	{
		if (!ok)
			failures++;
		Print("%s: %s%s%s\n", ok ? "PASS" : "FAIL", name,
			detail != NULL ? " - " : "", detail != NULL ? detail : "");
	}
};


struct Cookie {
	char	text[kReportSize];
	size_t	length;
};


static void
sentinel_fault_handler()
{
	// never run: its address only marks a redirected iframe
}


/*!	Hands \a esr / \a va to the data abort handler as an abort of a kernel
	instruction. Returns whether the handler gave up and redirected the
	iframe to the thread's fault handler (where the kernel would otherwise
	have panicked).
*/
static bool
simulate_abort(addr_t va, uint64 esr, bool interruptsDisabled)
{
	iframe frame;
	memset(&frame, 0, sizeof(frame));
	frame.elr = (addr_t)&simulate_abort;
	frame.spsr = PSR_M_EL1h | (interruptsDisabled ? PSR_I : 0);
	frame.esr = esr;
	frame.far = va;

	Thread* thread = thread_get_current_thread();
	void (*oldHandler)(void) = thread->fault_handler;
	thread->fault_handler = sentinel_fault_handler;
	do_sync_handler(&frame);
	thread->fault_handler = oldHandler;

	return frame.elr == (addr_t)&sentinel_fault_handler;
}


static uint32
query_flags(addr_t va)
{
	VMTranslationMap* map = VMAddressSpace::Kernel()->TranslationMap();
	phys_addr_t physical;
	uint32 flags = 0;
	map->Lock();
	map->Query(va, &physical, &flags);
	map->Unlock();
	return flags;
}


/*!	A kernel area over physical memory, as apple_agx makes its buffers:
	a B_CONTIGUOUS area provides the memory, a second area maps it through
	vm_map_physical_memory_vecs(). Its pages are mapped clean (read-only).
*/
struct PhysicalArea {
	area_id		backing;
	area_id		area;
	uint8*		address;
	size_t		size;

	PhysicalArea(size_t pages)
		:
		backing(-1), area(-1), address(NULL), size(pages * B_PAGE_SIZE)
	{
		void* backingAddress;
		backing = create_area("cm fault test backing", &backingAddress,
			B_ANY_KERNEL_ADDRESS, size, B_CONTIGUOUS,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
		if (backing < 0)
			return;
		physical_entry entry;
		if (get_memory_map(backingAddress, B_PAGE_SIZE, &entry, 1) != B_OK)
			return;
		generic_io_vec vec;
		vec.base = entry.address;
		vec.length = size;
		void* mapped = NULL;
		addr_t mappedSize = size;
		area = vm_map_physical_memory_vecs(B_SYSTEM_TEAM, "cm fault test",
			&mapped, B_ANY_KERNEL_ADDRESS, &mappedSize,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &vec, 1);
		if (area >= 0)
			address = (uint8*)mapped;
	}

	~PhysicalArea()
	{
		if (area >= 0)
			delete_area(area);
		if (backing >= 0)
			delete_area(backing);
	}

	bool IsValid() const { return address != NULL; }
};


struct WiredArea {
	area_id		area;
	uint8*		address;

	WiredArea(size_t pages, uint32 lock, uint32 protection)
		:
		area(-1), address(NULL)
	{
		void* mapped;
		area = create_area("cm fault test wired", &mapped,
			B_ANY_KERNEL_ADDRESS, pages * B_PAGE_SIZE, lock, protection);
		if (area >= 0)
			address = (uint8*)mapped;
	}

	~WiredArea()
	{
		if (area >= 0)
			delete_area(area);
	}

	bool IsValid() const { return address != NULL; }
};


static void
run_synthetic(Report& report)
{
	report.Print("synthetic aborts (ESR %#" B_PRIx64 " = dc ivac permission "
		"fault, level 3)\n", kEsrPermissionL3CM);

	{
		PhysicalArea area(4);
		if (!area.IsValid()) {
			report.Check(false, "physical area", "could not be created");
			return;
		}
		addr_t page = (addr_t)area.address;
		uint32 before = query_flags(page);
		report.Check((before & PAGE_PRESENT) != 0
				&& (before & PAGE_MODIFIED) == 0,
			"physical area: a new page is mapped clean (read-only)", NULL);

		bool redirected = simulate_abort(page + 64, kEsrPermissionL3CM, false);
		uint32 after = query_flags(page);
		report.Check(!redirected && (after & PAGE_MODIFIED) != 0,
			"physical area, clean page: dc ivac fault is resolved",
			redirected ? "not resolved: the kernel panics here"
				: (after & PAGE_MODIFIED) == 0
					? "page still read-only: the kernel faults forever"
					: NULL);

		// the same with interrupts off (a driver under a spinlock)
		page += B_PAGE_SIZE;
		redirected = simulate_abort(page, kEsrPermissionL3CM, true);
		after = query_flags(page);
		report.Check(!redirected && (after & PAGE_MODIFIED) != 0,
			"physical area, clean page, interrupts off: resolved",
			redirected ? "not resolved: the kernel panics here" : NULL);

		// A page that is writable already: the abort comes from a stale
		// read-only TLB entry this CPU held from before another CPU wrote it.
		page += B_PAGE_SIZE;
		area.address[page - (addr_t)area.address] = 1;
		before = query_flags(page);
		redirected = simulate_abort(page, kEsrPermissionL3CM, false);
		report.Check((before & PAGE_MODIFIED) != 0 && !redirected,
			"physical area, writable page (stale TLB entry): resolved",
			redirected ? "not resolved: the kernel panics here" : NULL);
	}

	{
		WiredArea area(2, B_FULL_LOCK,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
		if (!area.IsValid()) {
			report.Check(false, "wired area", "could not be created");
			return;
		}
		addr_t page = (addr_t)area.address;
		uint32 before = query_flags(page);
		bool redirected = simulate_abort(page, kEsrPermissionL3CM, false);
		uint32 after = query_flags(page);
		report.Check((before & PAGE_MODIFIED) == 0 && !redirected
				&& (after & PAGE_MODIFIED) != 0,
			"wired area, clean page: dc ivac fault is resolved",
			redirected ? "not resolved: the kernel panics here"
				: (after & PAGE_MODIFIED) == 0
					? "page still read-only: the kernel faults forever"
					: NULL);
	}

	{
		// "dc ivac" on memory the kernel may only read is refused (a driver
		// bug, which may not discard data), not retried forever
		WiredArea area(1, B_FULL_LOCK, B_KERNEL_READ_AREA);
		if (!area.IsValid()) {
			report.Check(false, "read-only area", "could not be created");
			return;
		}
		addr_t page = (addr_t)area.address;
		bool redirected = simulate_abort(page, kEsrPermissionL3CM, false);
		uint32 after = query_flags(page);
		report.Check(redirected && (after & PAGE_MODIFIED) == 0,
			"read-only area: dc ivac fault is refused",
			!redirected ? "taken as resolved: the kernel faults forever"
				: NULL);
	}

	{
		// #238: a cache maintenance instruction on a page that is not mapped
		// yet is a read; the page gets mapped, clean
		WiredArea area(2, B_NO_LOCK,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
		if (!area.IsValid()) {
			report.Check(false, "lazy area", "could not be created");
			return;
		}
		addr_t page = (addr_t)area.address;
		uint32 before = query_flags(page);
		bool redirected = simulate_abort(page, kEsrTranslationL3CM, false);
		uint32 after = query_flags(page);
		report.Check((before & PAGE_PRESENT) == 0 && !redirected
				&& (after & PAGE_PRESENT) != 0
				&& (after & PAGE_MODIFIED) == 0,
			"lazy area, unmapped page: translation fault mapped as a read",
			NULL);
	}
}


static inline void
dc_ivac(addr_t address)
{
	asm volatile("dc ivac, %0" :: "r"(address) : "memory");
	asm volatile("dsb sy" ::: "memory");
}


struct CrossCPUData {
	addr_t			address;
	volatile uint8	value;
};


static void
read_on_cpu(void* _data, int cpu)
{
	CrossCPUData* data = (CrossCPUData*)_data;
	data->value = *(volatile uint8*)data->address;
}


static void
dc_ivac_on_cpu(void* _data, int cpu)
{
	CrossCPUData* data = (CrossCPUData*)_data;
	dc_ivac(data->address);
}


static void
run_hardware(Report& report)
{
	report.Print("real dc ivac (a kernel without the #296 fix panics or "
		"hangs here on hardware)\n");

	{
		PhysicalArea area(1);
		if (!area.IsValid()) {
			report.Check(false, "physical area", "could not be created");
			return;
		}
		addr_t page = (addr_t)area.address;
		dc_ivac(page);
		uint32 after = query_flags(page);
		report.Print("physical area, clean page: dc ivac returned, page %s\n",
			(after & PAGE_MODIFIED) != 0 ? "dirty (an abort was taken and "
				"resolved)" : "still clean (no abort: an emulator?)");
		report.Check(true, "physical area, clean page: dc ivac", NULL);
	}

	{
		WiredArea area(1, B_FULL_LOCK,
			B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA);
		if (!area.IsValid()) {
			report.Check(false, "wired area", "could not be created");
			return;
		}
		addr_t page = (addr_t)area.address;
		dc_ivac(page);
		uint32 after = query_flags(page);
		report.Print("wired area, clean page: dc ivac returned, page %s\n",
			(after & PAGE_MODIFIED) != 0 ? "dirty (an abort was taken and "
				"resolved)" : "still clean (no abort: an emulator?)");
		report.Check(true, "wired area, clean page: dc ivac", NULL);
	}

	if (smp_get_num_cpus() < 2) {
		report.Print("one CPU: no stale TLB entry test\n");
		return;
	}

	// One CPU caches a read-only entry of a clean page, the other one writes
	// it (fixup_entry() drops only its own entry), and the first one runs
	// "dc ivac" in an inter-CPU call, with interrupts off.
	const int kPages = 64;
	PhysicalArea area(kPages);
	if (!area.IsValid()) {
		report.Check(false, "physical area", "could not be created");
		return;
	}
	Thread* thread = thread_get_current_thread();
	thread_pin_to_current_cpu(thread);
	int32 self = smp_get_current_cpu();
	int32 other = self == 0 ? 1 : 0;
	int dirtied = 0;
	for (int i = 0; i < kPages; i++) {
		CrossCPUData data;
		data.address = (addr_t)area.address + i * B_PAGE_SIZE;
		call_single_cpu_sync(other, read_on_cpu, &data);
		*(volatile uint8*)data.address = 1;
		call_single_cpu_sync(other, dc_ivac_on_cpu, &data);
		if ((query_flags(data.address) & PAGE_MODIFIED) != 0)
			dirtied++;
	}
	thread_unpin_from_current_cpu(thread);
	report.Check(dirtied == kPages,
		"stale read-only TLB entry on another CPU: dc ivac in an inter-CPU "
		"call survived", NULL);
}


//	#pragma mark - driver


static status_t
device_open(const char* name, uint32 openMode, void** _cookie)
{
	Cookie* cookie = (Cookie*)malloc(sizeof(Cookie));
	if (cookie == NULL)
		return B_NO_MEMORY;
	Report report = { cookie->text, 0, 0 };
	cookie->text[0] = '\0';
	// whether the CPU manages the access flag (1) and the dirty state (2)
	uint64 mmfr1;
	asm volatile("mrs %0, id_aa64mmfr1_el1" : "=r"(mmfr1));
	report.Print("CPU %" B_PRId32 ": ID_AA64MMFR1_EL1 %#" B_PRIx64
		", HAFDBS %" B_PRIu64 "\n", smp_get_current_cpu(), mmfr1, mmfr1 & 0xf);
	if (strstr(name, "hardware") != NULL)
		run_hardware(report);
	else
		run_synthetic(report);
	report.Print("%s: %" B_PRId32 " failure(s)\n",
		report.failures == 0 ? "PASSED" : "FAILED", report.failures);
	cookie->length = report.length;
	*_cookie = cookie;
	return B_OK;
}


static status_t
device_close(void* cookie)
{
	return B_OK;
}


static status_t
device_free(void* cookie)
{
	free(cookie);
	return B_OK;
}


static status_t
device_read(void* _cookie, off_t position, void* buffer, size_t* _length)
{
	Cookie* cookie = (Cookie*)_cookie;
	if (position < 0 || (size_t)position >= cookie->length) {
		*_length = 0;
		return B_OK;
	}
	size_t length = min_c(*_length, cookie->length - (size_t)position);
	if (user_memcpy(buffer, cookie->text + position, length) != B_OK)
		return B_BAD_ADDRESS;
	*_length = length;
	return B_OK;
}


static status_t
device_write(void* cookie, off_t position, const void* data, size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static status_t
device_control(void* cookie, uint32 op, void* arg, size_t length)
{
	return B_DEV_INVALID_IOCTL;
}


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
	return sDeviceNames;
}


device_hooks*
find_device(const char* name)
{
	static device_hooks hooks = {
		device_open,
		device_close,
		device_free,
		device_control,
		device_read,
		device_write,
	};
	return &hooks;
}
