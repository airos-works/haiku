/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*	The PCIe host bridge of Apple Silicon Macs (M1 family: "apple,pcie").
	Behind it sit the devices soldered to the board: Wi-Fi and Bluetooth, the
	Ethernet controller, on some machines an USB controller.

	The register layout and the order in which a port is brought up follow
	OpenBSD's aplpcie(4) and m1n1 (src/pcie.c).

	What the boot loaders leave behind: m1n1 has switched the controller on,
	applied its tunables, set up the PHY and taken every port out of reset.
	The links are not trained, and nobody has given the root ports bus
	numbers or windows; the PCI bus manager expects firmware to have done
	that. So this driver

	- gives each port its reference clock, releases PERST# and starts link
	  training (unless the link is up already),
	- sets the bus numbers and the windows of the root ports, a fixed share
	  of the bridge's "ranges" for each,
	- answers configuration requests for what cannot be there by itself (a
	  port without a link does not answer at all),
	- hands out the bridge's 32 MSIs. They are inputs of the interrupt
	  controller of their own ("msi-ranges"), so there is nothing to
	  demultiplex: MSI n is one vector.

	The devices' DMA goes through an IOMMU (a DART per port) that cannot be
	bypassed (apple_dart.h). Once the bus manager has found the devices, each
	function is entered in its port's table of requesters with its stream
	("iommu-map"), and the stream gets an empty address space. Drivers have
	their memory mapped through the PCI bus manager's DMA module
	(bus/PCIDma.h), for which this driver is the provider. */


#include <stdio.h>
#include <string.h>

#include <new>

#include <KernelExport.h>
#include <bus/PCI.h>
#include <bus/PCIDma.h>
#include <device_manager.h>

#include <AutoDeleterDrivers.h>
#include <arch/generic/msi.h>
#include <lock.h>
#include <util/AutoLock.h>

extern "C" {
#include <libfdt.h>
}

#include "apple_dart.h"
#include "apple_soc.h"


#define INFO(x...)	dprintf("apple_pcie: " x)
#define ERROR(x...)	dprintf("apple_pcie: " x)

// The module loader resolves the prefix to the installed add-on after mount.
#define APPLE_PCIE_DRIVER_MODULE_NAME "busses/pci/apple_pcie/driver_v1"
#define APPLE_PCIE_DMA_MODULE_NAME "busses/pci/apple_pcie/dma_v1"


extern void* gFDT;


// PHY lane registers, per port, in the "rc" block
#define RC_PHY_BASE(port)			(0x84000 + (port) * 0x4000)
#define PHY_LANE_CONF				0x0000
#define  PHY_LANE_CONF_REFCLK0REQ	(1 << 0)
#define  PHY_LANE_CONF_REFCLK1REQ	(1 << 1)
#define  PHY_LANE_CONF_REFCLK0ACK	(1 << 2)
#define  PHY_LANE_CONF_REFCLK1ACK	(1 << 3)
#define  PHY_LANE_CONF_REFCLK0EN	(1 << 9)
#define  PHY_LANE_CONF_REFCLK1EN	(1 << 10)
#define PHY_LANE_CTRL				0x0004
#define  PHY_LANE_CTRL_CFGACC		(1 << 15)

// port registers
#define PORT_LTSSM_CTRL				0x0080
#define  PORT_LTSSM_CTRL_START		(1 << 0)
#define PORT_MSI_CTRL				0x0124
#define  PORT_MSI_CTRL_ENABLE		(1 << 0)
#define  PORT_MSI_CTRL_32			(5 << 4)
#define PORT_MSI_REMAP				0x0128
#define PORT_MSI_DOORBELL			0x0168
#define PORT_LINK_STAT				0x0208
#define  PORT_LINK_STAT_UP			(1 << 0)
#define PORT_APPCLK					0x0800
#define  PORT_APPCLK_EN				(1 << 0)
#define  PORT_APPCLK_CGDIS			(1 << 8)
#define PORT_STAT					0x0804
#define  PORT_STAT_READY			(1 << 0)
#define PORT_REFCLK					0x0810
#define  PORT_REFCLK_EN				(1 << 0)
#define  PORT_REFCLK_CGDIS			(1 << 8)
#define PORT_PERST					0x0814
#define  PORT_PERST_DIS				(1 << 0)
#define PORT_RID2SID(index)			(0x0828 + (index) * 4)
#define  PORT_RID2SID_VALID			(1u << 31)
#define  PORT_RID2SID_SID_SHIFT		16
#define  PORT_RID2SID_RID_MASK		0x0000ffff
#define PORT_RID2SID_COUNT			64
#define PORT_REGISTER_SIZE			0x4000

// The address a device writes its MSI to. The port compares, nothing is
// stored there; any address no device can use for DMA does. It is the last
// 16 KiB page of the 32 bit space, which the IOMMU never hands out.
#define MSI_DOORBELL				0xfffff000u
#define MSI_MAX_COUNT				32

// first vector of the interrupt controller's inputs (arch_int_apple_aic.cpp)
#define AIC_FIRST_VECTOR			32

#define MAX_PORTS					4
#define MAX_RANGES					4
#define MAX_IOMMUS					4


device_manager_info* gDeviceManager;
pci_module_info* gPCI;


class ApplePCIeController : public MSIInterface {
public:
								ApplePCIeController();
	virtual						~ApplePCIeController();

	static	float				SupportsDevice(device_node* parent);
	static	status_t			RegisterDevice(device_node* parent);
	static	status_t			InitDriver(device_node* node,
									ApplePCIeController*& _driver);

			status_t			ReadConfig(uint8 bus, uint8 device,
									uint8 function, uint16 offset, uint8 size,
									uint32& value);
			status_t			WriteConfig(uint8 bus, uint8 device,
									uint8 function, uint16 offset, uint8 size,
									uint32 value);
			status_t			GetRange(uint32 index,
									pci_resource_range* range);
			status_t			Finalize();

			status_t			GetDmaInfo(uint8 bus, uint8 device,
									uint8 function, pci_dma_info* info);
			status_t			MapDma(uint8 bus, uint8 device, uint8 function,
									phys_addr_t physicalAddress, size_t size,
									uint64* _deviceAddress);
			status_t			UnmapDma(uint8 bus, uint8 device,
									uint8 function, uint64 deviceAddress,
									size_t size);

	// MSIInterface
	virtual	status_t			AllocateVectors(uint32 count,
									uint32& startVector, uint64& address,
									uint32& data);
	virtual	void				FreeVectors(uint32 count, uint32 startVector);

private:
	struct Port {
		bool					present;
		bool					linkUp;
		int						node;
		area_id					area;
		volatile uint32*		registers;
		volatile uint32*		phy;
		uint8					secondaryBus;
		uint8					subordinateBus;
	};

	// an entry of "iommu-map": requesters and the streams of a DART they are
	struct Iommu {
		uint32					firstRequester;
		uint32					count;
		uint32					firstStream;
		int						node;
		AppleDart*				dart;
	};

	static	int					_FindNode(device_node* parent);
			status_t			_Init();
			area_id				_MapReg(const char* name, const char* areaName,
									size_t maxSize, void** _address,
									phys_addr_t* _base, size_t* _size);
			status_t			_ParseRanges();
			void				_InitPort(int node);
			void				_InitIommus();
			bool				_FindStream(uint8 bus, uint8 device,
									uint8 function, AppleDart*& _dart,
									uint32& _stream);
			status_t			_MapRequester(Port& port, uint32 index,
									uint16 requester, uint32 stream);
			void				_SetupBridge(uint32 index);
			volatile uint8*		_ConfigAddress(uint8 bus, uint8 device,
									uint8 function, uint16 offset);
			Port*				_PortForBus(uint8 bus);

	static	bool				_Wait(volatile uint32* reg, uint32 mask,
									uint32 value, bigtime_t timeout);

private:
			device_node*		fNode;
			int					fFdtNode;

			area_id				fConfigArea;
			volatile uint8*		fConfig;
			uint8				fBusCount;
			area_id				fRcArea;
			volatile uint8*		fRc;
			size_t				fRcSize;

			Port				fPorts[MAX_PORTS];
			pci_resource_range	fRanges[MAX_RANGES];
			uint32				fRangeCount;

			Iommu				fIommus[MAX_IOMMUS];
			uint32				fIommuCount;
			uint32				fIommuMask;

			spinlock			fMsiLock;
			uint32				fMsiFirstVector;
			uint32				fMsiCount;
			uint32				fMsiUsed;
};


static bool
fdt_has_compatible(int node, const char* compatible)
{
	return gFDT != NULL
		&& fdt_node_check_compatible(gFDT, node, compatible) == 0;
}


static bool
fdt_node_enabled(int node)
{
	const char* status = (const char*)fdt_getprop(gFDT, node, "status", NULL);
	return status == NULL || strcmp(status, "okay") == 0
		|| strcmp(status, "ok") == 0;
}


ApplePCIeController::ApplePCIeController()
	:
	fNode(NULL),
	fFdtNode(-1),
	fConfigArea(-1),
	fConfig(NULL),
	fBusCount(0),
	fRcArea(-1),
	fRc(NULL),
	fRcSize(0),
	fRangeCount(0),
	fIommuCount(0),
	fIommuMask(0xffff),
	fMsiFirstVector(0),
	fMsiCount(0),
	fMsiUsed(0)
{
	B_INITIALIZE_SPINLOCK(&fMsiLock);
	memset(fPorts, 0, sizeof(fPorts));
	for (int i = 0; i < MAX_PORTS; i++)
		fPorts[i].area = -1;
}


ApplePCIeController::~ApplePCIeController()
{
	for (int i = 0; i < MAX_PORTS; i++) {
		if (fPorts[i].area >= 0)
			delete_area(fPorts[i].area);
	}
	if (fRcArea >= 0)
		delete_area(fRcArea);
	if (fConfigArea >= 0)
		delete_area(fConfigArea);
}


/*!	The node in the kernel's device tree of the bridge that \a parent (a node
	of the FDT bus) stands for, or a negative value if it is no such bridge.
*/
int
ApplePCIeController::_FindNode(device_node* parent)
{
	const char* bus;
	if (gDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK
		|| strcmp(bus, "fdt") != 0) {
		return -1;
	}
	// "apple,pcie" is the second string of "compatible"; the node's attribute
	// holds the first. The port registers of the t602x generation differ.
	const char* compatible;
	if (gDeviceManager->get_attr_string(parent, "fdt/compatible", &compatible,
			false) != B_OK
		|| strncmp(compatible, "apple,", 6) != 0
		|| strstr(compatible, "-pcie") == NULL
		|| strcmp(compatible, "apple,t6020-pcie") == 0) {
		return -1;
	}
	uint32 nodeOffset;
	if (gDeviceManager->get_attr_uint32(parent, "fdt/node", &nodeOffset, false)
			!= B_OK
		|| !fdt_has_compatible((int)nodeOffset, "apple,pcie")
		|| fdt_has_compatible((int)nodeOffset, "apple,t6020-pcie")
		|| !fdt_node_enabled((int)nodeOffset)) {
		return -1;
	}
	return (int)nodeOffset;
}


float
ApplePCIeController::SupportsDevice(device_node* parent)
{
	return _FindNode(parent) >= 0 ? 1.0f : 0.0f;
}


status_t
ApplePCIeController::RegisterDevice(device_node* parent)
{
	int node = _FindNode(parent);
	if (node < 0)
		return B_BAD_VALUE;

	// The PCI bus manager asks for an interrupt controller's address before
	// it allocates MSIs for a device; here the bridge is that controller.
	phys_addr_t base = 0;
	size_t size;
	apple_fdt_node_reg(node, 0, &base, &size);

	device_attr attrs[] = {
		{B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{.string = "Apple PCIe Host Bridge"}},
		{B_DEVICE_FIXED_CHILD, B_STRING_TYPE,
			{.string = "bus_managers/pci/root/driver_v1"}},
		{B_PCI_MSI_CONTROLLER_ADDRESS, B_UINT64_TYPE, {.ui64 = base}},
		{B_PCI_MSI_REQUESTER_BASE, B_UINT32_TYPE, {.ui32 = 0}},
		{B_PCI_MSI_REQUESTER_COUNT, B_UINT32_TYPE, {.ui32 = 0x10000}},
		// the devices' DMA is translated: the bridge maps memory for them
		{B_PCI_DMA_CONTROLLER_MODULE, B_STRING_TYPE,
			{.string = APPLE_PCIE_DMA_MODULE_NAME}},
		{}
	};

	return gDeviceManager->register_node(parent,
		APPLE_PCIE_DRIVER_MODULE_NAME, attrs, NULL, NULL);
}


status_t
ApplePCIeController::InitDriver(device_node* node,
	ApplePCIeController*& _driver)
{
	ApplePCIeController* driver = new(std::nothrow) ApplePCIeController();
	if (driver == NULL)
		return B_NO_MEMORY;

	driver->fNode = node;
	status_t status = driver->_Init();
	if (status != B_OK) {
		ERROR("init failed: %s\n", strerror(status));
		delete driver;
		return status;
	}

	_driver = driver;
	return B_OK;
}


/*!	Maps the "reg" entry that "reg-names" calls \a name, at most \a maxSize
	bytes of it.
*/
area_id
ApplePCIeController::_MapReg(const char* name, const char* areaName,
	size_t maxSize, void** _address, phys_addr_t* _base, size_t* _size)
{
	int index = fdt_stringlist_search(gFDT, fFdtNode, "reg-names", name);
	phys_addr_t base;
	size_t size;
	if (index < 0 || !apple_fdt_node_reg(fFdtNode, index, &base, &size))
		return B_NAME_NOT_FOUND;
	if (size > maxSize)
		size = maxSize;
	area_id area = map_physical_memory(areaName, base, size,
		B_ANY_KERNEL_ADDRESS, B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		_address);
	if (area < 0)
		return area;
	if (_base != NULL)
		*_base = base;
	if (_size != NULL)
		*_size = size;
	return area;
}


bool
ApplePCIeController::_Wait(volatile uint32* reg, uint32 mask, uint32 value,
	bigtime_t timeout)
{
	bigtime_t deadline = system_time() + timeout;
	while ((*reg & mask) != value) {
		if (system_time() > deadline)
			return (*reg & mask) == value;
		snooze(100);
	}
	return true;
}


status_t
ApplePCIeController::_Init()
{
	DeviceNodePutter<&gDeviceManager> parent(
		gDeviceManager->get_parent_node(fNode));
	fFdtNode = _FindNode(parent.Get());
	if (fFdtNode < 0)
		return B_BAD_VALUE;

	// the buses this bridge has: one megabyte of configuration space each
	int length;
	const fdt32_t* busRange = (const fdt32_t*)fdt_getprop(gFDT, fFdtNode,
		"bus-range", &length);
	uint32 lastBus = 3;
	if (busRange != NULL && length == 8) {
		if (fdt32_to_cpu(busRange[0]) != 0)
			return B_BAD_DATA;
		lastBus = fdt32_to_cpu(busRange[1]);
	}
	if (lastBus > 31)
		lastBus = 31;
	fBusCount = lastBus + 1;

	phys_addr_t configBase;
	fConfigArea = _MapReg("config", "apple pcie config",
		(size_t)fBusCount << 20, (void**)&fConfig, &configBase, NULL);
	if (fConfigArea < 0)
		return fConfigArea;
	phys_addr_t rcBase;
	fRcArea = _MapReg("rc", "apple pcie rc", 0x100000, (void**)&fRc, &rcBase,
		&fRcSize);
	if (fRcArea < 0)
		return fRcArea;

	for (int port = 0; port < MAX_PORTS; port++) {
		char name[16];
		snprintf(name, sizeof(name), "port%d", port);
		size_t size;
		void* registers;
		area_id area = _MapReg(name, "apple pcie port", PORT_REGISTER_SIZE,
			&registers, NULL, &size);
		if (area < 0)
			continue;
		if (size < PORT_REGISTER_SIZE
			|| (size_t)RC_PHY_BASE(port) + 0x4000 > fRcSize) {
			delete_area(area);
			continue;
		}
		fPorts[port].area = area;
		fPorts[port].registers = (volatile uint32*)registers;
		fPorts[port].phy = (volatile uint32*)(fRc + RC_PHY_BASE(port));
	}

	status_t status = apple_pmgr_power_on(fFdtNode, "pcie");
	if (status != B_OK)
		return status;
	// the CLKREQ# pins
	status = apple_pinctrl_select(fFdtNode, "pcie");
	if (status != B_OK)
		ERROR("pin configuration: %s\n", strerror(status));

	// "msi-ranges": the interrupt controller's phandle, an interrupt of it
	// (three or four cells: type, [die,] number, flags), the count
	const fdt32_t* msiRanges = (const fdt32_t*)fdt_getprop(gFDT, fFdtNode,
		"msi-ranges", &length);
	if (msiRanges != NULL && (length == 20 || length == 24)) {
		int cells = length / 4;
		fMsiFirstVector = AIC_FIRST_VECTOR
			+ fdt32_to_cpu(msiRanges[cells - 3]);
		fMsiCount = fdt32_to_cpu(msiRanges[cells - 1]);
		if (fMsiCount > MSI_MAX_COUNT)
			fMsiCount = MSI_MAX_COUNT;
	} else
		ERROR("no usable \"msi-ranges\": no MSIs\n");

	status = _ParseRanges();
	if (status != B_OK)
		return status;

	INFO("config %#" B_PRIxPHYSADDR " (%u buses), rc %#" B_PRIxPHYSADDR
		", MSI vectors %" B_PRIu32 " to %" B_PRIu32 ", doorbell %#x\n",
		configBase, fBusCount, rcBase, fMsiFirstVector,
		fMsiFirstVector + fMsiCount - 1, MSI_DOORBELL);

	int child;
	fdt_for_each_subnode(child, gFDT, fFdtNode)
		_InitPort(child);

	// A device has to be left alone for 100 ms after its link came up.
	snooze(100000);

	for (uint32 port = 0; port < MAX_PORTS; port++) {
		if (fPorts[port].present)
			_SetupBridge(port);
	}

	_InitIommus();

	if (fMsiCount > 0)
		msi_set_interface(this);

	return B_OK;
}


/*!	"iommu-map": <first requester, DART, first stream, count> for each range
	of requester IDs, which are masked with "iommu-map-mask" first. On the
	M1 every function behind a port is the one stream 1 of that port's DART.
*/
void
ApplePCIeController::_InitIommus()
{
	int length;
	const fdt32_t* mask = (const fdt32_t*)fdt_getprop(gFDT, fFdtNode,
		"iommu-map-mask", &length);
	if (mask != NULL && length == 4)
		fIommuMask = fdt32_to_cpu(*mask);
	const fdt32_t* map = (const fdt32_t*)fdt_getprop(gFDT, fFdtNode,
		"iommu-map", &length);
	if (map == NULL) {
		ERROR("no \"iommu-map\": no device will be able to do DMA\n");
		return;
	}

	for (int i = 0; i + 4 <= length / 4 && fIommuCount < MAX_IOMMUS; i += 4) {
		Iommu& iommu = fIommus[fIommuCount];
		iommu.firstRequester = fdt32_to_cpu(map[i]);
		iommu.node = fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(map[i + 1]));
		iommu.firstStream = fdt32_to_cpu(map[i + 2]);
		iommu.count = fdt32_to_cpu(map[i + 3]);
		iommu.dart = NULL;
		if (iommu.node < 0)
			continue;

		// several ranges may name one DART
		for (uint32 j = 0; j < fIommuCount; j++) {
			if (fIommus[j].node == iommu.node)
				iommu.dart = fIommus[j].dart;
		}
		if (iommu.dart == NULL) {
			AppleDart* dart = new(std::nothrow) AppleDart();
			status_t status = dart != NULL ? dart->Init(iommu.node)
				: B_NO_MEMORY;
			if (status != B_OK) {
				ERROR("DART of requesters %#" B_PRIx32 " and up: %s\n",
					iommu.firstRequester, strerror(status));
				delete dart;
				continue;
			}
			iommu.dart = dart;
		}
		fIommuCount++;
	}
}


bool
ApplePCIeController::_FindStream(uint8 bus, uint8 device, uint8 function,
	AppleDart*& _dart, uint32& _stream)
{
	uint32 requester = ((uint32)bus << 8 | (uint32)device << 3 | function)
		& fIommuMask;
	for (uint32 i = 0; i < fIommuCount; i++) {
		if (requester >= fIommus[i].firstRequester
			&& requester - fIommus[i].firstRequester < fIommus[i].count) {
			_dart = fIommus[i].dart;
			_stream = fIommus[i].firstStream + requester
				- fIommus[i].firstRequester;
			return true;
		}
	}
	return false;
}


/*!	Tells the port which stream of its DART the requester \a requester is: a
	table of 64 entries per port. Without an entry the requester's DMA goes
	nowhere.
*/
status_t
ApplePCIeController::_MapRequester(Port& port, uint32 index, uint16 requester,
	uint32 stream)
{
	for (int i = 0; i < PORT_RID2SID_COUNT; i++) {
		volatile uint32& entry = port.registers[PORT_RID2SID(i) / 4];
		uint32 value = entry;
		if ((value & PORT_RID2SID_VALID) != 0) {
			if ((value & PORT_RID2SID_RID_MASK) == requester)
				return B_OK;
			continue;
		}
		value = stream << PORT_RID2SID_SID_SHIFT | requester
			| PORT_RID2SID_VALID;
		entry = value;
		// not every entry is there on every machine
		if (entry != value)
			return B_DEVICE_FULL;
		INFO("port %" B_PRIu32 ": requester %02x:%02x.%x is stream %" B_PRIu32
			" (entry %d: %#" B_PRIx32 ")\n", index, requester >> 8,
			(requester >> 3) & 0x1f, requester & 7, stream, i, value);
		return B_OK;
	}
	return B_DEVICE_FULL;
}


/*!	"ranges": <flags, PCI address (2 cells), CPU address (2), size (2)> */
status_t
ApplePCIeController::_ParseRanges()
{
	int length;
	const fdt32_t* ranges = (const fdt32_t*)fdt_getprop(gFDT, fFdtNode,
		"ranges", &length);
	if (ranges == NULL || length < 7 * 4)
		return B_BAD_DATA;

	for (int i = 0; i + 7 <= length / 4 && fRangeCount < MAX_RANGES; i += 7) {
		uint32 flags = fdt32_to_cpu(ranges[i]);
		pci_resource_range range = {};
		range.pci_address = (uint64)fdt32_to_cpu(ranges[i + 1]) << 32
			| fdt32_to_cpu(ranges[i + 2]);
		range.host_address = (uint64)fdt32_to_cpu(ranges[i + 3]) << 32
			| fdt32_to_cpu(ranges[i + 4]);
		range.size = (uint64)fdt32_to_cpu(ranges[i + 5]) << 32
			| fdt32_to_cpu(ranges[i + 6]);
		range.type = B_IO_MEMORY;
		switch (flags & 0x03000000) {
			case 0x02000000:
				range.address_type = PCI_address_type_32;
				break;
			case 0x03000000:
				range.address_type = PCI_address_type_64;
				break;
			default:
				// no I/O ports on this bridge
				continue;
		}
		if ((flags & 0x40000000) != 0)
			range.address_type |= PCI_address_prefetchable;
		INFO("device memory: PCI %#" B_PRIxPHYSADDR " = CPU %#" B_PRIxPHYSADDR
			", %" B_PRIu64 " MiB%s\n", range.pci_address, range.host_address,
			range.size >> 20,
			(range.address_type & PCI_address_prefetchable) != 0
				? ", prefetchable" : "");
		fRanges[fRangeCount++] = range;
	}
	return fRangeCount > 0 ? B_OK : B_BAD_DATA;
}


/*!	Brings up the port that the child node \a node of the bridge describes:
	clock, reset, link training. A port without a link stays "present": its
	root port is there, with nothing behind it.
*/
void
ApplePCIeController::_InitPort(int node)
{
	int length;
	const fdt32_t* reg = (const fdt32_t*)fdt_getprop(gFDT, node, "reg",
		&length);
	if (reg == NULL || length != 20 || !fdt_node_enabled(node))
		return;
	uint32 index = fdt32_to_cpu(reg[0]) >> 11;
	if (index >= MAX_PORTS || fPorts[index].registers == NULL)
		return;

	int resetLength;
	const fdt32_t* resetGpio = (const fdt32_t*)fdt_getprop(gFDT, node,
		"reset-gpios", &resetLength);
	if (resetGpio == NULL || resetLength < 12)
		return;
	int powerLength;
	const fdt32_t* powerGpio = (const fdt32_t*)fdt_getprop(gFDT, node,
		"pwren-gpios", &powerLength);
	if (powerGpio != NULL && powerLength < 12)
		powerGpio = NULL;

	Port& port = fPorts[index];
	port.node = node;
	volatile uint32* registers = port.registers;
	volatile uint32* phy = port.phy;
#define PORT(offset)	registers[(offset) / 4]
#define PHY(offset)		phy[(offset) / 4]

	// the buses behind the port
	const fdt32_t* busRange = (const fdt32_t*)fdt_getprop(gFDT, node,
		"bus-range", &length);
	if (busRange != NULL && length == 8) {
		port.secondaryBus = fdt32_to_cpu(busRange[0]);
		port.subordinateBus = fdt32_to_cpu(busRange[1]);
	} else {
		port.secondaryBus = index + 1;
		port.subordinateBus = index + 1;
	}
	if (port.secondaryBus == 0 || port.secondaryBus > port.subordinateBus
		|| port.subordinateBus >= fBusCount) {
		ERROR("port %" B_PRIu32 ": bus range %u to %u does not fit\n", index,
			port.secondaryBus, port.subordinateBus);
		return;
	}

	INFO("port %" B_PRIu32 ": found with link status %#" B_PRIx32 ", port "
		"status %#" B_PRIx32 ", app clock %#" B_PRIx32 ", ref clock %#"
		B_PRIx32 ", reset %#" B_PRIx32 ", lane %#" B_PRIx32 "\n", index,
		PORT(PORT_LINK_STAT), PORT(PORT_STAT), PORT(PORT_APPCLK),
		PORT(PORT_REFCLK), PORT(PORT_PERST), PHY(PHY_LANE_CONF));

	// all ports share the 32 MSIs
	PORT(PORT_MSI_CTRL) = PORT_MSI_CTRL_32 | PORT_MSI_CTRL_ENABLE;
	PORT(PORT_MSI_REMAP) = 0;
	PORT(PORT_MSI_DOORBELL) = MSI_DOORBELL;

	// no requester has a stream of the IOMMU yet
	for (int i = 0; i < PORT_RID2SID_COUNT; i++)
		PORT(PORT_RID2SID(i)) = 0;

	port.present = true;

	if ((PORT(PORT_LINK_STAT) & PORT_LINK_STAT_UP) != 0) {
		// trained by a boot loader: leave it
		port.linkUp = true;
		INFO("port %" B_PRIu32 ": link is up already\n", index);
		return;
	}

	PORT(PORT_APPCLK) |= PORT_APPCLK_EN;

	// PERST# asserted while the clock comes
	status_t status = apple_gpio_output(resetGpio, true);
	if (status != B_OK) {
		ERROR("port %" B_PRIu32 ": reset GPIO: %s\n", index, strerror(status));
		return;
	}

	// the device's power
	if (powerGpio != NULL) {
		status = apple_gpio_output(powerGpio, true);
		if (status != B_OK) {
			// On these machines it is a GPIO of the system management
			// controller. Without it a device that the boot loader left
			// switched off stays off, and the link down.
			ERROR("port %" B_PRIu32 ": power enable GPIO: %s\n", index,
				strerror(status));
		}
	}

	// the reference clock
	PHY(PHY_LANE_CTRL) |= PHY_LANE_CTRL_CFGACC;
	PHY(PHY_LANE_CONF) |= PHY_LANE_CONF_REFCLK0REQ;
	if (!_Wait(&PHY(PHY_LANE_CONF), PHY_LANE_CONF_REFCLK0ACK,
			PHY_LANE_CONF_REFCLK0ACK, 50000)) {
		ERROR("port %" B_PRIu32 ": no reference clock 0\n", index);
	}
	PHY(PHY_LANE_CONF) |= PHY_LANE_CONF_REFCLK1REQ;
	if (!_Wait(&PHY(PHY_LANE_CONF), PHY_LANE_CONF_REFCLK1ACK,
			PHY_LANE_CONF_REFCLK1ACK, 50000)) {
		ERROR("port %" B_PRIu32 ": no reference clock 1\n", index);
	}
	PHY(PHY_LANE_CTRL) &= ~PHY_LANE_CTRL_CFGACC;
	PHY(PHY_LANE_CONF) |= PHY_LANE_CONF_REFCLK0EN | PHY_LANE_CONF_REFCLK1EN;
	PORT(PORT_REFCLK) |= PORT_REFCLK_EN;

	// PERST# stays asserted for 100 us after the clock is stable, and for
	// 100 ms after power came.
	snooze(powerGpio != NULL ? 100000 : 100);

	PORT(PORT_PERST) |= PORT_PERST_DIS;
	apple_gpio_output(resetGpio, false);

	if (!_Wait(&PORT(PORT_STAT), PORT_STAT_READY, PORT_STAT_READY, 250000)) {
		ERROR("port %" B_PRIu32 ": not ready (status %#" B_PRIx32 ")\n", index,
			PORT(PORT_STAT));
		port.present = false;
		return;
	}

	PORT(PORT_REFCLK) &= ~PORT_REFCLK_CGDIS;
	PORT(PORT_APPCLK) &= ~PORT_APPCLK_CGDIS;

	// train the link
	PORT(PORT_LTSSM_CTRL) = PORT_LTSSM_CTRL_START;
	bigtime_t start = system_time();
	port.linkUp = _Wait(&PORT(PORT_LINK_STAT), PORT_LINK_STAT_UP,
		PORT_LINK_STAT_UP, 500000);
	if (port.linkUp) {
		INFO("port %" B_PRIu32 ": link up after %" B_PRIdBIGTIME " us (status "
			"%#" B_PRIx32 ")\n", index, system_time() - start,
			PORT(PORT_LINK_STAT));
	} else {
		INFO("port %" B_PRIu32 ": no link (status %#" B_PRIx32 ")\n", index,
			PORT(PORT_LINK_STAT));
	}
#undef PORT
#undef PHY
}


/*!	Bus numbers and windows of the root port \a index. Each port gets the
	same share of every range of the bridge, by its number.
*/
void
ApplePCIeController::_SetupBridge(uint32 index)
{
	Port& port = fPorts[index];
	volatile uint8* config = fConfig + ((uint32)index << 15);

	uint32 id = *(volatile uint32*)(config + PCI_vendor_id);
	if (id == 0xffffffff || id == 0) {
		ERROR("port %" B_PRIu32 ": no root port at 00:%02" B_PRIx32 ".0\n",
			index, index);
		port.present = false;
		return;
	}

	*(volatile uint32*)(config + PCI_primary_bus)
		= (uint32)port.subordinateBus << 16 | (uint32)port.secondaryBus << 8;

	// no I/O ports (base above limit), and no memory until a range says so
	*(volatile uint16*)(config + PCI_io_base) = 0x00f0;
	uint32 memory = 0x0000fff0;
	uint32 prefetchable = 0x0000fff0;
	uint64 prefetchableBase = 0;
	uint64 prefetchableLimit = 0;
	uint64 memoryBase = 0;
	uint64 memoryLimit = 0;
	for (uint32 i = 0; i < fRangeCount; i++) {
		uint64 share = (fRanges[i].size / MAX_PORTS) & ~(uint64)0xfffff;
		uint64 base = fRanges[i].pci_address + index * share;
		uint64 limit = base + share - 1;
		if (share == 0)
			continue;
		if ((fRanges[i].address_type & PCI_address_prefetchable) != 0) {
			prefetchableBase = base;
			prefetchableLimit = limit;
			// bit 0: the window has 64 bit addresses
			prefetchable = ((uint32)(limit >> 16) & 0xfff0) << 16
				| ((uint32)(base >> 16) & 0xfff0) | 0x00010001;
		} else if (limit < 0x100000000ull) {
			memoryBase = base;
			memoryLimit = limit;
			memory = ((uint32)(limit >> 16) & 0xfff0) << 16
				| ((uint32)(base >> 16) & 0xfff0);
		}
	}
	*(volatile uint32*)(config + PCI_memory_base) = memory;
	*(volatile uint32*)(config + PCI_prefetchable_memory_base) = prefetchable;
	*(volatile uint32*)(config + PCI_prefetchable_memory_base_upper32)
		= prefetchableBase >> 32;
	*(volatile uint32*)(config + PCI_prefetchable_memory_limit_upper32)
		= prefetchableLimit >> 32;
	*(volatile uint16*)(config + PCI_command)
		= PCI_command_memory | PCI_command_master;

	INFO("port %" B_PRIu32 ": root port %04" B_PRIx32 ":%04" B_PRIx32 ", bus "
		"%u to %u, memory %#" B_PRIx64 " to %#" B_PRIx64 ", prefetchable %#"
		B_PRIx64 " to %#" B_PRIx64 ", link %s\n", index, id & 0xffff,
		id >> 16, port.secondaryBus, port.subordinateBus, memoryBase,
		memoryLimit, prefetchableBase, prefetchableLimit,
		port.linkUp ? "up" : "down");
}


ApplePCIeController::Port*
ApplePCIeController::_PortForBus(uint8 bus)
{
	for (int i = 0; i < MAX_PORTS; i++) {
		if (fPorts[i].present && bus >= fPorts[i].secondaryBus
			&& bus <= fPorts[i].subordinateBus) {
			return &fPorts[i];
		}
	}
	return NULL;
}


/*!	Where in the configuration space the register is, or NULL for a function
	that cannot be there: the request is then answered here, as nothing would
	answer it on the bus.
*/
volatile uint8*
ApplePCIeController::_ConfigAddress(uint8 bus, uint8 device, uint8 function,
	uint16 offset)
{
	if (offset >= 0x1000 || bus >= fBusCount || device >= 32 || function >= 8)
		return NULL;

	if (bus == 0) {
		// the root ports
		if (device >= MAX_PORTS || function != 0 || !fPorts[device].present)
			return NULL;
	} else {
		Port* port = _PortForBus(bus);
		if (port == NULL || !port->linkUp)
			return NULL;
		// one device at the other end of a link
		if (bus == port->secondaryBus && device != 0)
			return NULL;
	}

	return fConfig + ((uint32)bus << 20 | (uint32)device << 15
		| (uint32)function << 12 | offset);
}


status_t
ApplePCIeController::ReadConfig(uint8 bus, uint8 device, uint8 function,
	uint16 offset, uint8 size, uint32& value)
{
	volatile uint8* address = _ConfigAddress(bus, device, function, offset);
	if (address == NULL) {
		value = 0xffffffff >> (8 * (4 - size));
		return B_OK;
	}

	switch (size) {
		case 1:
			value = *address;
			break;
		case 2:
			value = *(volatile uint16*)address;
			break;
		case 4:
			value = *(volatile uint32*)address;
			break;
		default:
			return B_BAD_VALUE;
	}
	return B_OK;
}


status_t
ApplePCIeController::WriteConfig(uint8 bus, uint8 device, uint8 function,
	uint16 offset, uint8 size, uint32 value)
{
	volatile uint8* address = _ConfigAddress(bus, device, function, offset);
	if (address == NULL)
		return B_OK;

	switch (size) {
		case 1:
			*address = value;
			break;
		case 2:
			*(volatile uint16*)address = value;
			break;
		case 4:
			*(volatile uint32*)address = value;
			break;
		default:
			return B_BAD_VALUE;
	}
	return B_OK;
}


status_t
ApplePCIeController::GetRange(uint32 index, pci_resource_range* range)
{
	if (index >= fRangeCount)
		return B_BAD_INDEX;
	*range = fRanges[index];
	return B_OK;
}


/*!	Called when the PCI bus manager knows the devices: every function found
	behind a port gets its stream, and the stream an address space of its
	own, empty to begin with.
*/
status_t
ApplePCIeController::Finalize()
{
	for (uint32 index = 0; index < MAX_PORTS; index++) {
		Port& port = fPorts[index];
		if (!port.present || !port.linkUp)
			continue;
		for (uint32 bus = port.secondaryBus; bus <= port.subordinateBus;
				bus++) {
			for (uint32 device = 0; device < 32; device++) {
				for (uint32 function = 0; function < 8; function++) {
					uint32 vendor;
					ReadConfig(bus, device, function, PCI_vendor_id, 2,
						vendor);
					if (vendor == 0xffff) {
						if (function == 0)
							break;
						continue;
					}
					AppleDart* dart;
					uint32 stream;
					if (!_FindStream(bus, device, function, dart, stream)) {
						ERROR("%02" B_PRIx32 ":%02" B_PRIx32 ".%" B_PRIx32
							": no stream of a DART: no DMA\n", bus, device,
							function);
						continue;
					}
					status_t status = _MapRequester(port, index,
						bus << 8 | device << 3 | function, stream);
					if (status == B_OK)
						status = dart->AttachStream(stream);
					if (status != B_OK) {
						ERROR("%02" B_PRIx32 ":%02" B_PRIx32 ".%" B_PRIx32
							": stream %" B_PRIu32 ": %s\n", bus, device,
							function, stream, strerror(status));
					}
				}
			}
		}
	}
	return B_OK;
}


//	#pragma mark - DMA


status_t
ApplePCIeController::GetDmaInfo(uint8 bus, uint8 device, uint8 function,
	pci_dma_info* info)
{
	info->granule = APPLE_DART_PAGE_SIZE;
	if (bus == 0) {
		// the root ports do none
		info->translated = false;
		info->address_limit = UINT64_MAX;
		return B_OK;
	}
	AppleDart* dart;
	uint32 stream;
	if (!_FindStream(bus, device, function, dart, stream)
		|| !dart->IsAttached(stream)) {
		return B_NOT_SUPPORTED;
	}
	info->translated = true;
	info->address_limit = dart->AddressLimit();
	return B_OK;
}


status_t
ApplePCIeController::MapDma(uint8 bus, uint8 device, uint8 function,
	phys_addr_t physicalAddress, size_t size, uint64* _deviceAddress)
{
	AppleDart* dart;
	uint32 stream;
	if (!_FindStream(bus, device, function, dart, stream))
		return B_NOT_SUPPORTED;
	return dart->Map(stream, physicalAddress, size, _deviceAddress);
}


status_t
ApplePCIeController::UnmapDma(uint8 bus, uint8 device, uint8 function,
	uint64 deviceAddress, size_t size)
{
	AppleDart* dart;
	uint32 stream;
	if (!_FindStream(bus, device, function, dart, stream))
		return B_NOT_SUPPORTED;
	return dart->Unmap(stream, deviceAddress, size);
}


//	#pragma mark - MSI


/*!	A device with several MSIs adds the number of the message to the data it
	was given, in the low bits: a block starts at a multiple of its size.
*/
status_t
ApplePCIeController::AllocateVectors(uint32 count, uint32& startVector,
	uint64& address, uint32& data)
{
	if (count == 0 || count > fMsiCount || (count & (count - 1)) != 0)
		return B_BAD_VALUE;

	InterruptsSpinLocker locker(fMsiLock);
	uint32 mask = count == 32 ? 0xffffffff : (1u << count) - 1;
	for (uint32 first = 0; first + count <= fMsiCount; first += count) {
		if ((fMsiUsed & (mask << first)) != 0)
			continue;
		fMsiUsed |= mask << first;
		startVector = fMsiFirstVector + first;
		address = MSI_DOORBELL;
		data = first;
		locker.Unlock();
		INFO("MSI %" B_PRIu32 " to %" B_PRIu32 " allocated: vector %" B_PRIu32
			" and up\n", first, first + count - 1, startVector);
		return B_OK;
	}
	return B_NO_MEMORY;
}


void
ApplePCIeController::FreeVectors(uint32 count, uint32 startVector)
{
	if (count == 0 || startVector < fMsiFirstVector
		|| startVector - fMsiFirstVector + count > fMsiCount) {
		return;
	}
	uint32 mask = count >= 32 ? 0xffffffff : (1u << count) - 1;
	InterruptsSpinLocker locker(fMsiLock);
	fMsiUsed &= ~(mask << (startVector - fMsiFirstVector));
}


//	#pragma mark - module


static pci_controller_module_info sApplePCIeDriver = {
	.info = {
		.info = {
			.name = APPLE_PCIE_DRIVER_MODULE_NAME,
		},
		.supports_device = ApplePCIeController::SupportsDevice,
		.register_device = ApplePCIeController::RegisterDevice,
		.init_driver = [](device_node* node, void** cookie) {
			return ApplePCIeController::InitDriver(node,
				*(ApplePCIeController**)cookie);
		},
		.uninit_driver = [](void* cookie) {
			// The kernel keeps the pointer to the MSI interface: the bridge
			// stays.
		},
	},
	.read_pci_config = [](void* cookie, uint8 bus, uint8 device,
			uint8 function, uint16 offset, uint8 size, uint32* value) {
		return ((ApplePCIeController*)cookie)->ReadConfig(bus, device,
			function, offset, size, *value);
	},
	.write_pci_config = [](void* cookie, uint8 bus, uint8 device,
			uint8 function, uint16 offset, uint8 size, uint32 value) {
		return ((ApplePCIeController*)cookie)->WriteConfig(bus, device,
			function, offset, size, value);
	},
	.get_max_bus_devices = [](void* cookie, int32* count) {
		*count = 32;
		return B_OK;
	},
	.read_pci_irq = [](void* cookie, uint8 bus, uint8 device, uint8 function,
			uint8 pin, uint8* irq) {
		return (status_t)B_UNSUPPORTED;
	},
	.write_pci_irq = [](void* cookie, uint8 bus, uint8 device, uint8 function,
			uint8 pin, uint8 irq) {
		return (status_t)B_UNSUPPORTED;
	},
	.get_range = [](void* cookie, uint32 index, pci_resource_range* range) {
		return ((ApplePCIeController*)cookie)->GetRange(index, range);
	},
	.finalize = [](void* cookie) {
		return ((ApplePCIeController*)cookie)->Finalize();
	}
};

static pci_dma_controller_module_info sApplePCIeDma = {
	.info = {
		.name = APPLE_PCIE_DMA_MODULE_NAME,
	},
	.get_info = [](void* cookie, uint8 bus, uint8 device, uint8 function,
			pci_dma_info* info) {
		return ((ApplePCIeController*)cookie)->GetDmaInfo(bus, device,
			function, info);
	},
	.map = [](void* cookie, uint8 bus, uint8 device, uint8 function,
			phys_addr_t physicalAddress, size_t size, uint32 flags,
			uint64* _deviceAddress) {
		return ((ApplePCIeController*)cookie)->MapDma(bus, device, function,
			physicalAddress, size, _deviceAddress);
	},
	.unmap = [](void* cookie, uint8 bus, uint8 device, uint8 function,
			uint64 deviceAddress, size_t size) {
		return ((ApplePCIeController*)cookie)->UnmapDma(bus, device, function,
			deviceAddress, size);
	}
};

module_dependency module_dependencies[] = {
	{B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&gDeviceManager},
	{B_PCI_MODULE_NAME, (module_info**)&gPCI},
	{}
};

module_info* modules[] = {
	(module_info*)&sApplePCIeDriver,
	(module_info*)&sApplePCIeDma,
	NULL
};
