/* Copyright 2019, Adrien Destugues, pulkomandy@pulkomandy.tk.
 * Distributed under the terms of the MIT License.
 */


#include <arch/platform.h>
#include <boot/kernel_args.h>
#include <Htif.h>
#include <Plic.h>
#include <Clint.h>
#include <platform/sbi/sbi_syscalls.h>

#include <debug.h>
#include <arch/debug_console.h>
#include <KernelExport.h>
#include <kernel.h>
#include <OS.h>
#include <vm/vm.h>


uint32 gPlatform;

void* gFDT = NULL;

HtifRegs  *volatile gHtifRegs  = (HtifRegs *volatile)0;
PlicRegs  *volatile gPlicRegs;
ClintRegs *volatile gClintRegs;


status_t
arch_platform_init(struct kernel_args *args)
{
	gPlatform = args->arch_args.machine_platform;

	debug_early_boot_message("machine_platform: ");
	switch (gPlatform) {
		case kPlatformMNative:
			debug_early_boot_message("Native mmode hooks\n");
			break;
		case kPlatformSbi:
			debug_early_boot_message("SBI\n");
			break;
		default:
			debug_early_boot_message("?\n");
			break;
	}

	gFDT = args->arch_args.fdt;

	gHtifRegs  = (HtifRegs *volatile)args->arch_args.htif.start;
	gPlicRegs  = (PlicRegs *volatile)args->arch_args.plic.start;
	gClintRegs = (ClintRegs *volatile)args->arch_args.clint.start;

	return B_OK;
}


status_t
arch_platform_init_post_vm(struct kernel_args *kernelArgs)
{
	if (gPlatform == kPlatformSbi) {
		sbiret res;
		res = sbi_get_spec_version();
		dprintf("SBI spec version: %#lx\n", res.value);
		res = sbi_get_impl_id();
		dprintf("SBI implementation ID: %#lx\n", res.value);
		res = sbi_get_impl_version();
		dprintf("SBI implementation version: %#lx\n", res.value);
		res = sbi_get_mvendorid();
		dprintf("SBI vendor ID: %#lx\n", res.value);
		res = sbi_get_marchid();
		dprintf("SBI arch ID: %#lx\n", res.value);
	}
	return B_OK;
}


// #pragma mark - frame buffer flusher for non-coherent displays
// (from Beacon-OS, without its JH7110 display diagnostics)

// SiFive composable cache (L2) controller: writing a physical address to
// FLUSH64 writes back and invalidates the 64-byte line holding it.
static const size_t kCcacheFlush64 = 0x200;
static const size_t kCcacheLineSize = 64;
static const bigtime_t kFrameBufferFlushInterval = 50000;	// 20 Hz

static volatile uint64* sCcacheFlush64 = NULL;
static phys_addr_t sFlushFrameBuffer = 0;
static size_t sFlushFrameBufferSize = 0;


static status_t
frame_buffer_flusher(void*)
{
	while (true) {
		phys_addr_t end = sFlushFrameBuffer + sFlushFrameBufferSize;
		for (phys_addr_t line = sFlushFrameBuffer; line < end;
				line += kCcacheLineSize) {
			*sCcacheFlush64 = line;
		}
		__sync_synchronize();
		snooze(kFrameBufferFlushInterval);
	}
	return B_OK;
}


static void
start_frame_buffer_flusher(kernel_args* args)
{
	// The loader sets ccache only on SoCs whose display engine does not see
	// the CPU caches (StarFive JH7110).
	if (args->arch_args.ccache.size == 0 || !args->frame_buffer.enabled)
		return;

	// The loader hands over the uncached DDR alias (0x4_4000_0000 and up)
	// on the JH7110; writes there reach the display without a flush.
	if (args->frame_buffer.physical_buffer.start >= 0x400000000ULL) {
		dprintf("ccache: frame buffer is uncached, no flusher needed\n");
		return;
	}

	void* regs;
	area_id area = map_physical_memory("ccache regs",
		args->arch_args.ccache.start, B_PAGE_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &regs);
	if (area < 0) {
		dprintf("ccache: mapping registers failed: %s\n", strerror(area));
		return;
	}
	sCcacheFlush64 = (volatile uint64*)((addr_t)regs + kCcacheFlush64);
	sFlushFrameBuffer = ROUNDDOWN(
		(phys_addr_t)args->frame_buffer.physical_buffer.start, kCcacheLineSize);
	sFlushFrameBufferSize = ROUNDUP(args->frame_buffer.physical_buffer.size,
		kCcacheLineSize);

	thread_id thread = spawn_kernel_thread(frame_buffer_flusher,
		"frame buffer flusher", B_DISPLAY_PRIORITY, NULL);
	if (thread < 0)
		return;
	resume_thread(thread);
	dprintf("ccache: flushing frame buffer %#" B_PRIxPHYSADDR " (%#" B_PRIxSIZE
		" bytes) every %" B_PRIdBIGTIME " us\n", sFlushFrameBuffer,
		sFlushFrameBufferSize, kFrameBufferFlushInterval);
}


// #pragma mark - enter KDL from the serial console (from Beacon-OS)

// Boards without a keyboard (or a keyboard without SysRq) can't use the
// Alt+SysRq+D emergency key, so watch the serial console instead: sending
// Ctrl+] (0x1d) drops into the kernel debugger.
static const char kSerialDebuggerKey = 0x1d;


static status_t
serial_debugger_key_watcher(void*)
{
	while (true) {
		int c = arch_debug_serial_try_getchar();
		if (c == kSerialDebuggerKey)
			kernel_debugger("Ctrl+] on the serial console");
		snooze(100000);
	}
	return B_OK;
}


static void
start_serial_debugger_key_watcher()
{
	thread_id thread = spawn_kernel_thread(serial_debugger_key_watcher,
		"serial KDL key", B_LOW_PRIORITY, NULL);
	if (thread >= 0) {
		resume_thread(thread);
		dprintf("serial console: send Ctrl+] to enter the kernel debugger\n");
	}
}


status_t
arch_platform_init_post_thread(struct kernel_args *kernelArgs)
{
	start_frame_buffer_flusher(kernelArgs);
	start_serial_debugger_key_watcher();
	return B_OK;
}
