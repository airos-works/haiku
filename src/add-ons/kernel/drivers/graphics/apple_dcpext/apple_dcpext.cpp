/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The M1's second display coprocessor (DCPEXT): the one behind the USB-C
	ports' DisplayPort alternate mode. Nothing starts it at boot unless a
	display is there; iBoot only loads its firmware and builds its DART's
	table. This driver brings it as far as the firmware's handshake:

	1. Apple's device tree (the ADT, apple_adt.h) says where iBoot put the
	   firmware ("segment-ranges" of /arm-io/dcpext/iop-dcpext-nub) and the
	   table it built for the coprocessor's DART ("l2-tt-0" of
	   /arm-io/dart-dcpext); the table has to map the firmware's data where
	   the coprocessor expects it (checked, nothing is written there).
	2. Its power domains on, the DART set up with that table (InstallTable(),
	   unless it translates already), a window of it for the buffers RTKit
	   asks for.
	3. RTKit: the coprocessor's CPU started, hello, the list of endpoints,
	   its power state "on" and the main CPU's; the firmware's log goes to
	   the syslog. Then it is left as it was found: quiesced if its CPU ran
	   (iBoot starts it on the M1 iMac, display or not, as it does the
	   built-in one's), else put to sleep, its CPU stopped and its power
	   domain off again.

	With "crossbar_test true" it also tries the display crossbar of the
	back-left port (mux@50304c000, "apple,t8103-display-crossbar"), which
	connects a display pipe (dispext0) to the port's DisplayPort PHY: it
	selects dispext0 for the PHY, reads the registers back, and sets the
	crossbar to "disconnected" again. The register sequence is that of
	Linux' drivers/mux/apple-display-crossbar.c, used under the MIT option
	of its "GPL-2.0-only OR MIT" licence (Copyright The Asahi Linux
	Contributors).

	What comes after (the display's endpoints: DPTX port, AV, IOMFB; the
	crossbar; link training with a display) is in docs/apple-silicon/
	DP-ALT.md. Off unless /boot/home/config/settings/kernel/drivers/
	apple_dcpext says "enable true". /dev/misc/apple_dcpext reads what
	happened.
*/


#include <new>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <Drivers.h>
#include <KernelExport.h>
#include <driver_settings.h>
#include <kernel.h>
#include <lock.h>
#include <util/AutoLock.h>

extern "C" {
#include <libfdt.h>
}

#include "apple_adt.h"
#include "apple_dart.h"
#include "apple_rtkit.h"
#include "apple_soc.h"


#define TRACE_ALWAYS(x...)	dprintf("apple_dcpext: " x)

#define SETTINGS_NAME		"apple_dcpext"
#define DEVICE_NAME			"misc/apple_dcpext"

// windows of device addresses for RTKit's buffers: above what iBoot mapped
// (the firmware's data and heap, below 0x1300000), below the 0xfc000000 the
// DART translates. A window stays taken in iBoot's table once used (its
// tables stay too: the coprocessor may still use them), so a second run in
// the same boot takes the next.
static const uint64 kBufferWindows[] = {
	0x80000000ULL, 0xa0000000ULL, 0xc0000000ULL, 0xe0000000ULL };
#define BUFFER_WINDOW_SIZE	0x10000000ULL

#define LOG_SIZE			8192

extern void* gFDT;

int32 api_version = B_CUR_DRIVER_API_VERSION;

static const char* sDeviceNames[] = { DEVICE_NAME, NULL };
static char sLog[LOG_SIZE];
static size_t sLogLength;
static mutex sLock = MUTEX_INITIALIZER("apple_dcpext");
static thread_id sThread = -1;


static void
note(const char* format, ...)
{
	char line[512];
	va_list args;
	va_start(args, format);
	vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	TRACE_ALWAYS("%s", line);
	MutexLocker locker(sLock);
	size_t length = strlen(line);
	if (sLogLength + length < sizeof(sLog)) {
		memcpy(sLog + sLogLength, line, length);
		sLogLength += length;
	}
}


//	#pragma mark - the coprocessor's buffers


class DcpExtMemory : public AppleRTKitMemory {
public:
	DcpExtMemory(AppleDart& dart) : fDart(dart) {}

	virtual status_t Map(phys_addr_t address, size_t size,
		uint64* _deviceAddress)
	{
		size = ROUNDUP(size, APPLE_DART_PAGE_SIZE);
		return fDart.Map(0, address, size, _deviceAddress);
	}

	virtual void Unmap(phys_addr_t address, size_t size)
	{
		// RTKit gives its buffers back at Sleep(): the window goes with
		// the driver, nothing else uses it
	}

	virtual status_t Lookup(uint64 deviceAddress, size_t size,
		phys_addr_t* _address)
	{
		// the firmware's own buffers carry its window's high bits
		// ("truncate-dvas"): the DART sees the low 32
		return fDart.Translate(0, deviceAddress & 0xffffffffULL, _address);
	}

private:
	AppleDart&	fDart;
};


//	#pragma mark - finding things


static int
find_node()
{
	if (gFDT == NULL)
		return -1;
	// "disabled" in the tree: m1n1 enables it only where it reserved the
	// firmware, which it does not for the M1
	return fdt_node_offset_by_compatible(gFDT, -1, "apple,t8103-dcpext");
}


/*!	The ADT m1n1 left in memory: the /reserved-memory node labelled "adt".
*/
static status_t
find_adt(phys_addr_t* _address, size_t* _size)
{
	int reserved = fdt_path_offset(gFDT, "/reserved-memory");
	if (reserved < 0)
		return B_ENTRY_NOT_FOUND;
	int node;
	fdt_for_each_subnode(node, gFDT, reserved) {
		const char* label = (const char*)fdt_getprop(gFDT, node, "label",
			NULL);
		if (label == NULL || strcmp(label, "adt") != 0)
			continue;
		if (apple_fdt_node_reg(node, 0, _address, _size))
			return B_OK;
	}
	return B_ENTRY_NOT_FOUND;
}


static uint64
read_entry(phys_addr_t table, uint32 index)
{
	void* mapped;
	area_id area = map_physical_memory("apple_dcpext table", table,
		APPLE_DART_PAGE_SIZE, B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA,
		&mapped);
	if (area < 0)
		return 0;
	uint64 entry = ((volatile uint64*)mapped)[index];
	delete_area(area);
	return entry;
}


//	#pragma mark - bring-up


//	#pragma mark - the display crossbar


#define XBAR_FIFO_WR_DPTX_CLK_EN	0x000
#define XBAR_FIFO_WR_N_CLK_EN		0x004
#define XBAR_FIFO_WR_UNK_EN			0x008
#define XBAR_FIFO_RD_PCLK1_EN		0x020
#define XBAR_FIFO_RD_N_CLK_EN		0x028
#define XBAR_FIFO_RD_UNK_EN			0x02c
#define XBAR_OUT_PCLK1_EN			0x040
#define XBAR_OUT_N_CLK_EN			0x048
#define XBAR_OUT_UNK_EN				0x04c
#define XBAR_DISPEXT_EN				0x050
#define XBAR_MUX_CTRL				0x060
#define  XBAR_MUX_DPPHY_SELECT0		(0xfu << 20)
#define  XBAR_MUX_DPPHY_SELECT1		(0xfu << 8)
#define XBAR_ATC_EN					0x070
#define  XBAR_ATC_DPPHY				(1u << 8)
#define XBAR_FIFO_WR_DPTX_CLK_EN_STAT	0x800
#define XBAR_FIFO_RD_PCLK1_EN_STAT	0x820
#define XBAR_OUT_PCLK1_EN_STAT		0x840


struct Crossbar {
	volatile uint32*	regs;

	uint32 Read(uint32 offset) { return regs[offset / 4]; }
	void Write(uint32 offset, uint32 value) { regs[offset / 4] = value; }
	void Set(uint32 offset, uint32 bits) { Write(offset, Read(offset) | bits); }
	void Clear(uint32 offset, uint32 bits)
		{ Write(offset, Read(offset) & ~bits); }

	void Dump(const char* when)
	{
		note("crossbar %s: mux %#" B_PRIx32 ", atc %#" B_PRIx32 ", dispext %#"
			B_PRIx32 "; fifo wr dptx %#" B_PRIx32 "/n %#" B_PRIx32 "/unk %#"
			B_PRIx32 ", rd pclk1 %#" B_PRIx32 "/n %#" B_PRIx32 "/unk %#" B_PRIx32
			"; out pclk1 %#" B_PRIx32 "/n %#" B_PRIx32 "/unk %#" B_PRIx32
			"; status wr dptx %#" B_PRIx32 ", rd pclk1 %#" B_PRIx32
			", out pclk1 %#" B_PRIx32 "\n", when, Read(XBAR_MUX_CTRL),
			Read(XBAR_ATC_EN), Read(XBAR_DISPEXT_EN),
			Read(XBAR_FIFO_WR_DPTX_CLK_EN), Read(XBAR_FIFO_WR_N_CLK_EN),
			Read(XBAR_FIFO_WR_UNK_EN), Read(XBAR_FIFO_RD_PCLK1_EN),
			Read(XBAR_FIFO_RD_N_CLK_EN), Read(XBAR_FIFO_RD_UNK_EN),
			Read(XBAR_OUT_PCLK1_EN), Read(XBAR_OUT_N_CLK_EN),
			Read(XBAR_OUT_UNK_EN), Read(XBAR_FIFO_WR_DPTX_CLK_EN_STAT),
			Read(XBAR_FIFO_RD_PCLK1_EN_STAT), Read(XBAR_OUT_PCLK1_EN_STAT));
	}

	//!	dispext \a state (0: dispext0) to the port's DP PHY, or off (-1)
	void SelectForPhy(int state, int previous)
	{
		const uint32 atc = XBAR_ATC_DPPHY;
		Set(XBAR_OUT_N_CLK_EN, atc);
		Clear(XBAR_OUT_UNK_EN, atc);
		Clear(XBAR_OUT_PCLK1_EN, atc);
		Clear(XBAR_ATC_EN, atc);
		if (previous >= 0) {
			uint32 bit = 1u << previous, bitEn = 1u << (2 * previous);
			Set(XBAR_FIFO_WR_N_CLK_EN, bit);
			Set(XBAR_FIFO_RD_N_CLK_EN, bit);
			Clear(XBAR_FIFO_WR_UNK_EN, bit);
			Clear(XBAR_FIFO_RD_UNK_EN, bitEn);
			Clear(XBAR_FIFO_WR_DPTX_CLK_EN, bit);
			Clear(XBAR_FIFO_RD_PCLK1_EN, bit);
			Clear(XBAR_DISPEXT_EN, bit);
		}
		uint32 select = state < 0 ? 0 : (uint32)state;
		Write(XBAR_MUX_CTRL, (Read(XBAR_MUX_CTRL)
			& ~(XBAR_MUX_DPPHY_SELECT0 | XBAR_MUX_DPPHY_SELECT1))
			| (select << 20) | (select << 8));
		if (state < 0)
			return;
		uint32 bit = 1u << state, bitEn = 1u << (2 * state);
		Clear(XBAR_FIFO_WR_N_CLK_EN, bit);
		Clear(XBAR_FIFO_RD_N_CLK_EN, bit);
		Clear(XBAR_OUT_N_CLK_EN, atc);
		Set(XBAR_FIFO_WR_UNK_EN, bit);
		Set(XBAR_FIFO_RD_UNK_EN, bitEn);
		Set(XBAR_OUT_UNK_EN, atc);
		Set(XBAR_FIFO_WR_DPTX_CLK_EN, bit);
		Set(XBAR_FIFO_RD_PCLK1_EN, bit);
		Set(XBAR_OUT_PCLK1_EN, atc);
		Set(XBAR_ATC_EN, atc);
		Set(XBAR_DISPEXT_EN, bit);
	}
};


/*!	The back-left port's crossbar: dispext0 to its DP PHY, read back, and
	disconnected again. Nothing else is touched (no display pipe runs).
*/
static status_t
crossbar_test()
{
	int node = apple_fdt_node_at("apple,t8103-display-crossbar",
		0x50304c000ULL);
	phys_addr_t base;
	size_t size;
	if (node < 0 || !apple_fdt_node_reg(node, 0, &base, &size)) {
		note("crossbar: not in the device tree\n");
		return B_ENTRY_NOT_FOUND;
	}
	status_t status = apple_pmgr_power_on(node, "apple_dcpext crossbar");
	if (status != B_OK) {
		note("crossbar: power: %s\n", strerror(status));
		return status;
	}
	void* mapped;
	area_id area = map_physical_memory("apple_dcpext crossbar", base, 0x1000,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		&mapped);
	if (area < 0)
		return area;
	Crossbar xbar = { (volatile uint32*)mapped };

	xbar.Dump("as found");
	xbar.SelectForPhy(0, -1);
	uint32 mux = xbar.Read(XBAR_MUX_CTRL);
	uint32 atc = xbar.Read(XBAR_ATC_EN);
	uint32 dispext = xbar.Read(XBAR_DISPEXT_EN);
	xbar.Dump("dispext0 to the DP PHY");
	bool selected = (mux & (XBAR_MUX_DPPHY_SELECT0 | XBAR_MUX_DPPHY_SELECT1))
			== 0
		&& (atc & XBAR_ATC_DPPHY) != 0 && (dispext & 1) != 0
		&& (xbar.Read(XBAR_FIFO_WR_DPTX_CLK_EN) & 1) != 0
		&& (xbar.Read(XBAR_OUT_PCLK1_EN) & XBAR_ATC_DPPHY) != 0;
	xbar.SelectForPhy(-1, 0);
	xbar.Dump("disconnected again");
	snooze(1000);
	xbar.Dump("1 ms later");
	bool released = (xbar.Read(XBAR_ATC_EN) & XBAR_ATC_DPPHY) == 0
		&& (xbar.Read(XBAR_DISPEXT_EN) & 1) == 0;
	note("crossbar %#" B_PRIxPHYSADDR ": selection %s, release %s\n", base,
		selected ? "read back as written" : "NOT as written",
		released ? "read back as written" : "NOT as written");
	delete_area(area);
	return selected && released ? B_OK : B_ERROR;
}


struct DcpExt {
	int				node;
	int				dart_node;
	uint32			stream;
	phys_addr_t		coprocessor;
	phys_addr_t		mailbox;
	phys_addr_t		table;
	adt_segment_range segments[4];
	uint32			segment_count;
	bool			trace;
	bool			crossbar;
};


static status_t
read_adt(DcpExt& ext)
{
	phys_addr_t address;
	size_t size;
	status_t status = find_adt(&address, &size);
	if (status != B_OK) {
		note("no ADT in the device tree (m1n1's \"adt\" region): %s\n",
			strerror(status));
		return status;
	}

	void* mapped;
	area_id area = map_physical_memory("apple_dcpext adt", address, size,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA, &mapped);
	if (area < 0)
		return area;

	AppleADT adt(mapped, size);
	status = B_BAD_DATA;
	if (!adt.IsValid())
		note("the ADT at %#" B_PRIxPHYSADDR " (%#zx bytes) does not parse\n",
			address, size);
	else {
		int32 nub = adt.FindNode("/arm-io/dcpext/iop-dcpext-nub");
		int32 dart = adt.FindNode("/arm-io/dart-dcpext");
		uint64 table = 0;
		ext.segment_count = 0;
		while (nub >= 0 && ext.segment_count < B_COUNT_OF(ext.segments)
			&& adt.GetSegmentRange(nub, ext.segment_count,
				&ext.segments[ext.segment_count])) {
			const adt_segment_range& range = ext.segments[ext.segment_count];
			note("firmware segment %" B_PRIu32 ": %#" B_PRIx64 ", at %#"
				B_PRIx64 " for the coprocessor, %#" B_PRIx32 " bytes, flags %"
				B_PRIu32 "\n", ext.segment_count, range.physical_address,
				range.remap, range.size, range.flags);
			ext.segment_count++;
		}
		if (nub < 0 || ext.segment_count < 2)
			note("no firmware of the external display coprocessor in the ADT\n");
		else if (dart < 0 || !adt.GetUInt64(dart, "l2-tt-0", &table)
			|| table == 0) {
			note("no DART table for it in the ADT\n");
		} else {
			ext.table = table;
			note("its DART's table, built by iBoot: %#" B_PRIx64 "\n", table);
			status = B_OK;
		}
	}
	delete_area(area);
	return status;
}


/*!	The table has to map the firmware's data segment (remapped to the
	coprocessor's window) at the low 32 bits of its window address, as it
	does for the built-in display's coprocessor. Read only.
*/
static status_t
check_table(DcpExt& ext)
{
	const adt_segment_range& data = ext.segments[1];
	uint64 device = data.remap & 0xffffffffULL;
	uint32 l1Index = (uint32)(device >> 25);
	uint32 l2Index = (uint32)((device >> 14) & 0x7ff);
	uint64 l1 = read_entry(ext.table, l1Index);
	if ((l1 & 1) == 0) {
		note("the table maps nothing at %#" B_PRIx64 "\n", device);
		return B_BAD_DATA;
	}
	phys_addr_t l2Table = l1 & ~(uint64)(APPLE_DART_PAGE_SIZE - 1)
		& 0xffffffffffULL;
	uint64 l2 = read_entry(l2Table, l2Index);
	phys_addr_t physical = l2 & ~(uint64)(APPLE_DART_PAGE_SIZE - 1)
		& 0xffffffffffULL;
	note("the table maps %#" B_PRIx64 " to %#" B_PRIxPHYSADDR " (entry %#"
		B_PRIx64 "): %s\n", device, physical, l2,
		physical == data.physical_address ? "the firmware's data, as expected"
			: "NOT the firmware's data");
	return physical == data.physical_address ? B_OK : B_BAD_DATA;
}


static status_t
read_fdt(DcpExt& ext)
{
	size_t size;
	if (!apple_fdt_node_reg(ext.node, 0, &ext.coprocessor, &size))
		return B_BAD_DATA;
	int length;
	const fdt32_t* mboxes = (const fdt32_t*)fdt_getprop(gFDT, ext.node,
		"mboxes", &length);
	int mailbox = mboxes == NULL ? -1
		: fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(mboxes[0]));
	if (mailbox < 0 || !apple_fdt_node_reg(mailbox, 0, &ext.mailbox, &size))
		return B_BAD_DATA;
	const fdt32_t* iommus = (const fdt32_t*)fdt_getprop(gFDT, ext.node,
		"iommus", &length);
	if (iommus == NULL || length < 8)
		return B_BAD_DATA;
	ext.dart_node = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(iommus[0]));
	ext.stream = fdt32_to_cpu(iommus[1]);
	if (ext.dart_node < 0)
		return B_BAD_DATA;
	note("coprocessor at %#" B_PRIxPHYSADDR ", mailbox %#" B_PRIxPHYSADDR
		", DART stream %" B_PRIu32 "\n", ext.coprocessor, ext.mailbox,
		ext.stream);
	return B_OK;
}


/*!	DART, RTKit, handshake, sleep. Everything it sets up is gone when it
	returns; the power domains are the caller's.
*/
static status_t
start_coprocessor(DcpExt& ext, bool* _wasRunning)
{
	// until it is known: as if it ran, so that its power stays as found
	*_wasRunning = true;
	AppleDart dart;
	status_t status = dart.Init(ext.dart_node, true);
	if (status == B_OK) {
		status = dart.InstallTable(ext.stream, ext.table);
		if (status == B_BUSY) {
			note("the DART translates already: its table kept\n");
			status = B_OK;
		}
	}
	if (status == B_OK) {
		status = B_BUSY;
		for (size_t i = 0; i < B_COUNT_OF(kBufferWindows) && status == B_BUSY;
				i++) {
			status = dart.AdoptStream(ext.stream, kBufferWindows[i],
				BUFFER_WINDOW_SIZE);
			if (status == B_OK) {
				note("buffers at %#" B_PRIx64 " of its DART\n",
					kBufferWindows[i]);
			}
		}
	}
	if (status != B_OK) {
		note("DART: %s\n", strerror(status));
		return status;
	}

	DcpExtMemory memory(dart);
	AppleRTKit rtkit("apple_dcpext");
	rtkit.SetTrace(ext.trace);
	status = rtkit.Init(ext.coprocessor, ext.mailbox, &memory);
	if (status != B_OK) {
		note("RTKit: %s\n", strerror(status));
		return status;
	}
	*_wasRunning = rtkit.IsRunning();
	note("the coprocessor's CPU %s\n", *_wasRunning
		? "runs already (iBoot started it)" : "is stopped: started here");

	bigtime_t start = system_time();
	status = rtkit.Boot();
	if (status != B_OK) {
		note("RTKit did not come up: %s%s\n", strerror(status),
			rtkit.HasCrashed() ? " (the firmware crashed: its report is in "
				"the syslog)" : "");
	} else {
		char endpoints[256];
		size_t length = 0;
		endpoints[0] = '\0';
		for (uint32 endpoint = 1; endpoint < 64; endpoint++) {
			if (rtkit.HasEndpoint(endpoint) && length < sizeof(endpoints) - 8) {
				length += snprintf(endpoints + length,
					sizeof(endpoints) - length, " %#" B_PRIx32, endpoint);
			}
		}
		note("handshake done in %" B_PRId64 " ms: firmware and main CPU "
			"\"on\"; endpoints%s\n", (system_time() - start) / 1000,
			endpoints);
		// what the firmware logs while it settles
		bigtime_t end = system_time() + 2000000;
		while (system_time() < end && rtkit.Poll() == B_OK)
			rtkit.WaitForMessage(100000);
		if (rtkit.HasCrashed())
			note("the firmware crashed after the handshake\n");
	}

	if (*_wasRunning) {
		// as the boot loader left it, as apple_dcp leaves the built-in one
		note("left running, quiesced: %s\n", strerror(rtkit.Quiesce()));
		return status;
	}
	status_t sleep = rtkit.Sleep();
	note("put to sleep, its CPU stopped: %s\n", strerror(sleep));
	return status;
}


static status_t
bring_up(DcpExt& ext)
{
	if (ext.crossbar)
		crossbar_test();

	status_t status = read_adt(ext);
	if (status == B_OK)
		status = check_table(ext);
	if (status == B_OK)
		status = read_fdt(ext);
	if (status != B_OK) {
		note("not started: %s\n", strerror(status));
		return status;
	}

	status = apple_pmgr_power_on(ext.node, "apple_dcpext");
	if (status != B_OK) {
		note("power domains: %s\n", strerror(status));
		return status;
	}

	bool wasRunning;
	status = start_coprocessor(ext, &wasRunning);

	// the DART and RTKit objects are gone: nothing touches its registers
	// any more
	if (!wasRunning) {
		apple_pmgr_power_off_index(ext.node, 0, "apple_dcpext");
		note("power domain off again\n");
	}
	return status;
}


static status_t
bring_up_thread(void* data)
{
	DcpExt* ext = (DcpExt*)data;
	bring_up(*ext);
	delete ext;
	return B_OK;
}


//	#pragma mark - device hooks


static status_t
dcpext_open(const char* name, uint32 flags, void** _cookie)
{
	*_cookie = NULL;
	return B_OK;
}


static status_t
dcpext_close(void* cookie)
{
	return B_OK;
}


static status_t
dcpext_free(void* cookie)
{
	return B_OK;
}


static status_t
dcpext_control(void* cookie, uint32 op, void* buffer, size_t length)
{
	return B_DEV_INVALID_IOCTL;
}


static status_t
dcpext_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	MutexLocker locker(sLock);
	if (position < 0 || (size_t)position >= sLogLength) {
		*_length = 0;
		return B_OK;
	}
	size_t length = min_c(*_length, sLogLength - (size_t)position);
	if (user_memcpy(buffer, sLog + position, length) != B_OK)
		return B_BAD_ADDRESS;
	*_length = length;
	return B_OK;
}


static status_t
dcpext_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	*_length = 0;
	return B_NOT_ALLOWED;
}


static device_hooks sDeviceHooks = {
	dcpext_open,
	dcpext_close,
	dcpext_free,
	dcpext_control,
	dcpext_read,
	dcpext_write,
};


//	#pragma mark - driver


status_t
init_hardware()
{
	if (find_node() < 0)
		return B_DEVICE_NOT_FOUND;
	void* settings = load_driver_settings(SETTINGS_NAME);
	bool enabled = get_driver_boolean_parameter(settings, "enable", false,
		true);
	unload_driver_settings(settings);
	return enabled ? B_OK : B_DEVICE_NOT_FOUND;
}


status_t
init_driver()
{
	int node = find_node();
	if (node < 0)
		return B_DEVICE_NOT_FOUND;

	void* settings = load_driver_settings(SETTINGS_NAME);
	bool enabled = get_driver_boolean_parameter(settings, "enable", false,
		true);
	DcpExt* ext = new(std::nothrow) DcpExt;
	if (ext == NULL) {
		unload_driver_settings(settings);
		return B_NO_MEMORY;
	}
	memset(ext, 0, sizeof(*ext));
	ext->node = node;
	ext->trace = get_driver_boolean_parameter(settings, "trace", false, true);
	ext->crossbar = get_driver_boolean_parameter(settings, "crossbar_test",
		false, true);
	unload_driver_settings(settings);
	if (!enabled) {
		delete ext;
		return B_DEVICE_NOT_FOUND;
	}

	sLogLength = 0;
	sThread = spawn_kernel_thread(&bring_up_thread, "apple_dcpext",
		B_NORMAL_PRIORITY, ext);
	if (sThread < 0) {
		delete ext;
		return sThread;
	}
	resume_thread(sThread);
	return B_OK;
}


void
uninit_driver()
{
	if (sThread >= 0) {
		status_t result;
		wait_for_thread(sThread, &result);
		sThread = -1;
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
