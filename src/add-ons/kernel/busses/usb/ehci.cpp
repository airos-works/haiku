/*
 * Copyright 2006-2011, Haiku Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Michael Lotz <mmlr@mlotz.ch>
 *		Jérôme Duval <korli@users.berlios.de>
 */


#include <stdio.h>

#include <driver_settings.h>
#include <bus/PCI.h>
#include <USB3.h>
#include <KernelExport.h>
#include <debug.h>

#include "ehci.h"
#include "PhysicalMemoryAllocator.h"


// How long the cleanup thread gathers unlinked queue heads before it asks the
// controller whether it is done with them.
static const bigtime_t kCleanupDelay = 2000;


#define CALLED(x...)	TRACE_MODULE("CALLED %s\n", __PRETTY_FUNCTION__)

#define USB_MODULE_NAME	"ehci"


device_manager_info* gDeviceManager;
usb_for_controller_interface* gUSB;
extern driver_module_info gEHCIFDTDriver;
extern usb_bus_interface gEHCIFDTBus;


#define EHCI_PCI_DEVICE_MODULE_NAME "busses/usb/ehci/pci/driver_v1"
#define EHCI_PCI_USB_BUS_MODULE_NAME "busses/usb/ehci/device_v1"


typedef struct {
	EHCI* ehci;
	pci_device_module_info* pci;
	pci_device* device;

	pci_info pciinfo;

	device_node* node;
	device_node* driver_node;
} ehci_pci_sim_info;


//	#pragma mark -


static status_t
init_bus(device_node* node, void** bus_cookie)
{
	CALLED();

	driver_module_info* driver;
	ehci_pci_sim_info* bus;
	device_node* parent = gDeviceManager->get_parent_node(node);
	gDeviceManager->get_driver(parent, &driver, (void**)&bus);
	gDeviceManager->put_node(parent);

	Stack *stack;
	if (gUSB->get_stack((void**)&stack) != B_OK)
		return B_ERROR;

	EHCI *ehci = new(std::nothrow) EHCI(&bus->pciinfo, bus->pci, bus->device, stack, node);
	if (ehci == NULL) {
		return B_NO_MEMORY;
	}

	if (ehci->InitCheck() < B_OK) {
		TRACE_MODULE_ERROR("bus failed init check\n");
		delete ehci;
		return B_ERROR;
	}

	if (ehci->Start() != B_OK) {
		delete ehci;
		return B_ERROR;
	}

	*bus_cookie = ehci;

	return B_OK;
}


static void
uninit_bus(void* bus_cookie)
{
	CALLED();
	EHCI* ehci = (EHCI*)bus_cookie;
	delete ehci;
}


static status_t
register_child_devices(void* cookie)
{
	CALLED();
	ehci_pci_sim_info* bus = (ehci_pci_sim_info*)cookie;
	device_node* node = bus->driver_node;

	char prettyName[25];
	sprintf(prettyName, "EHCI Controller %" B_PRIu16, 0);

	device_attr attrs[] = {
		// properties of this controller for the usb bus manager
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = prettyName }},
		{ B_DEVICE_FIXED_CHILD, B_STRING_TYPE,
			{ .string = USB_FOR_CONTROLLER_MODULE_NAME }},

		// private data to identify the device
		{ NULL }
	};

	return gDeviceManager->register_node(node, EHCI_PCI_USB_BUS_MODULE_NAME,
		attrs, NULL, NULL);
}


static status_t
init_device(device_node* node, void** device_cookie)
{
	CALLED();
	ehci_pci_sim_info* bus = (ehci_pci_sim_info*)calloc(1,
		sizeof(ehci_pci_sim_info));
	if (bus == NULL)
		return B_NO_MEMORY;

	pci_device_module_info* pci;
	pci_device* device;
	{
		device_node* pciParent = gDeviceManager->get_parent_node(node);
		gDeviceManager->get_driver(pciParent, (driver_module_info**)&pci,
			(void**)&device);
		gDeviceManager->put_node(pciParent);
	}

	bus->pci = pci;
	bus->device = device;
	bus->driver_node = node;

	pci_info *pciInfo = &bus->pciinfo;
	pci->get_pci_info(device, pciInfo);

	*device_cookie = bus;
	return B_OK;
}


static void
uninit_device(void* device_cookie)
{
	CALLED();
	ehci_pci_sim_info* bus = (ehci_pci_sim_info*)device_cookie;
	free(bus);

}


static status_t
register_device(device_node* parent)
{
	CALLED();
	device_attr attrs[] = {
		{B_DEVICE_PRETTY_NAME, B_STRING_TYPE, {.string = "EHCI PCI"}},
		{}
	};

	return gDeviceManager->register_node(parent,
		EHCI_PCI_DEVICE_MODULE_NAME, attrs, NULL, NULL);
}


static float
supports_device(device_node* parent)
{
	CALLED();
	const char* bus;
	uint16 type, subType, api;

	// make sure parent is a EHCI PCI device node
	if (gDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
		< B_OK) {
		return -1;
	}

	if (strcmp(bus, "pci") != 0)
		return 0.0f;

	if (gDeviceManager->get_attr_uint16(parent, B_DEVICE_SUB_TYPE, &subType,
			false) < B_OK
		|| gDeviceManager->get_attr_uint16(parent, B_DEVICE_TYPE, &type,
			false) < B_OK
		|| gDeviceManager->get_attr_uint16(parent, B_DEVICE_INTERFACE, &api,
			false) < B_OK) {
		TRACE_MODULE("Could not find type/subtype/interface attributes\n");
		return -1;
	}

	if (type == PCI_serial_bus && subType == PCI_usb && api == PCI_usb_ehci) {
		pci_device_module_info* pci;
		pci_device* device;
		gDeviceManager->get_driver(parent, (driver_module_info**)&pci,
			(void**)&device);
		TRACE_MODULE("EHCI Device found!\n");

		return 0.8f;
	}

	return 0.0f;
}


module_dependency module_dependencies[] = {
	{ USB_FOR_CONTROLLER_MODULE_NAME, (module_info**)&gUSB },
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&gDeviceManager },
	{}
};


static usb_bus_interface gEHCIPCIDeviceModule = {
	{
		{
			EHCI_PCI_USB_BUS_MODULE_NAME,
			0,
			NULL
		},
		NULL,  // supports device
		NULL,  // register device
		init_bus,
		uninit_bus,
		NULL,  // register child devices
		NULL,  // rescan
		NULL,  // device removed
	},
};

// Root device that binds to the PCI bus. It will register an usb_bus_interface
// node for each device.
static driver_module_info sEHCIDevice = {
	{
		EHCI_PCI_DEVICE_MODULE_NAME,
		0,
		NULL
	},
	supports_device,
	register_device,
	init_device,
	uninit_device,
	register_child_devices,
	NULL, // rescan
	NULL, // device removed
};

module_info* modules[] = {
	(module_info* )&sEHCIDevice,
	(module_info* )&gEHCIPCIDeviceModule,
	(module_info* )&gEHCIFDTDriver,
	(module_info* )&gEHCIFDTBus,
	NULL
};


//
// #pragma mark -
//


#ifdef TRACE_USB

void
print_descriptor_chain(ehci_qtd *descriptor)
{
	while (descriptor) {
		dprintf(" %08" B_PRIx32 " n%08" B_PRIx32 " a%08" B_PRIx32 " t%08"
			B_PRIx32 " %08" B_PRIx32 " %08" B_PRIx32 " %08" B_PRIx32 " %08"
			B_PRIx32 " %08" B_PRIx32 " s%" B_PRIuSIZE "\n",
			descriptor->this_phy, descriptor->next_phy,
			descriptor->alt_next_phy, descriptor->token,
			descriptor->buffer_phy[0], descriptor->buffer_phy[1],
			descriptor->buffer_phy[2], descriptor->buffer_phy[3],
			descriptor->buffer_phy[4], descriptor->buffer_size);

		if (descriptor->next_phy & EHCI_ITEM_TERMINATE)
			break;

		descriptor = descriptor->next_log;
	}
}


void
print_queue(ehci_qh *queueHead)
{
	dprintf("queue:    t%08" B_PRIx32 " n%08" B_PRIx32 " ch%08" B_PRIx32
		" ca%08" B_PRIx32 " cu%08" B_PRIx32 "\n",
		queueHead->this_phy, queueHead->next_phy, queueHead->endpoint_chars,
		queueHead->endpoint_caps, queueHead->current_qtd_phy);
	dprintf("overlay:  n%08" B_PRIx32 " a%08" B_PRIx32 " t%08" B_PRIx32
		" %08" B_PRIx32 " %08" B_PRIx32 " %08" B_PRIx32 " %08" B_PRIx32
		" %08" B_PRIx32 "\n", queueHead->overlay.next_phy,
		queueHead->overlay.alt_next_phy, queueHead->overlay.token,
		queueHead->overlay.buffer_phy[0], queueHead->overlay.buffer_phy[1],
		queueHead->overlay.buffer_phy[2], queueHead->overlay.buffer_phy[3],
		queueHead->overlay.buffer_phy[4]);
	print_descriptor_chain(queueHead->element_log);
}


#endif // TRACE_USB


//
// #pragma mark -
//


EHCI::EHCI(pci_info *info, pci_device_module_info* pci, pci_device* device, Stack *stack,
	device_node* node, const ehci_platform_info* platform)
	:	BusManager(stack, node),
		fCapabilityRegisters(NULL),
		fOperationalRegisters(NULL),
		fRegisterArea(-1),
		fPCIInfo(info),
		fPci(pci),
		fDevice(device),
		fStack(stack),
		fDMAAllocator(NULL),
		fEnabledInterrupts(0),
		fThreshold(0),
		fPeriodicFrameListArea(-1),
		fPeriodicFrameList(NULL),
		fInterruptEntries(NULL),
		fItdEntries(NULL),
		fSitdEntries(NULL),
		fAsyncQueueHead(NULL),
		fAsyncAdvanceSem(-1),
		fFirstTransfer(NULL),
		fLastTransfer(NULL),
		fFinishTransfersSem(-1),
		fFinishThread(-1),
		fProcessingPipe(NULL),
		fFreeListHead(NULL),
		fCleanupSem(-1),
		fCleanupThread(-1),
		fStopThreads(false),
		fIsoAnchorEvict(0),
		fFrameBandwidth(NULL),
		fFirstIsochronousTransfer(NULL),
		fLastIsochronousTransfer(NULL),
		fFinishIsochronousTransfersSem(-1),
		fFinishIsochronousThread(-1),
		fFirstSplitTransfer(NULL),
		fLastSplitTransfer(NULL),
		fFinishSplitSem(-1),
		fFinishSplitThread(-1),
		fSplitRetireFrame(0),
		fRootHub(NULL),
		fRootHubAddress(0),
		fPortCount(0),
		fPortResetChange(0),
		fPortSuspendChange(0),
		fInterruptPollThread(-1),
		fIRQ(platform != NULL ? platform->interrupt : 0),
		fUseMSI(false),
		fInterruptInstalled(false)
{
	B_INITIALIZE_SPINLOCK(&fInterruptLock);

	memset(fIsoAnchors, 0, sizeof(fIsoAnchors));

	// Create a lock for the isochronous transfer list
	mutex_init(&fIsochronousLock, "EHCI isochronous lock");
	memset(fSplitBudget, 0, sizeof(fSplitBudget));

	if (BusManager::InitCheck() != B_OK) {
		TRACE_ERROR("bus manager failed to init\n");
		return;
	}

	TRACE("constructing new EHCI host controller driver\n");
	fInitOK = false;

	// ATI/AMD SB600/SB700 periodic list cache workaround
	// Logic kindly borrowed from NetBSD PR 40056
	if (fPCIInfo != NULL && fPCIInfo->vendor_id == AMD_SBX00_VENDOR) {
		bool applyWorkaround = false;

		if (fPCIInfo->device_id == AMD_SB600_EHCI_CONTROLLER) {
			// always apply on SB600
			applyWorkaround = true;
		} else if (fPCIInfo->device_id == AMD_SB700_SB800_EHCI_CONTROLLER) {
			// only apply on certain chipsets, determined by SMBus revision
			device_node *pciNode = NULL;
			device_node* deviceRoot = gDeviceManager->get_root_node();
			device_attr acpiAttrs[] = {
				{ B_DEVICE_BUS, B_STRING_TYPE, { .string = "pci" }},
				{ B_DEVICE_VENDOR_ID, B_UINT16_TYPE, { .ui16 = AMD_SBX00_VENDOR }},
				{ B_DEVICE_ID, B_UINT16_TYPE, { .ui16 = AMD_SBX00_SMBUS_CONTROLLER }},
				{ NULL }
			};
			if (gDeviceManager->find_child_node(deviceRoot, acpiAttrs,
					&pciNode) == B_OK) {
				pci_device_module_info *pci;
				pci_device *pciDevice;
				if (gDeviceManager->get_driver(pciNode, (driver_module_info **)&pci,
					(void **)&pciDevice) == B_OK) {

					pci_info smbus;
					pci->get_pci_info(pciDevice, &smbus);
					// Only applies to chipsets < SB710 (rev A14)
					if (smbus.revision == 0x3a || smbus.revision == 0x3b)
						applyWorkaround = true;
				}
			}
		}

		if (applyWorkaround) {
			// According to AMD errata of SB700 and SB600 register documentation
			// this disables the Periodic List Cache on SB600 and the Advanced
			// Periodic List Cache on early SB700. Both the BSDs and Linux use
			// this workaround.

			TRACE_ALWAYS("disabling SB600/SB700 periodic list cache\n");
			uint32 workaround = fPci->read_pci_config(fDevice,
				AMD_SBX00_EHCI_MISC_REGISTER, 4);

			fPci->write_pci_config(fDevice, AMD_SBX00_EHCI_MISC_REGISTER, 4,
				workaround | AMD_SBX00_EHCI_MISC_DISABLE_PERIODIC_LIST_CACHE);
		}
	}

	phys_addr_t registerBase;
	size_t registerSize;
	if (fPCIInfo != NULL) {
		// Enable busmaster and memory mapped access on PCI controllers.
		uint16 command = fPci->read_pci_config(fDevice, PCI_command, 2);
		command &= ~PCI_command_io;
		command |= PCI_command_master | PCI_command_memory;
		fPci->write_pci_config(fDevice, PCI_command, 2, command);
		registerBase = fPCIInfo->u.h0.base_registers[0];
		registerSize = fPCIInfo->u.h0.base_register_sizes[0];
	} else if (platform != NULL) {
		registerBase = platform->register_base;
		registerSize = platform->register_size;
		if (!platform->dma_coherent) {
			fDMAAllocator = new(std::nothrow) PhysicalMemoryAllocator(
				"EHCI noncoherent DMA", 32, B_PAGE_SIZE * 32, 64, true);
			if (fDMAAllocator == NULL || fDMAAllocator->InitCheck() != B_OK) {
				TRACE_ERROR("could not allocate noncoherent DMA pool\n");
				return;
			}
		}
	} else
		return;

	if (registerSize < 0x100 || registerSize > SIZE_MAX - 2 * B_PAGE_SIZE
		|| registerBase > UINT64_MAX - registerSize)
		return;
	uint32 offset = registerBase & (B_PAGE_SIZE - 1);
	phys_addr_t physicalAddress = registerBase - offset;
	size_t mapSize = (registerSize + offset + B_PAGE_SIZE - 1)
		& ~(B_PAGE_SIZE - 1);
	TRACE_ALWAYS("registers %#" B_PRIxPHYSADDR ", size %#" B_PRIxSIZE "\n",
		registerBase, registerSize);

	fRegisterArea = map_physical_memory("EHCI memory mapped registers",
		physicalAddress, mapSize, B_ANY_KERNEL_BLOCK_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA,
		(void **)&fCapabilityRegisters);
	if (fRegisterArea < 0) {
		TRACE_ERROR("failed to map register memory\n");
		return;
	}

	fCapabilityRegisters += offset;
	uint8 capabilityLength = ReadCapReg32(EHCI_CAPLENGTH) & 0xff;
	if (capabilityLength < 0x10 || (capabilityLength & 3) != 0
		|| capabilityLength + EHCI_PORTSC + 15 * sizeof(uint32) > registerSize) {
		TRACE_ERROR("invalid capability register length %u\n", capabilityLength);
		return;
	}
	fOperationalRegisters = fCapabilityRegisters + capabilityLength;
	TRACE("mapped capability registers: 0x%p\n", fCapabilityRegisters);
	TRACE("mapped operational registers: 0x%p\n", fOperationalRegisters);

	TRACE("structural parameters: 0x%08" B_PRIx32 "\n",
		ReadCapReg32(EHCI_HCSPARAMS));
	TRACE("capability parameters: 0x%08" B_PRIx32 "\n",
		ReadCapReg32(EHCI_HCCPARAMS));

	if (EHCI_HCCPARAMS_FRAME_CACHE(ReadCapReg32(EHCI_HCCPARAMS)))
		fThreshold = 2 + 8;
	else
		fThreshold = 2 + EHCI_HCCPARAMS_IPT(ReadCapReg32(EHCI_HCCPARAMS));

	// read port count from capability register
	fPortCount = ReadCapReg32(EHCI_HCSPARAMS) & 0x0f;

	uint32 extendedCapPointer = ReadCapReg32(EHCI_HCCPARAMS) >> EHCI_ECP_SHIFT;
	extendedCapPointer &= EHCI_ECP_MASK;
	if (fPci != NULL && extendedCapPointer > 0) {
		TRACE("extended capabilities register at %" B_PRIu32 "\n",
			extendedCapPointer);

		uint32 legacySupport = fPci->read_pci_config(fDevice, extendedCapPointer, 4);
		if ((legacySupport & EHCI_LEGSUP_CAPID_MASK) == EHCI_LEGSUP_CAPID) {
			if ((legacySupport & EHCI_LEGSUP_BIOSOWNED) != 0) {
				TRACE_ALWAYS("the host controller is bios owned, claiming"
					" ownership\n");

				fPci->write_pci_config(fDevice, extendedCapPointer + 3, 1, 1);

				for (int32 i = 0; i < 20; i++) {
					legacySupport = fPci->read_pci_config(fDevice,
						extendedCapPointer, 4);

					if ((legacySupport & EHCI_LEGSUP_BIOSOWNED) == 0)
						break;

					TRACE_ALWAYS("controller is still bios owned, waiting\n");
					snooze(50000);
				}
			}

			if (legacySupport & EHCI_LEGSUP_BIOSOWNED) {
				TRACE_ERROR("bios won't give up control over the host "
					"controller (ignoring)\n");
			} else if (legacySupport & EHCI_LEGSUP_OSOWNED) {
				TRACE_ALWAYS(
					"successfully took ownership of the host controller\n");
			}

			// Force off the BIOS owned flag, and clear all SMIs. Some BIOSes
			// do indicate a successful handover but do not remove their SMIs
			// and then freeze the system when interrupts are generated.
			fPci->write_pci_config(fDevice, extendedCapPointer + 2, 1, 0);
			fPci->write_pci_config(fDevice, extendedCapPointer + 4, 4, 0);
		} else {
			TRACE_ALWAYS(
				"extended capability is not a legacy support register\n");
		}
	} else {
		TRACE_ALWAYS("no extended capabilities register\n");
	}

	// disable interrupts
	WriteOpReg(EHCI_USBINTR, 0);

	// reset the host controller
	if (ControllerReset() != B_OK) {
		TRACE_ERROR("host controller failed to reset\n");
		return;
	}

	// reset the segment register
	WriteOpReg(EHCI_CTRDSSEGMENT, 0);

	// create semaphores the finisher thread will wait for
	fAsyncAdvanceSem = create_sem(0, "EHCI Async Advance");
	fFinishTransfersSem = create_sem(0, "EHCI Finish Transfers");
	fCleanupSem = create_sem(0, "EHCI Cleanup");
	if (fFinishTransfersSem < 0 || fAsyncAdvanceSem < 0 || fCleanupSem < 0) {
		TRACE_ERROR("failed to create semaphores\n");
		return;
	}

	// create finisher service thread
	// At xHCI's priority: the threads waiting for transfers are woken from
	// here. Below the real-time priorities the scheduler lowers the
	// effective priority of a thread that blocks before its quantum ends,
	// as this one does after each batch, until busy threads of a lower
	// priority keep it from running for a whole quantum.
	fFinishThread = spawn_kernel_thread(FinishThread, "ehci finish thread",
		B_URGENT_PRIORITY, (void *)this);
	resume_thread(fFinishThread);

	// Create semaphore the isochronous finisher thread will wait for
	fFinishIsochronousTransfersSem = create_sem(0,
		"EHCI Isochronous Finish Transfers");
	if (fFinishIsochronousTransfersSem < 0) {
		TRACE_ERROR("failed to create isochronous finisher semaphore\n");
		return;
	}

	// Create the isochronous finisher service thread
	// Above the real-time threads of media applications (audio runs at up
	// to 115, MIDI at 120), as xHCI's finisher: this thread runs the
	// completions that queue the next isochronous transfers (streams
	// requeue from their callback), and while it waits the endpoint has
	// holes of several milliseconds that a camera fills with lost data.
	fFinishIsochronousThread = spawn_kernel_thread(FinishIsochronousThread,
		"ehci isochronous finish thread", B_URGENT_PRIORITY - 1,
		(void *)this);
	resume_thread(fFinishIsochronousThread);

	// The same for split isochronous transfers (full-speed endpoints behind
	// a high-speed hub)
	fFinishSplitSem = create_sem(0, "EHCI split isochronous finish");
	if (fFinishSplitSem < 0) {
		TRACE_ERROR("failed to create split isochronous finisher semaphore\n");
		return;
	}

	fFinishSplitThread = spawn_kernel_thread(FinishSplitIsochronousThread,
		"ehci split isochronous finish thread", B_URGENT_DISPLAY_PRIORITY,
		(void *)this);
	resume_thread(fFinishSplitThread);

	// create cleanup service thread
	fCleanupThread = spawn_kernel_thread(CleanupThread, "ehci cleanup thread",
		B_NORMAL_PRIORITY, (void *)this);
	resume_thread(fCleanupThread);

	// set up interrupts or interrupt polling now that the controller is ready
	bool polling = false;
	void *settings = load_driver_settings(B_SAFEMODE_DRIVER_SETTINGS);
	if (settings != NULL) {
		polling = get_driver_boolean_parameter(settings, "ehci_polling", false,
			false);
		unload_driver_settings(settings);
	}

	if (polling) {
		// create and run the polling thread
		TRACE_ALWAYS("enabling ehci polling\n");
		fInterruptPollThread = spawn_kernel_thread(InterruptPollThread,
			"ehci interrupt poll thread", B_NORMAL_PRIORITY, (void *)this);
		resume_thread(fInterruptPollThread);
	} else {
		if (fPCIInfo != NULL) {
			// Find the right interrupt vector, using MSIs if available.
			fIRQ = fPCIInfo->u.h0.interrupt_line;
			if (fIRQ == 0xFF)
				fIRQ = 0;
			if (fPci->get_msi_count(fDevice) >= 1) {
				uint32 msiVector = 0;
				if (fPci->configure_msi(fDevice, 1, &msiVector) == B_OK
					&& fPci->enable_msi(fDevice) == B_OK) {
					TRACE_ALWAYS("using message signaled interrupts\n");
					fIRQ = msiVector;
					fUseMSI = true;
				}
			}
		}
		if (fIRQ == 0) {
			TRACE_MODULE_ERROR("controller has no valid IRQ\n");
			return;
		}

		// install the interrupt handler and enable interrupts
		status_t status = install_io_interrupt_handler(fIRQ, InterruptHandler,
			(void *)this, 0);
		if (status != B_OK) {
			TRACE_ERROR("could not install IRQ %" B_PRIu32 ": %" B_PRId32 "\n",
				fIRQ, status);
			return;
		}
		fInterruptInstalled = true;
		TRACE_ALWAYS("using IRQ %" B_PRIu32 "\n", fIRQ);
	}

	if (fPci != NULL) {
		// PCI INTx must be enabled unless polling or MSI supplies interrupts.
		uint16 command = fPci->read_pci_config(fDevice, PCI_command, 2);
		if (polling || fUseMSI)
			command |= PCI_command_int_disable;
		else
			command &= ~PCI_command_int_disable;
		fPci->write_pci_config(fDevice, PCI_command, 2, command);
	}

	fEnabledInterrupts = EHCI_USBINTR_HOSTSYSERR | EHCI_USBINTR_USBERRINT
		| EHCI_USBINTR_USBINT | EHCI_USBINTR_INTONAA;
	WriteOpReg(EHCI_USBINTR, fEnabledInterrupts);

	// The controller needs each descriptor 32-byte aligned, and the entries
	// below are laid out back to back, so their sizes must keep that.
	STATIC_ASSERT(sizeof(interrupt_entry) % 32 == 0);
	STATIC_ASSERT(sizeof(itd_entry) == 128);
	STATIC_ASSERT(sizeof(sitd_entry) % 32 == 0);

	// structures don't span page boundaries
	size_t itdListSize = EHCI_VFRAMELIST_ENTRIES_COUNT
		/ (B_PAGE_SIZE / sizeof(itd_entry)) * B_PAGE_SIZE;
	size_t sitdListSize = EHCI_VFRAMELIST_ENTRIES_COUNT
		/ (B_PAGE_SIZE / sizeof(sitd_entry)) * B_PAGE_SIZE;
	size_t frameListSize = B_PAGE_SIZE + B_PAGE_SIZE + itdListSize
		+ sitdListSize;

	// allocate the periodic frame list
	fPeriodicFrameListArea = AllocateArea((void **)&fPeriodicFrameList,
		&physicalAddress, frameListSize, "USB EHCI Periodic Framelist");
	if (fPeriodicFrameListArea < 0) {
		TRACE_ERROR("unable to allocate periodic framelist\n");
		return;
	}

	if ((physicalAddress & 0xfff) != 0) {
		panic("EHCI_PERIODICLISTBASE not aligned on 4k: 0x%" B_PRIxPHYSADDR
			"\n", physicalAddress);
	}

	// set the periodic frame list base on the controller
	WriteOpReg(EHCI_PERIODICLISTBASE, (uint32)physicalAddress);

	// create the interrupt entries to support different polling intervals
	TRACE("creating interrupt entries\n");
	uint32_t physicalBase = physicalAddress + B_PAGE_SIZE;
	uint8 *logicalBase = (uint8 *)fPeriodicFrameList + B_PAGE_SIZE;
	memset(logicalBase, 0, B_PAGE_SIZE);

	fInterruptEntries = (interrupt_entry *)logicalBase;
	for (int32 i = 0; i < EHCI_INTERRUPT_ENTRIES_COUNT; i++) {
		ehci_qh *queueHead = &fInterruptEntries[i].queue_head;
		queueHead->this_phy = physicalBase | EHCI_ITEM_TYPE_QH;
		queueHead->current_qtd_phy = 0;
		queueHead->overlay.next_phy = EHCI_ITEM_TERMINATE;
		queueHead->overlay.alt_next_phy = EHCI_ITEM_TERMINATE;
		queueHead->overlay.token = EHCI_QTD_STATUS_HALTED;

		// set dummy endpoint information
		queueHead->endpoint_chars = EHCI_QH_CHARS_EPS_HIGH
			| (64 << EHCI_QH_CHARS_MPL_SHIFT)
			| EHCI_QH_CHARS_TOGGLE;
		queueHead->endpoint_caps = (1 << EHCI_QH_CAPS_MULT_SHIFT)
			| (0xff << EHCI_QH_CAPS_ISM_SHIFT);

		physicalBase += sizeof(interrupt_entry);
		if ((physicalBase & 0x1f) != 0) {
			panic("physical base for interrupt entry %" B_PRId32
				" not aligned on 32, interrupt entry structure size %lu\n",
					i, sizeof(interrupt_entry));
		}
	}

	// create the itd and sitd entries
	TRACE("build up iso entries\n");
	uint32_t itdPhysicalBase = physicalAddress + B_PAGE_SIZE + B_PAGE_SIZE;
	itd_entry* itds = (itd_entry *)((uint8 *)fPeriodicFrameList + B_PAGE_SIZE
		+ B_PAGE_SIZE);
	memset(itds, 0, itdListSize);

	uint32_t sitdPhysicalBase = itdPhysicalBase + itdListSize;
	sitd_entry* sitds = (sitd_entry *)((uint8 *)fPeriodicFrameList + B_PAGE_SIZE
		+ B_PAGE_SIZE + itdListSize);
	memset(sitds, 0, sitdListSize);

	fItdEntries = new(std::nothrow) ehci_itd *[EHCI_VFRAMELIST_ENTRIES_COUNT];
	fSitdEntries = new(std::nothrow) ehci_sitd *[EHCI_VFRAMELIST_ENTRIES_COUNT];

	dprintf("sitd entry size %lu, itd entry size %lu\n", sizeof(sitd_entry),
		sizeof(itd_entry));
	for (int32 i = 0; i < EHCI_VFRAMELIST_ENTRIES_COUNT; i++) {
		ehci_sitd *sitd = &sitds[i].sitd;
		sitd->this_phy = sitdPhysicalBase | EHCI_ITEM_TYPE_SITD;
		sitd->back_phy = EHCI_ITEM_TERMINATE;
		fSitdEntries[i] = sitd;
		TRACE("sitd entry %" B_PRId32 " %p 0x%" B_PRIx32 "\n", i, sitd,
			sitd->this_phy);

		ehci_itd *itd = &itds[i].itd;
		itd->this_phy = itdPhysicalBase | EHCI_ITEM_TYPE_ITD;
		itd->next_phy = sitd->this_phy;
		fItdEntries[i] = itd;
		TRACE("itd entry %" B_PRId32 " %p 0x%" B_PRIx32 "\n", i, itd,
			itd->this_phy);

		sitdPhysicalBase += sizeof(sitd_entry);
		itdPhysicalBase += sizeof(itd_entry);
		if ((sitdPhysicalBase % 32) != 0 || (itdPhysicalBase % 32) != 0)
			panic("physical base for entry %" B_PRId32 " not aligned on 32\n", i);
	}

	// build flat interrupt tree
	TRACE("build up interrupt links\n");
	uint32 interval = EHCI_VFRAMELIST_ENTRIES_COUNT;
	uint32 intervalIndex = EHCI_INTERRUPT_ENTRIES_COUNT - 1;
	while (interval > 1) {
		for (uint32 insertIndex = interval / 2;
			insertIndex < EHCI_VFRAMELIST_ENTRIES_COUNT;
			insertIndex += interval) {
			fSitdEntries[insertIndex]->next_phy
				= fInterruptEntries[intervalIndex].queue_head.this_phy;
		}

		intervalIndex--;
		interval /= 2;
	}

	// setup the empty slot in the list and linking of all -> first
	ehci_qh *firstLogical = &fInterruptEntries[0].queue_head;
	fSitdEntries[0]->next_phy = firstLogical->this_phy;
	for (int32 i = 1; i < EHCI_INTERRUPT_ENTRIES_COUNT; i++) {
		fInterruptEntries[i].queue_head.next_phy = firstLogical->this_phy;
		fInterruptEntries[i].queue_head.next_log = firstLogical;
		fInterruptEntries[i].queue_head.prev_log = NULL;
	}

	// terminate the first entry
	firstLogical->next_phy = EHCI_ITEM_TERMINATE;
	firstLogical->next_log = NULL;
	firstLogical->prev_log = NULL;

	for (int32 i = 0; i < EHCI_FRAMELIST_ENTRIES_COUNT; i++) {
		fPeriodicFrameList[i]
			= fItdEntries[i & (EHCI_VFRAMELIST_ENTRIES_COUNT - 1)]->this_phy;
		TRACE("periodic entry %" B_PRId32 " linked to 0x%" B_PRIx32 "\n", i,
			fPeriodicFrameList[i]);
	}

	// Create the array that will keep bandwidth information
	fFrameBandwidth = new(std::nothrow) uint16[EHCI_VFRAMELIST_ENTRIES_COUNT];
	for (int32 i = 0; i < EHCI_VFRAMELIST_ENTRIES_COUNT; i++) {
		fFrameBandwidth[i] = MAX_AVAILABLE_BANDWIDTH;
	}

	// allocate a queue head that will always stay in the async frame list
	fAsyncQueueHead = CreateQueueHead();
	if (!fAsyncQueueHead) {
		TRACE_ERROR("unable to allocate stray async queue head\n");
		return;
	}

	fAsyncQueueHead->next_phy = fAsyncQueueHead->this_phy;
	fAsyncQueueHead->next_log = fAsyncQueueHead;
	fAsyncQueueHead->prev_log = fAsyncQueueHead;
	fAsyncQueueHead->endpoint_chars = EHCI_QH_CHARS_EPS_HIGH
		| EHCI_QH_CHARS_RECHEAD;
	fAsyncQueueHead->endpoint_caps = 1 << EHCI_QH_CAPS_MULT_SHIFT;
	fAsyncQueueHead->overlay.next_phy = EHCI_ITEM_TERMINATE;

	WriteOpReg(EHCI_ASYNCLISTADDR, (uint32)fAsyncQueueHead->this_phy);
	TRACE("set the async list addr to 0x%08" B_PRIx32 "\n",
		ReadOpReg(EHCI_ASYNCLISTADDR));

	fInitOK = true;
	TRACE("EHCI host controller driver constructed\n");
}


EHCI::~EHCI()
{
	TRACE("tear down EHCI host controller driver\n");

	if (fOperationalRegisters != NULL) {
		WriteOpReg(EHCI_USBINTR, 0);
		ControllerReset();
		WriteOpReg(EHCI_CONFIGFLAG, 0);
	}
	CancelAllPendingTransfers();

	int32 result = 0;
	fStopThreads = true;
	delete_sem(fAsyncAdvanceSem);
	delete_sem(fFinishTransfersSem);
	delete_sem(fFinishIsochronousTransfersSem);
	delete_sem(fFinishSplitSem);
	delete_sem(fCleanupSem);
	wait_for_thread(fFinishThread, &result);
	wait_for_thread(fCleanupThread, &result);
	wait_for_thread(fFinishIsochronousThread, &result);
	wait_for_thread(fFinishSplitThread, &result);

	if (fInterruptPollThread >= 0)
		wait_for_thread(fInterruptPollThread, &result);
	else if (fInterruptInstalled)
		remove_io_interrupt_handler(fIRQ, InterruptHandler, (void *)this);

	LockIsochronous();
	isochronous_transfer_data *isoTransfer = fFirstIsochronousTransfer;
	while (isoTransfer) {
		isochronous_transfer_data *next = isoTransfer->link;
		delete isoTransfer;
		isoTransfer = next;
	}
	isoTransfer = fFirstSplitTransfer;
	fFirstSplitTransfer = fLastSplitTransfer = NULL;
	while (isoTransfer) {
		isochronous_transfer_data *next = isoTransfer->link;
		_FreeSplitTransfer(isoTransfer);
		isoTransfer = next;
	}
	mutex_destroy(&fIsochronousLock);

	delete fRootHub;
	delete [] fFrameBandwidth;
	delete [] fItdEntries;
	delete [] fSitdEntries;
	delete_area(fPeriodicFrameListArea);
	delete_area(fRegisterArea);
	delete fDMAAllocator;

	if (fUseMSI) {
		fPci->disable_msi(fDevice);
		fPci->unconfigure_msi(fDevice);
	}

}


status_t
EHCI::AllocateChunk(void** logicalAddress, phys_addr_t* physicalAddress, size_t size)
{
	if (fDMAAllocator != NULL)
		return fDMAAllocator->Allocate(size, logicalAddress, physicalAddress);
	return fStack->AllocateChunk(logicalAddress, physicalAddress, size);
}


status_t
EHCI::FreeChunk(void* logicalAddress, phys_addr_t physicalAddress, size_t size)
{
	if (fDMAAllocator != NULL)
		return fDMAAllocator->Deallocate(size, logicalAddress, physicalAddress);
	return fStack->FreeChunk(logicalAddress, physicalAddress, size);
}


area_id
EHCI::AllocateArea(void** logicalAddress, phys_addr_t* physicalAddress, size_t size,
	const char* name)
{
	if (fDMAAllocator != NULL) {
		return PhysicalMemoryAllocator::AllocateArea(name, size, logicalAddress,
			physicalAddress, true);
	}
	return fStack->AllocateArea(logicalAddress, physicalAddress, size, name);
}


status_t
EHCI::Start()
{
	TRACE("starting EHCI host controller\n");
	TRACE("usbcmd: 0x%08" B_PRIx32 "; usbsts: 0x%08" B_PRIx32 "\n",
		ReadOpReg(EHCI_USBCMD), ReadOpReg(EHCI_USBSTS));

	bool hasPerPortChangeEvent = (ReadCapReg32(EHCI_HCCPARAMS)
		& EHCI_HCCPARAMS_PPCEC) != 0;

	uint32 config = ReadOpReg(EHCI_USBCMD);
	config &= ~((EHCI_USBCMD_ITC_MASK << EHCI_USBCMD_ITC_SHIFT)
		| EHCI_USBCMD_PPCEE);
	uint32 frameListSize = (config >> EHCI_USBCMD_FLS_SHIFT)
		& EHCI_USBCMD_FLS_MASK;

	WriteOpReg(EHCI_USBCMD, config | EHCI_USBCMD_RUNSTOP
		| (hasPerPortChangeEvent ? EHCI_USBCMD_PPCEE : 0)
		| EHCI_USBCMD_ASENABLE | EHCI_USBCMD_PSENABLE
		| (frameListSize << EHCI_USBCMD_FLS_SHIFT)
		| (1 << EHCI_USBCMD_ITC_SHIFT));

	switch (frameListSize) {
		case 0:
			TRACE("frame list size 1024\n");
			break;
		case 1:
			TRACE("frame list size 512\n");
			break;
		case 2:
			TRACE("frame list size 256\n");
			break;
		default:
			TRACE_ALWAYS("unknown frame list size\n");
	}

	bool running = false;
	for (int32 i = 0; i < 10; i++) {
		uint32 status = ReadOpReg(EHCI_USBSTS);
		TRACE("try %" B_PRId32 ": status 0x%08" B_PRIx32 "\n", i, status);

		if (status & EHCI_USBSTS_HCHALTED) {
			snooze(10000);
		} else {
			running = true;
			break;
		}
	}

	if (!running) {
		TRACE_ERROR("host controller didn't start\n");
		return B_ERROR;
	}

	// route all ports to us
	WriteOpReg(EHCI_CONFIGFLAG, EHCI_CONFIGFLAG_FLAG);
	snooze(10000);

	fRootHubAddress = AllocateAddress();
	fRootHub = new(std::nothrow) EHCIRootHub(RootObject(), fRootHubAddress);
	if (!fRootHub) {
		TRACE_ERROR("no memory to allocate root hub\n");
		return B_NO_MEMORY;
	}

	if (fRootHub->InitCheck() != B_OK) {
		TRACE_ERROR("root hub failed init check\n");
		return fRootHub->InitCheck();
	}

	SetRootHub(fRootHub);

	fRootHub->RegisterNode(Node());

	TRACE_ALWAYS("successfully started the controller\n");
	return BusManager::Start();
}


status_t
EHCI::StartDebugTransfer(Transfer *transfer)
{
	static transfer_data transferData;

	transferData.queue_head = CreateQueueHead();
	if (transferData.queue_head == NULL)
		return B_NO_MEMORY;

	Pipe *pipe = transfer->TransferPipe();
	status_t result = InitQueueHead(transferData.queue_head, pipe);
	if (result != B_OK) {
		FreeQueueHead(transferData.queue_head);
		return result;
	}

	if ((pipe->Type() & USB_OBJECT_CONTROL_PIPE) != 0) {
		result = FillQueueWithRequest(transfer, transferData.queue_head,
			&transferData.data_descriptor, &transferData.incoming, false);
	} else {
		result = FillQueueWithData(transfer, transferData.queue_head,
			&transferData.data_descriptor, &transferData.incoming, false);
	}

	if (result != B_OK) {
		FreeQueueHead(transferData.queue_head);
		return result;
	}

	if ((pipe->Type() & USB_OBJECT_INTERRUPT_PIPE) != 0)
		LinkPeriodicDebugQueueHead(transferData.queue_head, pipe);
	else
		LinkAsyncDebugQueueHead(transferData.queue_head);

	// we abuse the callback cookie to hold our transfer data
	transfer->SetCallback(NULL, &transferData);
	return B_OK;
}


void
EHCI::LinkAsyncDebugQueueHead(ehci_qh *queueHead)
{
	ehci_qh *prevHead = fAsyncQueueHead->prev_log;
	queueHead->next_phy = fAsyncQueueHead->this_phy;
	queueHead->next_log = fAsyncQueueHead;
	queueHead->prev_log = prevHead;
	fAsyncQueueHead->prev_log = queueHead;
	prevHead->next_log = queueHead;
	memory_full_barrier();
	prevHead->next_phy = queueHead->this_phy;
	memory_full_barrier();
}


void
EHCI::LinkPeriodicDebugQueueHead(ehci_qh *queueHead, Pipe *pipe)
{
	if (pipe->Speed() == USB_SPEED_HIGHSPEED)
		queueHead->endpoint_caps |= (0xff << EHCI_QH_CAPS_ISM_SHIFT);
	else {
		queueHead->endpoint_caps |= (0x01 << EHCI_QH_CAPS_ISM_SHIFT);
		queueHead->endpoint_caps |= (0x1c << EHCI_QH_CAPS_SCM_SHIFT);
	}

	ehci_qh *interruptQueue = &fInterruptEntries[0].queue_head;
	queueHead->next_phy = interruptQueue->next_phy;
	queueHead->next_log = interruptQueue->next_log;
	queueHead->prev_log = interruptQueue;
	if (interruptQueue->next_log)
		interruptQueue->next_log->prev_log = queueHead;
	interruptQueue->next_log = queueHead;
	memory_full_barrier();
	interruptQueue->next_phy = queueHead->this_phy;
	memory_full_barrier();
}


status_t
EHCI::CheckDebugTransfer(Transfer *transfer)
{
	bool transferOK = false;
	bool transferError = false;
	transfer_data *transferData = (transfer_data *)transfer->CallbackCookie();
	ehci_qtd *descriptor = transferData->queue_head->element_log;

	while (descriptor) {
		uint32 status = *(volatile uint32*)&descriptor->token;
		memory_full_barrier();
		if ((status & EHCI_QTD_STATUS_ACTIVE) != 0) {
			// still in progress
			break;
		}

		if ((status & EHCI_QTD_STATUS_ERRMASK) != 0) {
			transferError = true;
			break;
		}

		if ((descriptor->next_phy & EHCI_ITEM_TERMINATE) != 0) {
			// we arrived at the last (stray) descriptor, we're done
			transferOK = true;
			break;
		}

		if (((status >> EHCI_QTD_PID_SHIFT) & EHCI_QTD_PID_MASK)
				== EHCI_QTD_PID_IN
			&& ((status >> EHCI_QTD_BYTES_SHIFT) & EHCI_QTD_BYTES_MASK) != 0) {
			// a short packet condition existed on this descriptor
			if (descriptor->alt_next_log != NULL) {
				descriptor = descriptor->alt_next_log;
				continue;
			}

			transferOK = true;
			break;
		}

		descriptor = descriptor->next_log;
	}

	if (!transferOK && !transferError) {
		spin(75);
		return B_DEV_PENDING;
	}

	if (transferOK) {
		bool nextDataToggle = false;
		if (transferData->data_descriptor != NULL && transferData->incoming) {
			// data to read out
			generic_io_vec *vector = transfer->Vector();
			size_t vectorCount = transfer->VectorCount();

			ReadDescriptorChain(transferData->data_descriptor,
				vector, vectorCount, transfer->IsPhysical(), &nextDataToggle);
		} else if (transferData->data_descriptor != NULL)
			ReadActualLength(transferData->data_descriptor, &nextDataToggle);

		transfer->TransferPipe()->SetDataToggle(nextDataToggle);
	}

	CleanupDebugTransfer(transfer);
	return transferOK ? B_OK : B_IO_ERROR;
}


void
EHCI::CancelDebugTransfer(Transfer *transfer)
{
	transfer_data *transferData = (transfer_data *)transfer->CallbackCookie();

	// clear the active bit so the descriptors are canceled
	ehci_qtd *descriptor = transferData->queue_head->element_log;
	while (descriptor != NULL) {
		descriptor->token &= ~EHCI_QTD_STATUS_ACTIVE;
		descriptor = descriptor->next_log;
	}

	transfer->Finished(B_CANCELED, 0);
	CleanupDebugTransfer(transfer);
}


void
EHCI::CleanupDebugTransfer(Transfer *transfer)
{
	transfer_data *transferData = (transfer_data *)transfer->CallbackCookie();
	ehci_qh *queueHead = transferData->queue_head;
	bool periodic = (queueHead->endpoint_caps & (EHCI_QH_CAPS_ISM_MASK
		<< EHCI_QH_CAPS_ISM_SHIFT)) != 0;
	ehci_qh *prevHead = queueHead->prev_log;
	if (prevHead != NULL) {
		prevHead->next_phy = queueHead->next_phy;
		prevHead->next_log = queueHead->next_log;
	}

	ehci_qh *nextHead = queueHead->next_log;
	if (nextHead != NULL)
		nextHead->prev_log = queueHead->prev_log;

	if (!periodic)
		queueHead->next_phy = fAsyncQueueHead->this_phy;
	memory_full_barrier();
	queueHead->prev_log = NULL;
	queueHead->next_log = NULL;

	// Periodic references may be prefetched across a frame boundary.
	// TODO: use the async-advance handshake for asynchronous debug transfers.
	spin(periodic ? 2000 : 125);

	FreeQueueHead(queueHead);
}


status_t
EHCI::SubmitTransfer(Transfer *transfer)
{
	// short circuit the root hub
	if (transfer->TransferPipe()->DeviceAddress() == fRootHubAddress)
		return fRootHub->ProcessTransfer(this, transfer);

	Pipe *pipe = transfer->TransferPipe();
	if ((pipe->Type() & USB_OBJECT_ISO_PIPE) != 0)
		return SubmitIsochronous(transfer);

	status_t result = transfer->InitKernelAccess();
	if (result != B_OK)
		return result;

	ehci_qh *queueHead = CreateQueueHead();
	if (!queueHead) {
		TRACE_ERROR("failed to allocate queue head\n");
		return B_NO_MEMORY;
	}

	result = InitQueueHead(queueHead, pipe);
	if (result != B_OK) {
		TRACE_ERROR("failed to init queue head\n");
		FreeQueueHead(queueHead);
		return result;
	}

	bool directionIn;
	ehci_qtd *dataDescriptor;
	if ((pipe->Type() & USB_OBJECT_CONTROL_PIPE) != 0) {
		result = FillQueueWithRequest(transfer, queueHead, &dataDescriptor,
			&directionIn, true);
	} else {
		result = FillQueueWithData(transfer, queueHead, &dataDescriptor,
			&directionIn, true);
	}

	if (result != B_OK) {
		TRACE_ERROR("failed to fill transfer queue with data\n");
		FreeQueueHead(queueHead);
		return result;
	}

	result = AddPendingTransfer(transfer, queueHead, dataDescriptor,
		directionIn);
	if (result != B_OK) {
		TRACE_ERROR("failed to add pending transfer\n");
		FreeQueueHead(queueHead);
		return result;
	}

#ifdef TRACE_USB
	TRACE("linking queue\n");
	print_queue(queueHead);
#endif

	if ((pipe->Type() & USB_OBJECT_INTERRUPT_PIPE) != 0)
		result = LinkInterruptQueueHead(queueHead, pipe);
	else
		result = LinkQueueHead(queueHead);

	if (result != B_OK) {
		TRACE_ERROR("failed to link queue head\n");
		FreeQueueHead(queueHead);
		return result;
	}

	return B_OK;
}


// Microframe slots between consecutive packets within an iTD, derived from the
// endpoint's bInterval (2^(bInterval-1) microframes, capped at the 8 an iTD
// spans). Every walk over an iTD's tokens must use the same stride the fill
// used, or unprogrammed slots are mapped onto packet descriptors and reported
// as failed packets.
static inline uint32
itd_slot_stride(Pipe *pipe)
{
	uint32 stride = 1;
	if (pipe != NULL && pipe->Interval() > 1)
		stride = 1u << (pipe->Interval() - 1);
	return stride > 8 ? 8 : stride;
}


status_t
EHCI::SubmitIsochronous(Transfer *transfer)
{
	Pipe *pipe = transfer->TransferPipe();
	if (pipe->Speed() != USB_SPEED_HIGHSPEED) {
		// a full-speed endpoint behind a high-speed hub: siTDs
		return SubmitSplitIsochronous(transfer);
	}

	bool directionIn = (pipe->Direction() == Pipe::In);
	usb_isochronous_data *isochronousData = transfer->IsochronousData();
	size_t packetSize = transfer->DataLength();

	// The stack refuses these (IsochronousPipe::QueueIsochronous()); here
	// they would be a division by zero, and packets of no bytes, which the
	// loop below never finishes with.
	if (isochronousData->packet_count == 0
		|| packetSize < isochronousData->packet_count) {
		return B_BAD_VALUE;
	}

#ifdef TRACE_USB
	size_t restSize = packetSize % isochronousData->packet_count;
#endif
	packetSize /= isochronousData->packet_count;
	uint16 currentFrame;

	// A high bandwidth endpoint moves up to three packets in a microframe:
	// that is what one of its iTD transactions may carry.
	const size_t maxTransactionSize
		= pipe->MaxPacketSize() * (pipe->MaxBurst() + 1);
	if (packetSize > maxTransactionSize) {
		TRACE_ERROR("isochronous packetSize %" B_PRIuSIZE " is bigger than "
			"the %" B_PRIuSIZE " bytes the pipe moves in a microframe\n",
			packetSize, maxTransactionSize);
		return B_BAD_VALUE;
	}

	// Honour the caller's per-packet request_length values instead of
	// flattening the transfer into packet_count equal slices. Variable-length
	// packets are how USB audio reaches a fractional data rate -- 44.1 kHz
	// over 1 ms service intervals is 44 frames in some packets and 45 in
	// others -- and slicing uniformly shifts the device's frame alignment on
	// every such transfer. The sizes are only trusted when they are
	// consistent: each within wMaxPacketSize, and together covering exactly
	// the data being sent. Anything else keeps the uniform behaviour.
	// OUT only: ReadIsochronousDescriptorChain() still walks the buffer in
	// uniform packetSize steps, so an IN transfer laid out by request_length
	// would be read back from the wrong offsets.
	const usb_iso_packet_descriptor *packetDescriptors
		= isochronousData->packet_descriptors;
	bool usePacketLengths = false;
	if (!directionIn && packetDescriptors != NULL) {
		size_t lengthSum = 0;
		size_t maxLength = 0;
		for (uint32 i = 0; i < isochronousData->packet_count; i++) {
			size_t length = packetDescriptors[i].request_length;
			lengthSum += length;
			if (length > maxLength)
				maxLength = length;
		}
		usePacketLengths = lengthSum == transfer->DataLength()
			&& lengthSum > 0 && maxLength <= pipe->MaxPacketSize();
	}

	status_t result = transfer->InitKernelAccess();
	if (result != B_OK)
		return result;

	// Ignore the fact that the last descriptor might need less bandwidth.
	// The overhead is not worthy.
	uint16 bandwidth = transfer->Bandwidth() / isochronousData->packet_count;

	TRACE("isochronous transfer descriptor bandwidth %d\n", bandwidth);

	// The following holds the list of transfer descriptor of the
	// isochronous request. It is used to quickly remove all the isochronous
	// descriptors from the frame list, as descriptors are not link to each
	// other in a queue like for every other transfer.
	// Size this by the descriptors the fill loop below will actually create,
	// not by packet_count. packetSize is an integer division, so a length that
	// is not a multiple of packet_count leaves a remainder that becomes one
	// extra short packet -- and with one packet per service interval that
	// extra packet needs an extra iTD. (Stock placed 8 packets per iTD, where
	// the spare slots absorbed it.)
	const uint32 packetsPerItd = 8 / itd_slot_stride(pipe);
	const size_t packetsNeeded = packetSize > 0
		? (transfer->DataLength() + packetSize - 1) / packetSize
		: isochronousData->packet_count;
	const uint32 itdCount
		= (uint32)((packetsNeeded + packetsPerItd - 1) / packetsPerItd);

	ehci_itd **isoRequest
		= new(std::nothrow) ehci_itd *[itdCount];
	if (isoRequest == NULL) {
		TRACE("failed to create isoRequest array!\n");
		return B_NO_MEMORY;
	}

	TRACE("isochronous submitted size=%" B_PRIuSIZE " bytes, TDs=%" B_PRIu32
		", maxPacketSize=%" B_PRIuSIZE ", packetSize=%" B_PRIuSIZE
		", restSize=%" B_PRIuSIZE "\n", transfer->DataLength(),
		isochronousData->packet_count, pipe->MaxPacketSize(), packetSize,
		restSize);

	// Find the entry where to start inserting the first Isochronous descriptor
	if ((isochronousData->flags & USB_ISO_ASAP) != 0 ||
		isochronousData->starting_frame_number == NULL) {

		// Chain off this pipe's previous transfer, if it is still queued.
		//
		// The frame a new transfer would start at: one frame more than the
		// threshold, because the descriptors are linked after this read,
		// and a controller that caches a whole frame (IST) had often fetched
		// the first one's frame already, so its first packet never ran (a
		// fifth of a microphone's transactions on an AC100, whose transfers
		// are four packets).
		uint32 frameIndex = ReadOpReg(EHCI_FRINDEX);
		uint32 now = (frameIndex / 8) & (EHCI_FRAMELIST_ENTRIES_COUNT - 1);
		uint32 firstFree = ((frameIndex + fThreshold) / 8 + 1)
			& (EHCI_FRAMELIST_ENTRIES_COUNT - 1);
		TRACE("threshold: %" B_PRIu32 "\n", fThreshold);

		int32 anchor = -1;
		if (LockIsochronous()) {
			anchor = GetIsoAnchor(pipe);
			UnlockIsochronous();
		}
		if (anchor != -1) {
			// The anchor must not be before the frame a new transfer would
			// start at. A transfer queued after its predecessor's last frame
			// had passed was linked into frames the controller had left: its
			// first descriptors stayed active, were not seen by the
			// finisher, which only looks a few frames back, and ran a whole
			// frame list later into the buffer of a transfer that was long
			// finished.
			// Frames are counted modulo the whole frame list, so a transfer
			// queued up to a virtual frame list ahead (128 ms; a sound card
			// keeps about 100 ms queued) is not mistaken for one whose
			// frames have passed.
			uint32 ahead = ((uint32)anchor - now)
				& (EHCI_FRAMELIST_ENTRIES_COUNT - 1);
			uint32 margin = (firstFree - now)
				& (EHCI_FRAMELIST_ENTRIES_COUNT - 1);
			if (ahead < margin || ahead >= EHCI_VFRAMELIST_ENTRIES_COUNT)
				anchor = -1;
		}

		// find the first available frame with enough bandwidth.
		// This should always be the case, as defining the starting frame
		// number in the driver makes no sense for many reason, one of which
		// is that frame numbers value are host controller specific, and the
		// driver does not know which host controller is running.
		if (anchor != -1)
			currentFrame = anchor;
		else
			currentFrame = firstFree;
	} else {
		// Find out if the frame number specified has enough bandwidth,
		// otherwise find the first next available frame with enough bandwidth
		currentFrame = *isochronousData->starting_frame_number
			& (EHCI_FRAMELIST_ENTRIES_COUNT - 1);
	}

	// currentFrame counts frames modulo the whole frame list, so the anchor
	// it leaves tells which turn of the controller the transfer belongs to;
	// only the virtual frame list's tables are indexed modulo their size.

	TRACE("isochronous starting frame=%d\n", currentFrame);

	uint16 itdIndex = 0;
	size_t dataLength = transfer->DataLength();

	// The descriptors (itdCount, see above) before any of them is linked:
	// one that cannot be allocated then leaves nothing to take back.
	for (size_t i = 0; i < itdCount; i++) {
		isoRequest[i] = CreateItdDescriptor();
		if (isoRequest[i] == NULL) {
			while (i-- > 0)
				FreeDescriptor(isoRequest[i]);
			delete[] isoRequest;
			return B_NO_MEMORY;
		}
	}

	void* bufferLog;
	phys_addr_t bufferPhy;
	if (AllocateChunk(&bufferLog, &bufferPhy, dataLength) != B_OK) {
		TRACE_ERROR("unable to allocate itd buffer\n");
		for (size_t i = 0; i < itdCount; i++)
			FreeDescriptor(isoRequest[i]);
		delete[] isoRequest;
		return B_NO_MEMORY;
	}

	// An IN buffer is not cleared: ReadIsochronousDescriptorChain() copies
	// only the bytes the controller reports it stored. On ARM the pool is
	// mapped uncached, where clearing cost about 5 ms per MB (a webcam
	// queues 92 KB transfers for 10 KB of data).
	if (!directionIn) {
		// The iTDs point only at this buffer: copy the caller's payload in
		// before any of them goes live. (The vectors may be user memory,
		// with usb_raw.)
		result = transfer->PrepareKernelAccess();
		if (result == B_OK) {
			result = _CopyIsochronousData(transfer, 0, bufferLog, dataLength,
				false);
		}
		if (result != B_OK) {
			TRACE_ERROR("failed to copy isochronous out data: %s\n",
				strerror(result));
			FreeChunk(bufferLog, bufferPhy, dataLength);
			for (size_t i = 0; i < itdCount; i++)
				FreeDescriptor(isoRequest[i]);
			delete[] isoRequest;
			return result;
		}
	}

	phys_addr_t currentPhy = bufferPhy;
	// Place one packet per SERVICE INTERVAL rather than one per microframe. An
	// iTD spans 8 microframes, so an endpoint with bInterval 4 (2^3 = 8
	// microframes = 1 ms) gets a single packet in slot 0 and its next packet
	// goes in the next frame-list frame. Filling all 8 slots regardless hands
	// such a device eight packets per service interval and leaves its clock
	// recovery to reassemble them. bInterval 0 or 1 keeps all 8 slots, which is
	// byte-identical to the previous behaviour.
	uint32 uframeStride = itd_slot_stride(pipe);
	uint32 frameStride = 1;
	if (pipe->Interval() > 1 && (1u << (pipe->Interval() - 1)) > 8) {
		// Longer than one frame-list frame: one packet per iTD, and whole
		// frames are skipped between descriptors.
		frameStride = (1u << (pipe->Interval() - 1)) / 8;
	}

	uint32 frameCount = 0;
	uint32 packetIndex = 0;
	while (dataLength > 0 && itdIndex < itdCount) {
		ehci_itd* itd = isoRequest[itdIndex++];
		uint16 pg = 0;
		itd->buffer_phy[pg] = currentPhy & 0xfffff000;
		uint32 offset = currentPhy & 0xfff;
		TRACE("isochronous created itd, filling it with phy %" B_PRIxPHYSADDR
			"\n", currentPhy);
		for (int32 i = 0; i < 8 && dataLength > 0;
				i += (int32)uframeStride) {
			size_t length = usePacketLengths
				&& packetIndex < isochronousData->packet_count
				? min_c(dataLength,
					(size_t)packetDescriptors[packetIndex].request_length)
				: min_c(dataLength, packetSize);
			packetIndex++;
			itd->token[i] = EHCI_ITD_STATUS(EHCI_ITD_STATUS_ACTIVE)
				| EHCI_ITD_TLENGTH(length) | EHCI_ITD_PG(pg) | EHCI_ITD_TOFFSET(offset);
			itd->last_token = i;
			TRACE("isochronous filled slot %" B_PRId32 " 0x%" B_PRIx32 "\n", i,
				itd->token[i]);
			dataLength -= length;
			offset += length;
			if (offset > 0xfff && pg < 6) {
				// The packet runs into the next page, and the controller
				// continues it at the next page pointer. That holds for the
				// transfer's last packet as well: leaving its pointer unset
				// sent the end of that packet to physical address 0, over
				// whatever the kernel keeps there.
				itd->buffer_phy[pg + 1]
					= (currentPhy + B_PAGE_SIZE) & 0xfffff000;
			}
			if (dataLength > 0 && offset > 0xfff) {
				offset -= B_PAGE_SIZE;
				currentPhy += B_PAGE_SIZE;
				pg++;
			}
			if (dataLength <= 0)
				itd->token[i] |= EHCI_ITD_IOC;
		}

		currentPhy += (offset & 0xfff) - (currentPhy & 0xfff);

		itd->buffer_phy[0] |= EHCI_ITD_ENDPOINT(pipe->EndpointAddress())
			| EHCI_ITD_ADDRESS(pipe->DeviceAddress());
		itd->buffer_phy[1] |= EHCI_ITD_MAXPACKETSIZE(pipe->MaxPacketSize())
				| EHCI_ITD_DIR(directionIn);
		itd->buffer_phy[2] |= EHCI_ITD_MUL(pipe->MaxBurst() + 1);

		TRACE("isochronous filled itd buffer_phy[0,1,2] 0x%" B_PRIx32 ", 0x%"
			B_PRIx32 " 0x%" B_PRIx32 "\n",
			itd->buffer_phy[0], itd->buffer_phy[1], itd->buffer_phy[2]);

		if (!LockIsochronous())
			continue;
		uint16 virtualFrame
			= currentFrame & (EHCI_VFRAMELIST_ENTRIES_COUNT - 1);
		itd->frame = virtualFrame;
		LinkITDescriptors(itd, &fItdEntries[virtualFrame]);
		UnlockIsochronous();
		fFrameBandwidth[virtualFrame] -= bandwidth;
		currentFrame = (currentFrame + frameStride)
			& (EHCI_FRAMELIST_ENTRIES_COUNT - 1);
		frameCount++;
	}

	TRACE("isochronous filled itds count %d\n", itdIndex);

	// (the count is exact; should the data run out early, the descriptors
	// left over are not linked)
	for (uint32 i = itdIndex; i < itdCount; i++)
		FreeDescriptor(isoRequest[i]);

	// Add transfer to the list
	result = AddPendingIsochronousTransfer(transfer, isoRequest,
		itdIndex - 1, directionIn, bufferPhy, bufferLog,
		transfer->DataLength());
	if (result != B_OK) {
		TRACE_ERROR("failed to add pending isochronous transfer\n");
		for (uint32 i = 0; i < itdIndex; i++)
			FreeDescriptor(isoRequest[i]);
		delete[] isoRequest;
		return result;
	}

	TRACE("appended isochronous transfer by starting at frame number %d\n",
		currentFrame);
	// currentFrame already names the first frame this transfer did not use:
	// the fill loop advances it after linking each descriptor. Stock added a
	// further +1 here, which left one idle frame between consecutive
	// transfers. That was invisible while every transfer was packed eight
	// packets to an iTD and spanned only a few frames, but once packets are
	// placed one per service interval a transfer spans exactly as many frames
	// as it has packets, and the extra frame becomes a permanent rate error:
	// 20 ms of audio delivered every 21 ms, i.e. 44.1 kHz played at 42 kHz.
	if (LockIsochronous()) {
		SetIsoAnchor(pipe, currentFrame);
		UnlockIsochronous();
	}

	// Wake up the isochronous finisher thread
	release_sem_etc(fFinishIsochronousTransfersSem, 1 /*frameCount*/,
		B_DO_NOT_RESCHEDULE);

	return B_OK;
}


isochronous_transfer_data *
EHCI::FindIsochronousTransfer(ehci_itd *itd)
{
	// Simply check every last descriptor of the isochronous transfer list
	isochronous_transfer_data *transfer = fFirstIsochronousTransfer;
	if (transfer) {
		while (transfer->descriptors[transfer->last_to_process]
			!= itd) {
			transfer = transfer->link;
			if (!transfer)
				break;
		}
	}
	return transfer;
}


// #pragma mark - split isochronous transfers


/*	Full-speed isochronous endpoints behind a high-speed hub (EHCI 4.12.3).
	Each packet is one siTD in the frame it goes out in. A pipe books one
	slot of the hub's TT (a frame phase and start microframe, with the S- and
	C-masks of ehci_split_iso.h) when its first transfer comes, and keeps it
	until the pipe goes away; its transfers then follow each other frame by
	frame. The frame list has EHCI_VFRAMELIST_ENTRIES_COUNT (128) distinct
	frames, so everything queued has to be less than that far ahead.

	The finisher retires the frames the controller has finished (unlinks
	their siTDs) and completes a transfer when its last frame is retired.
*/


// The full-/low-speed interrupt queue heads start-split in microframe 0
// (LinkInterruptQueueHead()) without booking the TT; keep that microframe
// for them.
static const uint16 kSplitInterruptReserve = 125;

static_assert(sizeof(sitd_entry) == 64, "siTD frame list entries");


uint32
EHCI::_CurrentFrame()
{
	return (ReadOpReg(EHCI_FRINDEX) >> 3) & (EHCI_VFRAMELIST_ENTRIES_COUNT - 1);
}


ehci_split_stream *
EHCI::_SplitStream(Pipe *pipe, status_t *_status)
{
	// called with the isochronous lock held
	ehci_split_stream *stream = (ehci_split_stream *)pipe->ControllerCookie();
	if (stream != NULL)
		return stream;

	bool in = pipe->Direction() == Pipe::In;
	size_t maxPacketSize = pipe->MaxPacketSize();
	*_status = B_NOT_SUPPORTED;

	if (pipe->Speed() != USB_SPEED_FULLSPEED) {
		TRACE_ERROR("split isochronous: low-speed endpoint %u of device %d "
			"(USB has no low-speed isochronous transfers)\n",
			pipe->EndpointAddress(), pipe->DeviceAddress());
		return NULL;
	}
	if (pipe->HubAddress() <= 0) {
		TRACE_ERROR("split isochronous: endpoint %u of device %d is not "
			"behind a high-speed hub\n", pipe->EndpointAddress(),
			pipe->DeviceAddress());
		return NULL;
	}

	// full-speed bInterval: 2^(bInterval - 1) frames; the frame list holds
	// at most EHCI_VFRAMELIST_ENTRIES_COUNT frames
	uint32 interval = pipe->Interval() == 0 ? 1 : pipe->Interval();
	if (interval > 8) {
		TRACE_ERROR("split isochronous: endpoint %u of device %d: bInterval "
			"%" B_PRIu32 " is over %d frames\n", pipe->EndpointAddress(),
			pipe->DeviceAddress(), interval, EHCI_VFRAMELIST_ENTRIES_COUNT);
		return NULL;
	}
	uint32 period = 1 << (interval - 1);

	int32 index = -1;
	for (int32 i = 0; i < (int32)B_COUNT_OF(fSplitBudget); i++) {
		if (fSplitBudget[i].tt == 0) {
			index = i;
			break;
		}
	}

	// The TT is keyed by the hub alone: that is right for single-TT hubs
	// and books too much, never too little, for multi-TT ones.
	ehci_split::budget_entry candidate;
	if (index < 0
		|| !ehci_split::budget_for((uint32)pipe->HubAddress(), in,
			maxPacketSize, period, candidate)
		|| !ehci_split::find_slot(fSplitBudget, B_COUNT_OF(fSplitBudget),
			kSplitInterruptReserve, in, maxPacketSize, candidate)) {
		TRACE_ERROR("split isochronous: no bandwidth on the TT of hub %d for "
			"%s endpoint %u of device %d (%" B_PRIuSIZE " bytes every %"
			B_PRIu32 " ms)\n", pipe->HubAddress(), in ? "IN" : "OUT",
			pipe->EndpointAddress(), pipe->DeviceAddress(), maxPacketSize,
			period);
		*_status = B_DEV_RESOURCE_CONFLICT;
		return NULL;
	}

	stream = new(std::nothrow) ehci_split_stream;
	if (stream == NULL) {
		*_status = B_NO_MEMORY;
		return NULL;
	}

	fSplitBudget[index] = candidate;
	stream->budget_index = index;
	stream->endpoint = ehci_split::sitd_endpoint(in, pipe->HubPort(),
		pipe->HubAddress(), pipe->EndpointAddress(), pipe->DeviceAddress());
	stream->schedule = ehci_split::sitd_schedule(candidate.sMask,
		candidate.cMask);
	stream->period = period;
	stream->phase = candidate.phase;
	stream->max_packet_size = maxPacketSize;
	stream->next_frame = -1;
	stream->queued = 0;
	pipe->SetControllerCookie(stream);

	TRACE_ALWAYS("split isochronous %s endpoint %u of device %d, hub %d port "
		"%u: %" B_PRIuSIZE " bytes every %" B_PRIu32 " ms, frame phase %u, "
		"S-mask %#x C-mask %#x, %u us of the TT\n", in ? "IN" : "OUT",
		pipe->EndpointAddress(), pipe->DeviceAddress(), pipe->HubAddress(),
		pipe->HubPort(), maxPacketSize, period, candidate.phase,
		candidate.sMask, candidate.cMask, candidate.ttMicroseconds);

	*_status = B_OK;
	return stream;
}


void
EHCI::_FreeSplitStream(Pipe *pipe)
{
	if (!LockIsochronous())
		return;

	ehci_split_stream *stream = (ehci_split_stream *)pipe->ControllerCookie();
	if (stream != NULL) {
		if (stream->queued != 0) {
			TRACE_ERROR("split isochronous: pipe %p freed with %" B_PRIu32
				" transfers queued\n", pipe, stream->queued);
		}
		fSplitBudget[stream->budget_index].tt = 0;
		pipe->SetControllerCookie(NULL);
		delete stream;
	}

	UnlockIsochronous();
}


status_t
EHCI::SubmitSplitIsochronous(Transfer *transfer)
{
	Pipe *pipe = transfer->TransferPipe();
	bool directionIn = pipe->Direction() == Pipe::In;
	usb_isochronous_data *isochronousData = transfer->IsochronousData();
	uint32 packetCount = isochronousData->packet_count;
	size_t dataLength = transfer->DataLength();

	if (packetCount == 0 || packetCount > EHCI_VFRAMELIST_ENTRIES_COUNT
		|| dataLength == 0) {
		return B_BAD_VALUE;
	}

	status_t result = transfer->InitKernelAccess();
	if (result != B_OK)
		return result;

	if (!LockIsochronous())
		return B_ERROR;
	ehci_split_stream *stream = _SplitStream(pipe, &result);
	UnlockIsochronous();
	if (stream == NULL)
		return result;

	isochronous_transfer_data *data
		= new(std::nothrow) isochronous_transfer_data;
	if (data == NULL)
		return B_NO_MEMORY;
	memset(data, 0, sizeof(isochronous_transfer_data));
	data->transfer = transfer;
	data->incoming = directionIn;
	data->is_active = true;
	data->packet_count = packetCount;
	data->stream = stream;

	data->packet_lengths = new(std::nothrow) uint16[packetCount];
	data->split_descriptors = new(std::nothrow) ehci_sitd *[packetCount];
	if (data->packet_lengths == NULL || data->split_descriptors == NULL) {
		_FreeSplitTransfer(data);
		return B_NO_MEMORY;
	}
	memset(data->split_descriptors, 0, sizeof(ehci_sitd *) * packetCount);

	// The packets are the client's request lengths when they add up to the
	// data; otherwise the data is split evenly (what the iTD path does).
	size_t requested = 0;
	bool useRequests = true;
	for (uint32 i = 0; i < packetCount; i++) {
		int32 length = isochronousData->packet_descriptors[i].request_length;
		if (length < 0) {
			useRequests = false;
			break;
		}
		requested += length;
	}
	if (requested != dataLength)
		useRequests = false;

	for (uint32 i = 0; i < packetCount; i++) {
		size_t length;
		if (useRequests)
			length = isochronousData->packet_descriptors[i].request_length;
		else {
			length = dataLength / packetCount
				+ (i < dataLength % packetCount ? 1 : 0);
		}
		if (length > stream->max_packet_size) {
			TRACE_ERROR("split isochronous: packet %" B_PRIu32 " of %"
				B_PRIuSIZE " bytes, the endpoint takes %u\n", i, length,
				stream->max_packet_size);
			_FreeSplitTransfer(data);
			return B_BAD_VALUE;
		}
		data->packet_lengths[i] = length;
	}

	phys_addr_t bufferPhy;
	if (AllocateChunk(&data->buffer_log, &bufferPhy, dataLength) != B_OK) {
		TRACE_ERROR("split isochronous: no buffer for %" B_PRIuSIZE
			" bytes\n", dataLength);
		_FreeSplitTransfer(data);
		return B_NO_MEMORY;
	}
	data->buffer_phy = bufferPhy;
	data->buffer_size = dataLength;

	if (directionIn)
		memset(data->buffer_log, 0, dataLength);
	else {
		result = transfer->PrepareKernelAccess();
		if (result == B_OK) {
			result = _CopyIsochronousData(transfer, 0, data->buffer_log,
				dataLength, false);
		}
		if (result != B_OK) {
			_FreeSplitTransfer(data);
			return result;
		}
	}

	size_t offset = 0;
	for (uint32 i = 0; i < packetCount; i++) {
		ehci_sitd *sitd = CreateSitdDescriptor();
		if (sitd == NULL) {
			_FreeSplitTransfer(data);
			return B_NO_MEMORY;
		}
		data->split_descriptors[i] = sitd;

		uint32 length = data->packet_lengths[i];
		uint32 physical = (uint32)(bufferPhy + offset);
		sitd->endpoint = stream->endpoint;
		sitd->schedule = stream->schedule;
		sitd->transfer = ehci_split::sitd_transfer(length,
			i == packetCount - 1);
		sitd->buffer_phy[0] = ehci_split::sitd_buffer0(physical);
		sitd->buffer_phy[1] = ehci_split::sitd_buffer1(physical, length,
			directionIn);
		// complete-splits never wrap into the next frame (masks_at())
		sitd->back_phy = EHCI_ITEM_TERMINATE;
		sitd->ext_buffer_phy[0] = 0;
		sitd->ext_buffer_phy[1] = 0;
		offset += length;
	}

	if (!LockIsochronous()) {
		_FreeSplitTransfer(data);
		return B_ERROR;
	}

	uint32 now = _CurrentFrame();
	if (fFirstSplitTransfer == NULL)
		fSplitRetireFrame = now;

	// Frames from fSplitRetireFrame up to now are not retired yet, so the
	// schedule must stay short of them. The first frame has to be past the
	// controller's isochronous scheduling threshold.
	uint32 lag = (now - fSplitRetireFrame) & (EHCI_VFRAMELIST_ENTRIES_COUNT - 1);
	uint32 horizon = EHCI_VFRAMELIST_ENTRIES_COUNT - lag - 2;
	uint32 lead = (fThreshold + 7) / 8 + 2;

	uint32 start = 0;
	bool continued = false;
	if (stream->queued > 0 && stream->next_frame >= 0) {
		uint32 ahead = (stream->next_frame - now)
			& (EHCI_VFRAMELIST_ENTRIES_COUNT - 1);
		if (ahead >= lead && ahead < horizon) {
			start = stream->next_frame;
			continued = true;
		}
	}
	if (!continued) {
		// a new start (or the stream ran dry): the first frame of the
		// booked phase after the threshold
		start = (now + lead) & (EHCI_VFRAMELIST_ENTRIES_COUNT - 1);
		uint32 misalignment = (start - stream->phase) & (stream->period - 1);
		if (misalignment != 0) {
			start = (start + stream->period - misalignment)
				& (EHCI_VFRAMELIST_ENTRIES_COUNT - 1);
		}
	}

	uint32 span = (packetCount - 1) * stream->period;
	uint32 first = (start - now) & (EHCI_VFRAMELIST_ENTRIES_COUNT - 1);
	if (first + span >= horizon) {
		UnlockIsochronous();
		TRACE_ERROR("split isochronous: %" B_PRIu32 " packets from %" B_PRIu32
			" frames ahead do not fit in the %" B_PRIu32 " frames that can be "
			"scheduled\n", packetCount, first, horizon);
		_FreeSplitTransfer(data);
		return B_BUSY;
	}

	for (uint32 i = 0; i < packetCount; i++) {
		uint32 frame = (start + i * stream->period)
			& (EHCI_VFRAMELIST_ENTRIES_COUNT - 1);
		LinkSITDescriptors(data->split_descriptors[i], &fSitdEntries[frame]);
	}

	data->last_frame = (start + span) & (EHCI_VFRAMELIST_ENTRIES_COUNT - 1);
	stream->next_frame = (start + span + stream->period)
		& (EHCI_VFRAMELIST_ENTRIES_COUNT - 1);
	stream->queued++;

	if (fLastSplitTransfer != NULL)
		fLastSplitTransfer->link = data;
	else
		fFirstSplitTransfer = data;
	fLastSplitTransfer = data;

	if (isochronousData->starting_frame_number != NULL)
		*isochronousData->starting_frame_number = start;

	UnlockIsochronous();

	TRACE("split isochronous: %" B_PRIu32 " packets, frames %" B_PRIu32
		"..%" B_PRIu32 " (now %" B_PRIu32 ")\n", packetCount, start,
		data->last_frame, now);

	release_sem_etc(fFinishSplitSem, 1, B_DO_NOT_RESCHEDULE);
	return B_OK;
}


void
EHCI::_RetireSplitFrame(uint32 frame, isochronous_transfer_data **_done)
{
	// Called with the isochronous lock held, for a frame the controller has
	// finished: none of its siTDs is in use any more.
	ehci_sitd *sitd = fSitdEntries[frame];
	while (sitd->prev != NULL) {
		ehci_sitd *previous = sitd->prev;
		UnlinkSITDescriptors(sitd, &fSitdEntries[frame]);

		// The transfer is done with its last packet.
		isochronous_transfer_data *last = NULL;
		for (isochronous_transfer_data *transfer = fFirstSplitTransfer;
				transfer != NULL; last = transfer, transfer = transfer->link) {
			if (transfer->split_descriptors[transfer->packet_count - 1]
					!= sitd) {
				continue;
			}

			if (last != NULL)
				last->link = transfer->link;
			else
				fFirstSplitTransfer = transfer->link;
			if (transfer == fLastSplitTransfer)
				fLastSplitTransfer = last;
			transfer->link = NULL;

			_CompleteSplitTransfer(transfer);

			while (*_done != NULL)
				_done = &(*_done)->link;
			*_done = transfer;
			break;
		}

		sitd = previous;
	}
}


void
EHCI::_CompleteSplitTransfer(isochronous_transfer_data *transfer)
{
	// Called with the isochronous lock held. A canceled transfer's client
	// may have freed its buffers and packet descriptors already.
	usb_isochronous_data *isochronousData
		= transfer->transfer->IsochronousData();
	bool active = transfer->is_active;
	bool copy = false;
	if (active && transfer->incoming)
		copy = transfer->transfer->PrepareKernelAccess() == B_OK;

	size_t offset = 0;
	size_t total = 0;
	for (uint32 i = 0; i < transfer->packet_count; i++) {
		ehci_sitd *sitd = transfer->split_descriptors[i];
		uint32 state = *(volatile uint32 *)&sitd->transfer;
		uint32 length = transfer->packet_lengths[i];
		uint32 remaining = ehci_split::sitd_remaining(state);
		size_t actual = remaining <= length ? length - remaining : 0;

		status_t status = B_OK;
		if ((state & ehci_split::kSitdStatusActive) != 0) {
			// the controller never got to it (scheduled too late)
			status = B_DEV_TOO_LATE;
		} else if ((state & ehci_split::kSitdStatusMissed) != 0)
			status = B_DEV_TOO_LATE;
		else if ((state & ehci_split::kSitdStatusBabble) != 0)
			status = B_DEV_DATA_OVERRUN;
		else if ((state & ehci_split::kSitdStatusBuffer) != 0)
			status = transfer->incoming ? B_DEV_FIFO_OVERRUN : B_DEV_FIFO_UNDERRUN;
		else if ((state & (ehci_split::kSitdStatusTransaction
				| ehci_split::kSitdStatusERR)) != 0) {
			status = B_DEV_CRC_ERROR;
		}
		if (status != B_OK)
			actual = 0;

		if (active) {
			isochronousData->packet_descriptors[i].actual_length = actual;
			isochronousData->packet_descriptors[i].status = status;
			if (copy && actual > 0) {
				_CopyIsochronousData(transfer->transfer, offset,
					(uint8 *)transfer->buffer_log + offset, actual, true);
			}
		}

		if (status != B_OK) {
			TRACE("split isochronous: packet %" B_PRIu32 " state %#" B_PRIx32
				"\n", i, state);
		}

		total += actual;
		offset += length;
	}

	transfer->actual_length = total;
	transfer->stream->queued--;
}


void
EHCI::_FreeSplitTransfer(isochronous_transfer_data *transfer)
{
	if (transfer->split_descriptors != NULL) {
		for (uint32 i = 0; i < transfer->packet_count; i++)
			FreeDescriptor(transfer->split_descriptors[i]);
	}
	if (transfer->buffer_log != NULL) {
		FreeChunk(transfer->buffer_log, (phys_addr_t)transfer->buffer_phy,
			transfer->buffer_size);
	}
	delete[] transfer->split_descriptors;
	delete[] transfer->packet_lengths;
	delete transfer;
}


int32
EHCI::FinishSplitIsochronousThread(void *data)
{
	((EHCI *)data)->FinishSplitIsochronousTransfers();
	return B_OK;
}


void
EHCI::FinishSplitIsochronousTransfers()
{
	bigtime_t timeout = B_INFINITE_TIMEOUT;
	while (!fStopThreads) {
		status_t status = acquire_sem_etc(fFinishSplitSem, 1,
			timeout == B_INFINITE_TIMEOUT ? 0 : B_RELATIVE_TIMEOUT, timeout);
		if (status != B_OK && status != B_TIMED_OUT && status != B_INTERRUPTED)
			return;
		if (fStopThreads)
			return;

		int32 count = 0;
		if (get_sem_count(fFinishSplitSem, &count) == B_OK && count > 0)
			acquire_sem_etc(fFinishSplitSem, count, B_RELATIVE_TIMEOUT, 0);

		if (!LockIsochronous())
			return;

		// Retire the frames the controller has finished. One more frame of
		// margin for controllers that cache a frame of isochronous work.
		isochronous_transfer_data *done = NULL;
		uint32 now = _CurrentFrame();
		while (fFirstSplitTransfer != NULL
			&& ((now - fSplitRetireFrame)
				& (EHCI_VFRAMELIST_ENTRIES_COUNT - 1)) > 1) {
			_RetireSplitFrame(fSplitRetireFrame, &done);
			fSplitRetireFrame = (fSplitRetireFrame + 1)
				& (EHCI_VFRAMELIST_ENTRIES_COUNT - 1);
		}

		// Come back when the next transfer ends, and at least every few
		// frames so that new transfers keep most of the frame list.
		timeout = B_INFINITE_TIMEOUT;
		if (fFirstSplitTransfer != NULL) {
			uint32 frames = 4;
			for (isochronous_transfer_data *transfer = fFirstSplitTransfer;
					transfer != NULL; transfer = transfer->link) {
				uint32 ahead = (transfer->last_frame - now)
					& (EHCI_VFRAMELIST_ENTRIES_COUNT - 1);
				if (ahead >= EHCI_VFRAMELIST_ENTRIES_COUNT - 8) {
					// already behind the controller
					ahead = 0;
				}
				if (ahead < frames)
					frames = ahead;
			}
			timeout = (frames + 2) * 1000;
		}

		UnlockIsochronous();

		// The callbacks may queue the next transfers.
		while (done != NULL) {
			isochronous_transfer_data *next = done->link;
			Transfer *transfer = done->transfer;
			if (done->is_active || done->notify_canceled) {
				transfer->Finished(done->is_active ? B_OK : B_CANCELED,
					done->actual_length);
			}
			delete transfer;
			_FreeSplitTransfer(done);
			done = next;
		}
	}
}


status_t
EHCI::_CopyIsochronousData(Transfer *transfer, size_t offset, void *buffer,
	size_t length, bool toTransfer)
{
	generic_io_vec *vector = transfer->Vector();
	size_t vectorCount = transfer->VectorCount();
	bool physical = transfer->IsPhysical();

	size_t index = 0;
	while (index < vectorCount && offset >= vector[index].length) {
		offset -= vector[index].length;
		index++;
	}

	uint8 *bytes = (uint8 *)buffer;
	while (length > 0 && index < vectorCount) {
		size_t chunk = min_c(length, vector[index].length - offset);
		status_t status;
		if (toTransfer) {
			status = generic_memcpy(vector[index].base + offset, physical,
				(generic_addr_t)bytes, false, chunk);
		} else {
			status = generic_memcpy((generic_addr_t)bytes, false,
				vector[index].base + offset, physical, chunk);
		}
		if (status != B_OK)
			return status;

		bytes += chunk;
		length -= chunk;
		offset = 0;
		index++;
	}

	return length == 0 ? B_OK : B_BAD_VALUE;
}


status_t
EHCI::NotifyPipeChange(Pipe *pipe, usb_change change)
{
	TRACE("pipe change %d for pipe %p\n", change, pipe);
	switch (change) {
		case USB_CHANGE_CREATED:
			// ToDo: we should create and keep a single queue head
			// for all transfers to/from this pipe
			break;

		case USB_CHANGE_DESTROYED: {
			// Only split isochronous pipes have a controller cookie here.
			// (Type() is no help: this runs from ~Pipe().) Their transfers
			// are gone, ~Pipe() waited for their references.
			if (pipe->ControllerCookie() != NULL)
				_FreeSplitStream(pipe);

			// A later pipe at the same address must not find this one's
			// anchor, nor should it take a slot of the table.
			if (LockIsochronous()) {
				ClearIsoAnchor(pipe);
				UnlockIsochronous();
			}
			break;
		}

		case USB_CHANGE_PIPE_POLICY_CHANGED: {
			// ToDo: for isochronous pipes we might need to adapt to new
			// pipe policy settings here
			break;
		}
	}

	return B_OK;
}


status_t
EHCI::GetPortStatus(uint8 index, usb_port_status *status)
{
	if (index >= fPortCount)
		return B_BAD_INDEX;

	status->status = status->change = 0;
	uint32 portStatus = ReadOpReg(EHCI_PORTSC + index * sizeof(uint32));

	// build the status
	if (portStatus & EHCI_PORTSC_CONNSTATUS)
		status->status |= PORT_STATUS_CONNECTION;
	if (portStatus & EHCI_PORTSC_ENABLE)
		status->status |= PORT_STATUS_ENABLE;
	if (portStatus & EHCI_PORTSC_ENABLE)
		status->status |= PORT_STATUS_HIGH_SPEED;
	if (portStatus & EHCI_PORTSC_OCACTIVE)
		status->status |= PORT_STATUS_OVER_CURRENT;
	if (portStatus & EHCI_PORTSC_PORTRESET)
		status->status |= PORT_STATUS_RESET;
	if (portStatus & EHCI_PORTSC_PORTPOWER)
		status->status |= PORT_STATUS_POWER;
	if (portStatus & EHCI_PORTSC_SUSPEND)
		status->status |= PORT_STATUS_SUSPEND;
	if (portStatus & EHCI_PORTSC_DMINUS)
		status->status |= PORT_STATUS_LOW_SPEED;

	// build the change
	if (portStatus & EHCI_PORTSC_CONNCHANGE)
		status->change |= PORT_STATUS_CONNECTION;
	if (portStatus & EHCI_PORTSC_ENABLECHANGE)
		status->change |= PORT_STATUS_ENABLE;
	if (portStatus & EHCI_PORTSC_OCCHANGE)
		status->change |= PORT_STATUS_OVER_CURRENT;

	// there are no bits to indicate suspend and reset change
	if (fPortResetChange & (1 << index))
		status->change |= PORT_STATUS_RESET;
	if (fPortSuspendChange & (1 << index))
		status->change |= PORT_STATUS_SUSPEND;

	return B_OK;
}


status_t
EHCI::SetPortFeature(uint8 index, uint16 feature)
{
	if (index >= fPortCount)
		return B_BAD_INDEX;

	uint32 portRegister = EHCI_PORTSC + index * sizeof(uint32);
	uint32 portStatus = ReadOpReg(portRegister) & EHCI_PORTSC_DATAMASK;

	switch (feature) {
		case PORT_SUSPEND:
			return SuspendPort(index);

		case PORT_RESET:
			return ResetPort(index);

		case PORT_POWER:
			WriteOpReg(portRegister, portStatus | EHCI_PORTSC_PORTPOWER);
			return B_OK;
	}

	return B_BAD_VALUE;
}


status_t
EHCI::ClearPortFeature(uint8 index, uint16 feature)
{
	if (index >= fPortCount)
		return B_BAD_INDEX;

	uint32 portRegister = EHCI_PORTSC + index * sizeof(uint32);
	uint32 portStatus = ReadOpReg(portRegister) & EHCI_PORTSC_DATAMASK;

	switch (feature) {
		case PORT_ENABLE:
			WriteOpReg(portRegister, portStatus & ~EHCI_PORTSC_ENABLE);
			return B_OK;

		case PORT_POWER:
			WriteOpReg(portRegister, portStatus & ~EHCI_PORTSC_PORTPOWER);
			return B_OK;

		case C_PORT_CONNECTION:
			WriteOpReg(portRegister, portStatus | EHCI_PORTSC_CONNCHANGE);
			return B_OK;

		case C_PORT_ENABLE:
			WriteOpReg(portRegister, portStatus | EHCI_PORTSC_ENABLECHANGE);
			return B_OK;

		case C_PORT_OVER_CURRENT:
			WriteOpReg(portRegister, portStatus | EHCI_PORTSC_OCCHANGE);
			return B_OK;

		case C_PORT_RESET:
			fPortResetChange &= ~(1 << index);
			return B_OK;

		case C_PORT_SUSPEND:
			fPortSuspendChange &= ~(1 << index);
			return B_OK;
	}

	return B_BAD_VALUE;
}


status_t
EHCI::ResetPort(uint8 index)
{
	TRACE("reset port %d\n", index);
	uint32 portRegister = EHCI_PORTSC + index * sizeof(uint32);
	uint32 portStatus = ReadOpReg(portRegister) & EHCI_PORTSC_DATAMASK;

	if (portStatus & EHCI_PORTSC_DMINUS) {
		TRACE_ALWAYS("lowspeed device connected, giving up port ownership\n");
		// there is a lowspeed device connected.
		// we give the ownership to a companion controller.
		WriteOpReg(portRegister, portStatus | EHCI_PORTSC_PORTOWNER);
		fPortResetChange |= (1 << index);
		// The device is now on a companion controller which this explore
		// pass may already have walked (UHCI sorts before EHCI in
		// fBusManagers on ICH-class chipsets), so without this it waits out a
		// full USB_DELAY_HUB_EXPLORE before anyone looks at it.
		fStack->TriggerExplore();
		return B_OK;
	}

	// enable reset signaling
	WriteOpReg(portRegister, (portStatus & ~EHCI_PORTSC_ENABLE)
		| EHCI_PORTSC_PORTRESET);
	snooze(50000);

	// disable reset signaling
	portStatus = ReadOpReg(portRegister) & EHCI_PORTSC_DATAMASK;
	WriteOpReg(portRegister, portStatus & ~EHCI_PORTSC_PORTRESET);
	snooze(2000);

	portStatus = ReadOpReg(portRegister) & EHCI_PORTSC_DATAMASK;
	if (portStatus & EHCI_PORTSC_PORTRESET) {
		TRACE_ERROR("port reset won't complete\n");
		return B_ERROR;
	}

	if ((portStatus & EHCI_PORTSC_ENABLE) == 0) {
		TRACE_ALWAYS("fullspeed device connected, giving up port ownership\n");
		// the port was not enabled, this means that no high speed device is
		// attached to this port. we give up ownership to a companion controler
		WriteOpReg(portRegister, portStatus | EHCI_PORTSC_PORTOWNER);
		// Same as the lowspeed path above: the device has just moved to a
		// companion controller that this explore pass has probably already
		// visited, so ask for another pass rather than letting it wait a full
		// second. Some devices do not survive that wait: a cold MidiSport 2x2
		// gives the host only ~780 ms after its warm re-attach before it
		// re-asserts DISCON.
		fStack->TriggerExplore();
	}

	fPortResetChange |= (1 << index);
	return B_OK;
}


status_t
EHCI::SuspendPort(uint8 index)
{
	uint32 portRegister = EHCI_PORTSC + index * sizeof(uint32);
	uint32 portStatus = ReadOpReg(portRegister) & EHCI_PORTSC_DATAMASK;
	WriteOpReg(portRegister, portStatus | EHCI_PORTSC_SUSPEND);
	fPortSuspendChange |= (1 << index);
	return B_OK;
}


status_t
EHCI::ControllerReset()
{
	// halt the controller first
	WriteOpReg(EHCI_USBCMD, 0);
	snooze(10000);

	// then reset it
	WriteOpReg(EHCI_USBCMD, EHCI_USBCMD_HCRESET);

	int32 tries = 5;
	while (ReadOpReg(EHCI_USBCMD) & EHCI_USBCMD_HCRESET) {
		snooze(10000);
		if (tries-- < 0)
			return B_ERROR;
	}

	return B_OK;
}


status_t
EHCI::LightReset()
{
	return B_ERROR;
}


int32
EHCI::InterruptHandler(void *data)
{
	return ((EHCI *)data)->Interrupt();
}


int32
EHCI::Interrupt()
{
	acquire_spinlock(&fInterruptLock);

	// check if any interrupt was generated
	uint32 status = ReadOpReg(EHCI_USBSTS) & EHCI_USBSTS_INTMASK;
	if ((status & fEnabledInterrupts) == 0) {
		if (status != 0) {
			TRACE("discarding not enabled interrupts 0x%08" B_PRIx32 "\n",
				status);
			WriteOpReg(EHCI_USBSTS, status);
		}

		release_spinlock(&fInterruptLock);
		return B_UNHANDLED_INTERRUPT;
	}

	bool asyncAdvance = false;
	bool finishTransfers = false;
	int32 result = B_HANDLED_INTERRUPT;

	if (status & EHCI_USBSTS_USBINT) {
		TRACE("transfer finished\n");
		result = B_INVOKE_SCHEDULER;
		finishTransfers = true;
	}

	if (status & EHCI_USBSTS_USBERRINT) {
		TRACE("transfer error\n");
		result = B_INVOKE_SCHEDULER;
		finishTransfers = true;
	}

	if (status & EHCI_USBSTS_FLROLLOVER)
		TRACE("frame list rollover\n");

	if (status & EHCI_USBSTS_PORTCHANGE)
		TRACE("port change detected\n");

	if (status & EHCI_USBSTS_INTONAA) {
		TRACE("interrupt on async advance\n");
		asyncAdvance = true;
		result = B_INVOKE_SCHEDULER;
	}

	if (status & EHCI_USBSTS_HOSTSYSERR)
		TRACE_ERROR("host system error!\n");

	WriteOpReg(EHCI_USBSTS, status);
	release_spinlock(&fInterruptLock);

	if (asyncAdvance)
		release_sem_etc(fAsyncAdvanceSem, 1, B_DO_NOT_RESCHEDULE);
	if (finishTransfers)
		release_sem_etc(fFinishTransfersSem, 1, B_DO_NOT_RESCHEDULE);

	return result;
}


int32
EHCI::InterruptPollThread(void *data)
{
	EHCI *ehci = (EHCI *)data;

	while (!ehci->fStopThreads) {
		// TODO: this could be handled much better by only polling when there
		// are actual transfers going on...
		snooze(1000);

		cpu_status status = disable_interrupts();
		ehci->Interrupt();
		restore_interrupts(status);
	}

	return 0;
}


status_t
EHCI::AddPendingTransfer(Transfer *transfer, ehci_qh *queueHead,
	ehci_qtd *dataDescriptor, bool directionIn)
{
	transfer_data *data = new(std::nothrow) transfer_data;
	if (!data)
		return B_NO_MEMORY;

	data->transfer = transfer;
	data->queue_head = queueHead;
	data->data_descriptor = dataDescriptor;
	data->incoming = directionIn;
	data->canceled = false;
	data->link = NULL;

	if (!Lock()) {
		delete data;
		return B_ERROR;
	}

	// We do not support queuing other transfers in tandem with a fragmented one.
	transfer_data *it = fFirstTransfer;
	while (it) {
		if (it->transfer && it->transfer->TransferPipe() == transfer->TransferPipe()
				&& it->transfer->IsFragmented()) {
			TRACE_ERROR("cannot submit transfer: a fragmented transfer is queued\n");

			Unlock();
			delete data;
			return B_DEV_RESOURCE_CONFLICT;
		}

		it = it->link;
	}

	if (fLastTransfer)
		fLastTransfer->link = data;
	else
		fFirstTransfer = data;

	fLastTransfer = data;
	Unlock();

	return B_OK;
}


status_t
EHCI::AddPendingIsochronousTransfer(Transfer *transfer, ehci_itd **isoRequest,
	uint32 lastIndex, bool directionIn, addr_t bufferPhy, void* bufferLog,
	size_t bufferSize)
{
	if (!transfer || !isoRequest)
		return B_BAD_VALUE;

	isochronous_transfer_data *data
		= new(std::nothrow) isochronous_transfer_data;
	if (!data)
		return B_NO_MEMORY;

	data->transfer = transfer;
	data->descriptors = isoRequest;
	data->last_to_process = lastIndex;
	data->incoming = directionIn;
	data->is_active = true;
	data->notify_canceled = false;
	data->link = NULL;
	data->buffer_phy = bufferPhy;
	data->buffer_log = bufferLog;
	data->buffer_size = bufferSize;

	// Put in the isochronous transfer list
	if (!LockIsochronous()) {
		delete data;
		return B_ERROR;
	}

	if (fLastIsochronousTransfer)
		fLastIsochronousTransfer->link = data;
	else if (!fFirstIsochronousTransfer)
		fFirstIsochronousTransfer = data;

	fLastIsochronousTransfer = data;
	UnlockIsochronous();
	return B_OK;
}


status_t
EHCI::CancelQueuedTransfers(Pipe *pipe, bool force)
{
	if ((pipe->Type() & USB_OBJECT_ISO_PIPE) != 0)
		return CancelQueuedIsochronousTransfers(pipe, force);

	if (!Lock())
		return B_ERROR;

	struct transfer_entry {
		Transfer *			transfer;
		transfer_entry *	next;
	};

	transfer_entry *list = NULL;
	transfer_data *current = fFirstTransfer;
	while (current) {
		if (current->transfer && current->transfer->TransferPipe() == pipe) {
			// clear the active bit so the descriptors are canceled
			ehci_qtd *descriptor = current->queue_head->element_log;
			while (descriptor) {
				descriptor->token &= ~EHCI_QTD_STATUS_ACTIVE;
				descriptor = descriptor->next_log;
			}

			transfer_entry *entry
				= (transfer_entry *)malloc(sizeof(transfer_entry));
			if (entry != NULL) {
				entry->transfer = current->transfer;
				current->transfer = NULL;
				entry->next = list;
				list = entry;
			}

			current->canceled = true;
		}

		current = current->link;
	}

	Unlock();

	while (list != NULL) {
		transfer_entry *next = list->next;

		// if the transfer is canceled by force, the one causing the
		// cancel is possibly not the one who initiated the transfer
		// and the callback is likely not safe anymore
		if (!force)
			list->transfer->Finished(B_CANCELED, 0);

		delete list->transfer;
		free(list);
		list = next;
	}

	// wait for any transfers that might have made it before canceling
	while (fProcessingPipe == pipe)
		snooze(1000);

	// notify the finisher so it can clean up the canceled transfers
	release_sem_etc(fFinishTransfersSem, 1, B_DO_NOT_RESCHEDULE);
	return B_OK;
}


status_t
EHCI::CancelQueuedIsochronousTransfers(Pipe *pipe, bool force)
{
	if (!LockIsochronous())
		return B_ERROR;
	bool found = false;
	isochronous_transfer_data *current = fFirstIsochronousTransfer;

	while (current) {
		if (current->transfer->TransferPipe() == pipe) {
			current->is_active = false;
			current->notify_canceled = !force;
			found = true;
		}

		current = current->link;
	}

	// Canceled split transfers stay in the schedule (their siTDs may be in
	// use) until the finisher retires their frames.
	bool foundSplit = false;
	for (current = fFirstSplitTransfer; current != NULL;
			current = current->link) {
		if (current->transfer->TransferPipe() == pipe) {
			current->is_active = false;
			current->notify_canceled = !force;
			foundSplit = true;
		}
	}

	UnlockIsochronous();
	if (found)
		release_sem_etc(fFinishIsochronousTransfersSem, 1,
			B_DO_NOT_RESCHEDULE);
	if (foundSplit)
		release_sem_etc(fFinishSplitSem, 1, B_DO_NOT_RESCHEDULE);
	return B_OK;
}


status_t
EHCI::CancelAllPendingTransfers()
{
	if (!Lock())
		return B_ERROR;

	transfer_data *transfer = fFirstTransfer;
	while (transfer) {
		transfer->transfer->Finished(B_CANCELED, 0);
		delete transfer->transfer;

		transfer_data *next = transfer->link;
		delete transfer;
		transfer = next;
	}

	fFirstTransfer = NULL;
	fLastTransfer = NULL;
	Unlock();
	return B_OK;
}


int32
EHCI::FinishThread(void *data)
{
	((EHCI *)data)->FinishTransfers();
	return B_OK;
}


void
EHCI::FinishTransfers()
{
	while (!fStopThreads) {
		if (acquire_sem(fFinishTransfersSem) != B_OK)
			continue;

		// eat up sems that have been released by multiple interrupts
		int32 semCount = 0;
		get_sem_count(fFinishTransfersSem, &semCount);
		if (semCount > 0) {
			acquire_sem_etc(fFinishTransfersSem, semCount, B_RELATIVE_TIMEOUT,
				0);
		}

		if (!Lock())
			continue;

		TRACE("finishing transfers\n");
		transfer_data *lastTransfer = NULL;
		transfer_data *transfer = fFirstTransfer;
		Unlock();

		while (transfer) {
			bool transferDone = false;
			ehci_qtd *descriptor = transfer->queue_head->element_log;
			status_t callbackStatus = B_OK;

			while (descriptor) {
				uint32 status = *(volatile uint32*)&descriptor->token;
				memory_full_barrier();
				if (status & EHCI_QTD_STATUS_ACTIVE) {
					// still in progress
					TRACE("qtd (0x%08" B_PRIx32 ") still active\n",
						descriptor->this_phy);
					break;
				}

				if (status & EHCI_QTD_STATUS_ERRMASK) {
					// a transfer error occured
					TRACE_ERROR("qtd (0x%" B_PRIx32 ") error: 0x%08" B_PRIx32
						"\n", descriptor->this_phy, status);

					uint8 errorCount = status >> EHCI_QTD_ERRCOUNT_SHIFT;
					errorCount &= EHCI_QTD_ERRCOUNT_MASK;
					if (errorCount == 0) {
						// the error counter counted down to zero, report why
						int32 reasons = 0;
						if (status & EHCI_QTD_STATUS_BUFFER) {
							callbackStatus = transfer->incoming
								? B_DEV_WRITE_ERROR : B_DEV_READ_ERROR;
							reasons++;
						}
						if (status & EHCI_QTD_STATUS_TERROR) {
							callbackStatus = B_DEV_CRC_ERROR;
							reasons++;
						}
						if ((transfer->queue_head->endpoint_chars
								& EHCI_QH_CHARS_EPS_HIGH) == 0) {
							// For full-/lowspeed endpoints the unused ping
							// state bit is used as another error bit, it is
							// unspecific however.
							if ((status & EHCI_QTD_STATUS_LS_ERR) != 0) {
								callbackStatus = B_DEV_STALLED;
								reasons++;
							}
						}

						if (reasons > 1)
							callbackStatus = B_DEV_MULTIPLE_ERRORS;
						else if (reasons == 0) {
							TRACE_ERROR("error counter counted down to zero "
								"but none of the error bits are set\n");
							callbackStatus = B_DEV_STALLED;
						}
					} else if (status & EHCI_QTD_STATUS_BABBLE) {
						// there is a babble condition
						callbackStatus = transfer->incoming
							? B_DEV_DATA_OVERRUN : B_DEV_DATA_UNDERRUN;
					} else {
						// if the error counter didn't count down to zero
						// and there was no babble, then this halt was caused
						// by a stall handshake
						callbackStatus = B_DEV_STALLED;
					}

					transferDone = true;
					break;
				}

				if (descriptor->next_phy & EHCI_ITEM_TERMINATE) {
					// we arrived at the last (stray) descriptor, we're done
					TRACE("qtd (0x%08" B_PRIx32 ") done\n",
						descriptor->this_phy);
					callbackStatus = B_OK;
					transferDone = true;
					break;
				}

				if (((status >> EHCI_QTD_PID_SHIFT) & EHCI_QTD_PID_MASK)
						== EHCI_QTD_PID_IN
					&& ((status >> EHCI_QTD_BYTES_SHIFT) & EHCI_QTD_BYTES_MASK)
						!= 0) {
					// a short packet condition existed on this descriptor,
					// follow the alternate next pointer if set
					if (descriptor->alt_next_log != NULL) {
						descriptor = descriptor->alt_next_log;
						continue;
					}

					// no alternate next, transfer is done
					callbackStatus = B_OK;
					transferDone = true;
					break;
				}

				descriptor = descriptor->next_log;
			}

			if (!transferDone) {
				lastTransfer = transfer;
				transfer = transfer->link;
				continue;
			}

			// remove the transfer from the list first so we are sure
			// it doesn't get canceled while we still process it
			transfer_data *next = transfer->link;
			if (Lock()) {
				if (lastTransfer)
					lastTransfer->link = transfer->link;

				if (transfer == fFirstTransfer)
					fFirstTransfer = transfer->link;
				if (transfer == fLastTransfer)
					fLastTransfer = lastTransfer;

				// store the currently processing pipe here so we can wait
				// in cancel if we are processing something on the target pipe
				if (!transfer->canceled)
					fProcessingPipe = transfer->transfer->TransferPipe();

				transfer->link = NULL;
				Unlock();
			}

			// if canceled the callback has already been called
			if (!transfer->canceled) {
				size_t actualLength = 0;

				if (callbackStatus == B_OK) {
					bool nextDataToggle = false;
					if (transfer->data_descriptor && transfer->incoming
							&& transfer->data_descriptor->buffer_log != NULL) {
						// data to read out
						generic_io_vec *vector = transfer->transfer->Vector();
						size_t vectorCount = transfer->transfer->VectorCount();
						callbackStatus = transfer->transfer->PrepareKernelAccess();
						if (callbackStatus == B_OK) {
							actualLength = ReadDescriptorChain(
								transfer->data_descriptor,
								vector, vectorCount, transfer->transfer->IsPhysical(),
								&nextDataToggle);
						}
					} else if (transfer->data_descriptor != NULL) {
						// calculate transfered length
						actualLength = ReadActualLength(
							transfer->data_descriptor, &nextDataToggle);
					}

					transfer->transfer->TransferPipe()->SetDataToggle(
						nextDataToggle);
				} else if (transfer->data_descriptor != NULL) {
					// The packets that went through before the error moved the
					// toggle on the device too: the next transfer, with a queue
					// head of its own, starts from the pipe's. Left behind, the
					// device took its first packet for a repeated one and threw
					// it away. A stall is different: clearing it resets both.
					bool nextDataToggle = false;
					size_t length = ReadActualLength(transfer->data_descriptor,
						&nextDataToggle);
					// what was sent; what came in was not copied out
					if (!transfer->incoming)
						actualLength = length;
					if (callbackStatus != B_DEV_STALLED) {
						transfer->transfer->TransferPipe()->SetDataToggle(
							nextDataToggle);
					}
				}

				if (callbackStatus == B_OK && transfer->transfer->IsFragmented()) {
					// this transfer may still have data left
					transfer->transfer->AdvanceByFragment(actualLength);
					if (transfer->transfer->FragmentLength() > 0) {
						FreeDescriptorChain(transfer->data_descriptor);
						// Should filling in the next fragment fail, the queue
						// head must not point to the chain just freed: it is
						// freed with the queue head.
						transfer->queue_head->element_log
							= transfer->queue_head->stray_log;
						transfer->data_descriptor = NULL;
						status_t result = FillQueueWithData(
							transfer->transfer,
							transfer->queue_head,
							&transfer->data_descriptor, NULL, true);

						if (result == B_OK && Lock()) {
							// reappend the transfer
							if (fLastTransfer)
								fLastTransfer->link = transfer;
							if (!fFirstTransfer)
								fFirstTransfer = transfer;

							fLastTransfer = transfer;
							Unlock();

							transfer = next;
							continue;
						}
					}

					// the transfer is done, but we already set the
					// actualLength with AdvanceByFragment()
					actualLength = 0;
				}

				transfer->transfer->Finished(callbackStatus, actualLength);
				fProcessingPipe = NULL;
			}

			// unlink hardware queue and delete the transfer
			UnlinkQueueHead(transfer->queue_head, &fFreeListHead);
			delete transfer->transfer;
			delete transfer;
			transfer = next;
			// The cleanup thread waits for the next doorbell anyway: let it
			// run when we are done rather than switching to it for every
			// transfer.
			release_sem_etc(fCleanupSem, 1, B_DO_NOT_RESCHEDULE);
		}
	}
}


int32
EHCI::CleanupThread(void *data)
{
	((EHCI *)data)->Cleanup();
	return B_OK;
}


void
EHCI::Cleanup()
{
	while (!fStopThreads) {
		if (acquire_sem(fCleanupSem) != B_OK)
			continue;

		// Every doorbell costs an interrupt and a round through this thread,
		// and a stream of small transfers used to ring it once each. Wait a
		// little so that the queue heads unlinked meanwhile go with this one;
		// they are only memory waiting to be freed.
		snooze(kCleanupDelay);
		int32 pending = 0;
		if (get_sem_count(fCleanupSem, &pending) == B_OK && pending > 0)
			acquire_sem_etc(fCleanupSem, pending, B_RELATIVE_TIMEOUT, 0);

		if (!Lock())
			continue;
		ehci_qh *freeListHead = fFreeListHead;
		fFreeListHead = NULL;
		Unlock();
		if (freeListHead == NULL)
			continue;

		bool periodic = false;
		bool asynchronous = false;
		for (ehci_qh *head = freeListHead; head != NULL; head = head->next_log) {
			if ((head->endpoint_caps & (EHCI_QH_CAPS_ISM_MASK
					<< EHCI_QH_CAPS_ISM_SHIFT)) != 0)
				periodic = true;
			else
				asynchronous = true;
		}

		if (asynchronous) {
			// Async advance only retires references from the asynchronous list.
			WriteOpReg(EHCI_USBCMD,
				ReadOpReg(EHCI_USBCMD) | EHCI_USBCMD_INTONAAD);
			status_t status;
			do {
				status = acquire_sem(fAsyncAdvanceSem);
			} while (status == B_INTERRUPTED);
			if (status != B_OK)
				return;
		}

		if (periodic) {
			// Allow prefetched periodic references to expire after unlinking.
			// Two milliseconds cover a whole frame and its boundary uncertainty.
			bigtime_t deadline = system_time() + 2000;
			while (snooze_until(deadline, B_SYSTEM_TIMEBASE) == B_INTERRUPTED) {
			}
		}

		ehci_qh *current = freeListHead;
		while (current != NULL) {
			ehci_qh *next = current->next_log;
			FreeQueueHead(current);
			current = next;
		}
	}
}


int32
EHCI::FinishIsochronousThread(void *data)
{
	((EHCI *)data)->FinishIsochronousTransfers();
	return B_OK;
}


void
EHCI::FinishIsochronousTransfers()
{
	/* This thread stays one position behind the controller and processes every
	* isochronous descriptor. Once it finds the last isochronous descriptor
	* of a transfer, it processes the entire transfer.
	*/
	while (!fStopThreads) {
		// Go to sleep if there are no isochronous transfers to process
		if (acquire_sem(fFinishIsochronousTransfersSem) != B_OK)
			return;

		bool transferDone = false;

		uint32 frame = (ReadOpReg(EHCI_FRINDEX) / 8 )
			& (EHCI_FRAMELIST_ENTRIES_COUNT - 1);
		uint32 currentFrame = (frame + EHCI_VFRAMELIST_ENTRIES_COUNT - 5)
			& (EHCI_VFRAMELIST_ENTRIES_COUNT - 1);
		uint32 loop = 0;

		// Process the frame list until one transfer is processed
		while (!transferDone && loop++ < EHCI_VFRAMELIST_ENTRIES_COUNT) {
			Transfer* completedTransfer = NULL;
			status_t completedStatus = B_OK;
			size_t completedLength = 0;
			bool completedNotify = false;
			// wait 1ms in order to be sure to be one position behind
			// the controller
			while (currentFrame == (((ReadOpReg(EHCI_FRINDEX) / 8)
				& (EHCI_VFRAMELIST_ENTRIES_COUNT - 1)))) {
				snooze(1000);
			}

			ehci_itd *itd = fItdEntries[currentFrame];

			TRACE("FinishIsochronousTransfers itd %p phy 0x%" B_PRIx32
				" prev (%p/0x%" B_PRIx32 ") at frame %" B_PRId32 "\n", itd,
				itd->this_phy, itd->prev, itd->prev != NULL
					? itd->prev->this_phy : 0, currentFrame);

			if (!LockIsochronous())
				continue;

			// Process the frame till it has isochronous descriptors in it.
			while (!(itd->next_phy & EHCI_ITEM_TERMINATE) && itd->prev != NULL) {
				TRACE("FinishIsochronousTransfers checking itd %p last_token"
					" %" B_PRId32 "\n", itd, itd->last_token);
				TRACE("FinishIsochronousTransfers tokens 0x%" B_PRIx32 " 0x%"
					B_PRIx32 " 0x%" B_PRIx32 " 0x%" B_PRIx32 " 0x%" B_PRIx32
					" 0x%" B_PRIx32 " 0x%" B_PRIx32 " 0x%" B_PRIx32 "\n",
					itd->token[0], itd->token[1], itd->token[2], itd->token[3],
					itd->token[4], itd->token[5], itd->token[6], itd->token[7]);
				if ((EHCI_ITD_STATUS_GET(itd->token[itd->last_token])
					& EHCI_ITD_STATUS_ACTIVE) == EHCI_ITD_STATUS_ACTIVE) {
					TRACE("FinishIsochronousTransfers unprocessed active itd\n");
				}
				// A retired descriptor has no prev: that is how the detach
				// below tells it from one that is still chained.
				ehci_itd *prev = itd->prev;
				UnlinkITDescriptors(itd, &fItdEntries[currentFrame]);
				itd->prev = NULL;
				itd->next = NULL;

				// Process the transfer if we found the last descriptor
				isochronous_transfer_data *transfer
					= FindIsochronousTransfer(itd);
					// Process the descriptors only if it is still active and
					// belongs to an inbound transfer. If the transfer is not
					// active, it means the request has been removed, so simply
					// remove the descriptors.
				if (transfer) {
					TRACE("FinishIsochronousTransfers active transfer\n");
					size_t actualLength = 0;
					status_t status = transfer->is_active ? B_OK : B_CANCELED;
					if (transfer->is_active
						&& EHCI_ITD_DIR_GET(itd->buffer_phy[1]) != 0) {
						status = transfer->transfer->PrepareKernelAccess();
						if (status == B_OK)
							actualLength = ReadIsochronousDescriptorChain(transfer);
					} else if (transfer->is_active) {
						// Report what the controller did with an OUT transfer
						// too; nothing used to touch the packet descriptors in
						// this direction. (A canceled one reports nothing.)
						actualLength
							= WriteIsochronousDescriptorChain(transfer);
					}

					// Remove the transfer
					if (transfer == fFirstIsochronousTransfer) {
						fFirstIsochronousTransfer = transfer->link;
						if (transfer == fLastIsochronousTransfer)
							fLastIsochronousTransfer = NULL;
					} else {
						isochronous_transfer_data *temp
							= fFirstIsochronousTransfer;
						while (temp != NULL && transfer != temp->link)
							temp = temp->link;

						if (transfer == fLastIsochronousTransfer)
							fLastIsochronousTransfer = temp;
						if (temp != NULL && temp->link != NULL)
							temp->link = temp->link->link;
					}
					transfer->link = NULL;

					// The completion callback may queue another isochronous
					// transfer. Run it after releasing fIsochronousLock; otherwise
					// SubmitIsochronous() attempts to lock it recursively.
					completedTransfer = transfer->transfer;
					completedStatus = status;
					completedLength = actualLength;
					completedNotify = transfer->is_active
						|| transfer->notify_canceled;

					// This pass is time-based: it starts a few frames behind
					// the controller when woken, so it can have skipped
					// frames that still hold earlier descriptors of this
					// transfer. Freeing one of those while it is chained in
					// its frame would let the next CreateItdDescriptor()
					// reuse memory the schedule still points to. Detach them
					// first, from the frame each was linked into.
					for (uint32 i = 0; i <= transfer->last_to_process; i++) {
						ehci_itd *descriptor = transfer->descriptors[i];
						if (descriptor == NULL || descriptor->prev == NULL)
							continue;
						if (descriptor == prev) {
							// in this frame, next in line for this walk
							prev = descriptor->prev;
						}
						UnlinkITDescriptors(descriptor,
							&fItdEntries[descriptor->frame
								& (EHCI_VFRAMELIST_ENTRIES_COUNT - 1)]);
						descriptor->prev = NULL;
						descriptor->next = NULL;
					}

					for (uint32 i = 0; i <= transfer->last_to_process; i++)
						FreeDescriptor(transfer->descriptors[i]);

					TRACE("FinishIsochronousTransfers descriptors freed\n");

					delete [] transfer->descriptors;
					FreeChunk(transfer->buffer_log,
						(phys_addr_t)transfer->buffer_phy,
						transfer->buffer_size);
					delete transfer;
					transferDone = true;
				} else
					TRACE("FinishIsochronousTransfers not end of transfer\n");

				itd = prev;
			}

			UnlockIsochronous();
			if (completedTransfer != NULL) {
				if (completedNotify)
					completedTransfer->Finished(completedStatus, completedLength);
				delete completedTransfer;
			}

			TRACE("FinishIsochronousTransfers next frame\n");

			// Make sure to reset the frame bandwidth
			fFrameBandwidth[currentFrame] = MAX_AVAILABLE_BANDWIDTH;
			currentFrame = (currentFrame + 1) % EHCI_VFRAMELIST_ENTRIES_COUNT;
		}
	}
}


ehci_qh *
EHCI::CreateQueueHead()
{
	ehci_qh *result;
	phys_addr_t physicalAddress;
	if (AllocateChunk((void **)&result, &physicalAddress,
			sizeof(ehci_qh)) != B_OK) {
		TRACE_ERROR("failed to allocate queue head\n");
		return NULL;
	}

	result->this_phy = (addr_t)physicalAddress | EHCI_ITEM_TYPE_QH;
	result->next_phy = EHCI_ITEM_TERMINATE;
	result->next_log = NULL;
	result->prev_log = NULL;

	ehci_qtd *descriptor = CreateDescriptor(0, 0);
	if (!descriptor) {
		TRACE_ERROR("failed to allocate initial qtd for queue head\n");
		FreeChunk(result, physicalAddress, sizeof(ehci_qh));
		return NULL;
	}

	descriptor->token &= ~EHCI_QTD_STATUS_ACTIVE;
	result->stray_log = descriptor;
	result->element_log = descriptor;
	result->current_qtd_phy = 0;
	result->overlay.next_phy = descriptor->this_phy;
	result->overlay.alt_next_phy = EHCI_ITEM_TERMINATE;
	result->overlay.token = 0;
	for (int32 i = 0; i < 5; i++) {
		result->overlay.buffer_phy[i] = 0;
		result->overlay.ext_buffer_phy[i] = 0;
	}

	return result;
}


status_t
EHCI::InitQueueHead(ehci_qh *queueHead, Pipe *pipe)
{
	switch (pipe->Speed()) {
		case USB_SPEED_LOWSPEED:
			queueHead->endpoint_chars = EHCI_QH_CHARS_EPS_LOW;
			break;
		case USB_SPEED_FULLSPEED:
			queueHead->endpoint_chars = EHCI_QH_CHARS_EPS_FULL;
			break;
		case USB_SPEED_HIGHSPEED:
			queueHead->endpoint_chars = EHCI_QH_CHARS_EPS_HIGH;
			break;
		default:
			TRACE_ERROR("unknown pipe speed\n");
			return B_ERROR;
	}

	// EHCI 4.9 requires RL = 0 for interrupt endpoints. The NAK counter
	// reload mechanism belongs to the asynchronous schedule; enabling it on
	// a periodic queue can stop polling after the counter reaches zero.
	if ((pipe->Type() & USB_OBJECT_INTERRUPT_PIPE) == 0)
		queueHead->endpoint_chars |= (3 << EHCI_QH_CHARS_RL_SHIFT);

	queueHead->endpoint_chars |= (pipe->MaxPacketSize() << EHCI_QH_CHARS_MPL_SHIFT)
		| (pipe->EndpointAddress() << EHCI_QH_CHARS_EPT_SHIFT)
		| (pipe->DeviceAddress() << EHCI_QH_CHARS_DEV_SHIFT)
		| EHCI_QH_CHARS_TOGGLE;

	queueHead->endpoint_caps = (1 << EHCI_QH_CAPS_MULT_SHIFT);
	if (pipe->Speed() != USB_SPEED_HIGHSPEED) {
		if ((pipe->Type() & USB_OBJECT_CONTROL_PIPE) != 0)
			queueHead->endpoint_chars |= EHCI_QH_CHARS_CONTROL;

		queueHead->endpoint_caps |= (pipe->HubPort() << EHCI_QH_CAPS_PORT_SHIFT)
			| (pipe->HubAddress() << EHCI_QH_CAPS_HUB_SHIFT);
	}

	return B_OK;
}


void
EHCI::FreeQueueHead(ehci_qh *queueHead)
{
	if (!queueHead)
		return;

	// Until a transfer is filled in, and when filling it in failed, the
	// element is the stray descriptor itself: freeing it as a chain too would
	// free it twice.
	if (queueHead->element_log != queueHead->stray_log)
		FreeDescriptorChain(queueHead->element_log);
	FreeDescriptor(queueHead->stray_log);
	FreeChunk(queueHead, (phys_addr_t)queueHead->this_phy,
		sizeof(ehci_qh));
}


status_t
EHCI::LinkQueueHead(ehci_qh *queueHead)
{
	if (!Lock())
		return B_ERROR;

	ehci_qh *prevHead = fAsyncQueueHead->prev_log;
	queueHead->next_phy = fAsyncQueueHead->this_phy;
	queueHead->next_log = fAsyncQueueHead;
	queueHead->prev_log = prevHead;
	fAsyncQueueHead->prev_log = queueHead;
	prevHead->next_log = queueHead;
	memory_full_barrier();
	prevHead->next_phy = queueHead->this_phy;
	memory_full_barrier();

	Unlock();
	return B_OK;
}


status_t
EHCI::LinkInterruptQueueHead(ehci_qh *queueHead, Pipe *pipe)
{
	uint8 interval = pipe->Interval();
	if (pipe->Speed() == USB_SPEED_HIGHSPEED) {
		// High-speed bInterval is an exponent in microframes, while the tree
		// uses an exponent in one-millisecond frames. Use the S-mask for the
		// sub-frame intervals instead of issuing a burst of eight polls.
		uint8 mask = 1;
		if (interval < 4) {
			mask = interval <= 1 ? 0xff : (interval == 2 ? 0x55 : 0x11);
			interval = 1;
		} else
			interval -= 3;
		queueHead->endpoint_caps |= (mask << EHCI_QH_CAPS_ISM_SHIFT);
	} else {
		// As we do not yet support FSTNs to correctly reference low/full
		// speed interrupt transfers, we simply put them into the 1 or 8 interval
		// queue. This way we ensure that we reach them on every micro frame
		// and can do the corresponding start/complete split transactions.
		// ToDo: use FSTNs to correctly link non high speed interrupt transfers
		if (pipe->Speed() == USB_SPEED_LOWSPEED) {
			// Low speed devices can't be polled faster than 8ms, so just use
			// that.
			interval = 4;
		} else
			interval = 1;

		// For now we also force start splits to be in micro frame 0 and
		// complete splits to be in micro frame 2, 3 and 4.
		queueHead->endpoint_caps |= (0x01 << EHCI_QH_CAPS_ISM_SHIFT);
		queueHead->endpoint_caps |= (0x1c << EHCI_QH_CAPS_SCM_SHIFT);
	}

	// this should not happen
	if (interval < 1)
		interval = 1;

	// this may happen as intervals can go up to 16; we limit the value to
	// EHCI_INTERRUPT_ENTRIES_COUNT as you cannot support intervals above
	// that with a frame list of just EHCI_VFRAMELIST_ENTRIES_COUNT entries...
	if (interval > EHCI_INTERRUPT_ENTRIES_COUNT)
		interval = EHCI_INTERRUPT_ENTRIES_COUNT;

	if (!Lock())
		return B_ERROR;

	ehci_qh *interruptQueue = &fInterruptEntries[interval - 1].queue_head;
	queueHead->next_phy = interruptQueue->next_phy;
	queueHead->next_log = interruptQueue->next_log;
	queueHead->prev_log = interruptQueue;
	if (interruptQueue->next_log)
		interruptQueue->next_log->prev_log = queueHead;
	interruptQueue->next_log = queueHead;
	memory_full_barrier();
	interruptQueue->next_phy = queueHead->this_phy;
	memory_full_barrier();

	Unlock();
	return B_OK;
}


status_t
EHCI::UnlinkQueueHead(ehci_qh *queueHead, ehci_qh **freeListHead)
{
	if (!Lock())
		return B_ERROR;

	ehci_qh *prevHead = queueHead->prev_log;
	ehci_qh *nextHead = queueHead->next_log;
	if (prevHead) {
		prevHead->next_phy = queueHead->next_phy;
		prevHead->next_log = queueHead->next_log;
	}

	if (nextHead)
		nextHead->prev_log = queueHead->prev_log;

	// A controller may still hold this head after its predecessor is updated.
	// Keep periodic traversal in the periodic list until the head is retired.
	if ((queueHead->endpoint_caps & (EHCI_QH_CAPS_ISM_MASK
			<< EHCI_QH_CAPS_ISM_SHIFT)) == 0)
		queueHead->next_phy = fAsyncQueueHead->this_phy;
	memory_full_barrier();
	queueHead->prev_log = NULL;

	queueHead->next_log = *freeListHead;
	*freeListHead = queueHead;

	Unlock();
	return B_OK;
}


status_t
EHCI::FillQueueWithRequest(Transfer *transfer, ehci_qh *queueHead,
	ehci_qtd **_dataDescriptor, bool *_directionIn, bool prepareKernelAccess)
{
	Pipe *pipe = transfer->TransferPipe();
	usb_request_data *requestData = transfer->RequestData();
	bool directionIn = (requestData->RequestType & USB_REQTYPE_DEVICE_IN) > 0;

	ehci_qtd *setupDescriptor = CreateDescriptor(sizeof(usb_request_data),
		EHCI_QTD_PID_SETUP);
	ehci_qtd *statusDescriptor = CreateDescriptor(0,
		directionIn ? EHCI_QTD_PID_OUT : EHCI_QTD_PID_IN);

	if (!setupDescriptor || !statusDescriptor) {
		TRACE_ERROR("failed to allocate descriptors\n");
		FreeDescriptor(setupDescriptor);
		FreeDescriptor(statusDescriptor);
		return B_NO_MEMORY;
	}

	generic_io_vec vector;
	vector.base = (generic_addr_t)requestData;
	vector.length = sizeof(usb_request_data);
	WriteDescriptorChain(setupDescriptor, &vector, 1, false);

	ehci_qtd *strayDescriptor = queueHead->stray_log;
	statusDescriptor->token |= EHCI_QTD_IOC | EHCI_QTD_DATA_TOGGLE;

	ehci_qtd *dataDescriptor = NULL;
	if (transfer->VectorCount() > 0) {
		ehci_qtd *lastDescriptor = NULL;
		status_t result = CreateDescriptorChain(pipe, &dataDescriptor,
			&lastDescriptor, statusDescriptor,
			directionIn ? EHCI_QTD_PID_IN : EHCI_QTD_PID_OUT,
			transfer->FragmentLength());

		if (result != B_OK) {
			FreeDescriptor(setupDescriptor);
			FreeDescriptor(statusDescriptor);
			return result;
		}

		if (!directionIn) {
			if (prepareKernelAccess) {
				result = transfer->PrepareKernelAccess();
				if (result != B_OK) {
					FreeDescriptorChain(dataDescriptor);
					FreeDescriptor(setupDescriptor);
					FreeDescriptor(statusDescriptor);
					return result;
				}
			}
			WriteDescriptorChain(dataDescriptor, transfer->Vector(),
				transfer->VectorCount(), transfer->IsPhysical());
		}

		LinkDescriptors(setupDescriptor, dataDescriptor, strayDescriptor);
		LinkDescriptors(lastDescriptor, statusDescriptor, statusDescriptor);
	} else {
		// no data: link setup and status descriptors directly
		LinkDescriptors(setupDescriptor, statusDescriptor, strayDescriptor);
	}

	queueHead->element_log = setupDescriptor;
	queueHead->overlay.next_phy = setupDescriptor->this_phy;
	queueHead->overlay.alt_next_phy = EHCI_ITEM_TERMINATE;

	*_dataDescriptor = dataDescriptor;
	*_directionIn = directionIn;
	return B_OK;
}


status_t
EHCI::FillQueueWithData(Transfer *transfer, ehci_qh *queueHead,
	ehci_qtd **_dataDescriptor, bool *_directionIn, bool prepareKernelAccess)
{
#if 0 /* works most of the time, but apparently broken on at least some hardware */
	if (transfer->IsPhysical()) {
		// Try to use the physical buffer directly, first.
		status_t result = _FillQueueWithPhysicalData(transfer, queueHead,
			_dataDescriptor, _directionIn);
		if (result != B_NOT_SUPPORTED)
			return result;
	}
#endif

	Pipe *pipe = transfer->TransferPipe();
	bool directionIn = (pipe->Direction() == Pipe::In);

	ehci_qtd *firstDescriptor = NULL;
	ehci_qtd *lastDescriptor = NULL;
	ehci_qtd *strayDescriptor = queueHead->stray_log;
	status_t result = CreateDescriptorChain(pipe, &firstDescriptor,
		&lastDescriptor, strayDescriptor,
		directionIn ? EHCI_QTD_PID_IN : EHCI_QTD_PID_OUT,
		transfer->FragmentLength());

	if (result != B_OK)
		return result;
	if (firstDescriptor == NULL) {
		// no data, so no descriptor: there is nothing to queue
		return B_BAD_VALUE;
	}

	if (!directionIn) {
		if (prepareKernelAccess) {
			result = transfer->PrepareKernelAccess();
			if (result != B_OK) {
				FreeDescriptorChain(firstDescriptor);
				return result;
			}
		}
		WriteDescriptorChain(firstDescriptor, transfer->Vector(),
			transfer->VectorCount(), transfer->IsPhysical());
	}

	queueHead->element_log = firstDescriptor;
	queueHead->overlay.next_phy = firstDescriptor->this_phy;
	queueHead->overlay.alt_next_phy = EHCI_ITEM_TERMINATE;
	lastDescriptor->token |= EHCI_QTD_IOC;

	*_dataDescriptor = firstDescriptor;
	if (_directionIn)
		*_directionIn = directionIn;
	return B_OK;
}


status_t
EHCI::_FillQueueWithPhysicalData(Transfer *transfer, ehci_qh *queueHead,
	ehci_qtd **_dataDescriptor, bool *_directionIn)
{
	generic_io_vec* transferVec = transfer->Vector();
	size_t vecI;
	int32 pagesCount = 0;
	bool canUseBuffer = true;

	for (vecI = 0; vecI < transfer->VectorCount(); vecI++) {
		canUseBuffer = canUseBuffer
			&& (transferVec[vecI].base + transferVec[vecI].length) < UINT32_MAX;
		pagesCount += (transferVec[vecI].length + B_PAGE_SIZE - 1) / B_PAGE_SIZE;
	}

	if (transfer->VectorCount() > 1) {
		canUseBuffer = canUseBuffer
			&& ((transferVec[0].base + transferVec[0].length) % B_PAGE_SIZE) == 0;
	}
	for (vecI = 1; vecI < (transfer->VectorCount() - 1); vecI++) {
		canUseBuffer = canUseBuffer
			&& (transferVec[vecI].base % B_PAGE_SIZE) == 0
			&& (transferVec[vecI].length % B_PAGE_SIZE) == 0;
	}
	if (vecI != 1) {
		canUseBuffer = canUseBuffer
			&& ((transferVec[vecI - 1].base) % B_PAGE_SIZE) == 0;
	}

	if (!canUseBuffer)
		return B_NOT_SUPPORTED;

	Pipe *pipe = transfer->TransferPipe();
	bool directionIn = (pipe->Direction() == Pipe::In);

	ehci_qtd *firstDescriptor = NULL;
	ehci_qtd *lastDescriptor = NULL;
	ehci_qtd *strayDescriptor = queueHead->stray_log;
	status_t result = CreateDescriptorChain(pipe, &firstDescriptor,
		&lastDescriptor, strayDescriptor,
		directionIn ? EHCI_QTD_PID_IN : EHCI_QTD_PID_OUT,
		0, (pagesCount + 5 - 1) / 5);

	if (result != B_OK)
		return result;

	ehci_qtd *current = firstDescriptor;
	uint32 transferVecOffset = 0;
	size_t remaining = transfer->FragmentLength();
	while (remaining != 0) {
		uint32 qtdLength = 0;
		for (int i = 0; i < 5; i++) {
			current->buffer_phy[i] = (uint32)transferVec->base + transferVecOffset;

			// Special cases for the first and last buffers.
			uint32 bufferLength = B_PAGE_SIZE;
			if ((current->buffer_phy[i] % B_PAGE_SIZE) != 0)
				bufferLength -= (current->buffer_phy[i] % B_PAGE_SIZE);
			if (bufferLength > remaining)
				bufferLength = remaining;

			qtdLength += bufferLength;
			transferVecOffset += bufferLength;
			remaining -= bufferLength;
			if (transferVec->length == transferVecOffset) {
				transferVec++;
				transferVecOffset = 0;
			}
			if (remaining == 0)
				break;
		}
		current->buffer_size = qtdLength;
		current->token |= qtdLength << EHCI_QTD_BYTES_SHIFT;

		current = current->next_log;
	}

	queueHead->element_log = firstDescriptor;
	queueHead->overlay.next_phy = firstDescriptor->this_phy;
	queueHead->overlay.alt_next_phy = EHCI_ITEM_TERMINATE;
	lastDescriptor->token |= EHCI_QTD_IOC;

	*_dataDescriptor = firstDescriptor;
	if (_directionIn)
		*_directionIn = directionIn;
	return B_OK;
}


ehci_qtd *
EHCI::CreateDescriptor(size_t bufferSize, uint8 pid)
{
	ehci_qtd *result;
	phys_addr_t physicalAddress;
	if (AllocateChunk((void **)&result, &physicalAddress,
			sizeof(ehci_qtd)) != B_OK) {
		TRACE_ERROR("failed to allocate a qtd\n");
		return NULL;
	}

	result->this_phy = (addr_t)physicalAddress;
	result->next_phy = EHCI_ITEM_TERMINATE;
	result->next_log = NULL;
	result->alt_next_phy = EHCI_ITEM_TERMINATE;
	result->alt_next_log = NULL;
	result->buffer_size = bufferSize;
	result->token = bufferSize << EHCI_QTD_BYTES_SHIFT;
	result->token |= 3 << EHCI_QTD_ERRCOUNT_SHIFT;
	result->token |= pid << EHCI_QTD_PID_SHIFT;
	result->token |= EHCI_QTD_STATUS_ACTIVE;
	if (bufferSize == 0) {
		result->buffer_log = NULL;
		for (int32 i = 0; i < 5; i++) {
			result->buffer_phy[i] = 0;
			result->ext_buffer_phy[i] = 0;
		}

		return result;
	}

	if (AllocateChunk(&result->buffer_log, &physicalAddress,
			bufferSize) != B_OK) {
		TRACE_ERROR("unable to allocate qtd buffer\n");
		FreeChunk(result, (phys_addr_t)result->this_phy,
			sizeof(ehci_qtd));
		return NULL;
	}

	addr_t physicalBase = (addr_t)physicalAddress;
	result->buffer_phy[0] = physicalBase;
	result->ext_buffer_phy[0] = 0;
	for (int32 i = 1; i < 5; i++) {
		physicalBase += B_PAGE_SIZE;
		result->buffer_phy[i] = physicalBase & EHCI_QTD_PAGE_MASK;
		result->ext_buffer_phy[i] = 0;
	}

	return result;
}


status_t
EHCI::CreateDescriptorChain(Pipe *pipe, ehci_qtd **_firstDescriptor,
	ehci_qtd **_lastDescriptor, ehci_qtd *strayDescriptor, uint8 pid,
	size_t buffersLength, int32 descriptorCount)
{
	size_t packetSize = B_PAGE_SIZE * 4;
	if (descriptorCount < 0)
		descriptorCount = (buffersLength + packetSize - 1) / packetSize;

	bool dataToggle = pipe->DataToggle();
	ehci_qtd *firstDescriptor = NULL;
	ehci_qtd *lastDescriptor = *_firstDescriptor;
	for (int32 i = 0; i < descriptorCount; i++) {
		ehci_qtd *descriptor = CreateDescriptor(min_c(packetSize, buffersLength),
			pid);

		if (!descriptor) {
			FreeDescriptorChain(firstDescriptor);
			return B_NO_MEMORY;
		}

		if (dataToggle)
			descriptor->token |= EHCI_QTD_DATA_TOGGLE;

		if (lastDescriptor)
			LinkDescriptors(lastDescriptor, descriptor, strayDescriptor);

		if (buffersLength != 0)
			buffersLength -= packetSize;
		lastDescriptor = descriptor;
		if (!firstDescriptor)
			firstDescriptor = descriptor;
	}

	*_firstDescriptor = firstDescriptor;
	*_lastDescriptor = lastDescriptor;
	return B_OK;
}


void
EHCI::FreeDescriptor(ehci_qtd *descriptor)
{
	if (!descriptor)
		return;

	if (descriptor->buffer_log) {
		FreeChunk(descriptor->buffer_log,
			(phys_addr_t)descriptor->buffer_phy[0], descriptor->buffer_size);
	}

	FreeChunk(descriptor, (phys_addr_t)descriptor->this_phy,
		sizeof(ehci_qtd));
}


void
EHCI::FreeDescriptorChain(ehci_qtd *topDescriptor)
{
	ehci_qtd *current = topDescriptor;
	ehci_qtd *next = NULL;

	while (current) {
		next = current->next_log;
		FreeDescriptor(current);
		current = next;
	}
}


ehci_itd *
EHCI::CreateItdDescriptor()
{
	ehci_itd *result;
	phys_addr_t physicalAddress;
	if (AllocateChunk((void **)&result, &physicalAddress,
			sizeof(ehci_itd)) != B_OK) {
		TRACE_ERROR("failed to allocate a itd\n");
		return NULL;
	}

	memset(result, 0, sizeof(ehci_itd));
	result->this_phy = (addr_t)physicalAddress;
	result->next_phy = EHCI_ITEM_TERMINATE;

	return result;
}


ehci_sitd *
EHCI::CreateSitdDescriptor()
{
	ehci_sitd *result;
	phys_addr_t physicalAddress;
	if (AllocateChunk((void **)&result, &physicalAddress,
			sizeof(ehci_sitd)) != B_OK) {
		TRACE_ERROR("failed to allocate a sitd\n");
		return NULL;
	}

	memset(result, 0, sizeof(ehci_sitd));
	result->this_phy = (addr_t)physicalAddress | EHCI_ITEM_TYPE_SITD;
	result->next_phy = EHCI_ITEM_TERMINATE;

	return result;
}


void
EHCI::FreeDescriptor(ehci_itd *descriptor)
{
	if (!descriptor)
		return;

	FreeChunk(descriptor, (phys_addr_t)descriptor->this_phy,
		sizeof(ehci_itd));
}


void
EHCI::FreeDescriptor(ehci_sitd *descriptor)
{
	if (!descriptor)
		return;

	FreeChunk(descriptor, (phys_addr_t)descriptor->this_phy,
		sizeof(ehci_sitd));
}


void
EHCI::LinkDescriptors(ehci_qtd *first, ehci_qtd *last, ehci_qtd *alt)
{
	first->next_phy = last->this_phy;
	first->next_log = last;

	if (alt) {
		first->alt_next_phy = alt->this_phy;
		first->alt_next_log = alt;
	} else {
		first->alt_next_phy = EHCI_ITEM_TERMINATE;
		first->alt_next_log = NULL;
	}
}


void
EHCI::LinkITDescriptors(ehci_itd *itd, ehci_itd **_last)
{
	ehci_itd *last = *_last;
	itd->next_phy = last->next_phy;
	itd->next = NULL;
	itd->prev = last;
	last->next = itd;
	memory_full_barrier();
	last->next_phy = itd->this_phy;
	memory_full_barrier();
	*_last = itd;
}


void
EHCI::LinkSITDescriptors(ehci_sitd *sitd, ehci_sitd **_last)
{
	ehci_sitd *last = *_last;
	sitd->next_phy = last->next_phy;
	sitd->next = NULL;
	sitd->prev = last;
	last->next = sitd;
	memory_full_barrier();
	last->next_phy = sitd->this_phy;
	memory_full_barrier();
	*_last = sitd;
}


void
EHCI::UnlinkITDescriptors(ehci_itd *itd, ehci_itd **last)
{
	itd->prev->next_phy = itd->next_phy;
	itd->prev->next = itd->next;
	if (itd->next != NULL)
		itd->next->prev = itd->prev;
	if (itd == *last)
		*last = itd->prev;
}


void
EHCI::UnlinkSITDescriptors(ehci_sitd *sitd, ehci_sitd **last)
{
	sitd->prev->next_phy = sitd->next_phy;
	sitd->prev->next = sitd->next;
	if (sitd->next != NULL)
		sitd->next->prev = sitd->prev;
	if (sitd == *last)
		*last = sitd->prev;
}


size_t
EHCI::WriteDescriptorChain(ehci_qtd *topDescriptor, generic_io_vec *vector,
	size_t vectorCount, bool physical)
{
	ehci_qtd *current = topDescriptor;
	size_t actualLength = 0;
	size_t vectorIndex = 0;
	size_t vectorOffset = 0;
	size_t bufferOffset = 0;

	while (current) {
		if (!current->buffer_log)
			break;

		while (true) {
			size_t length = min_c(current->buffer_size - bufferOffset,
				vector[vectorIndex].length - vectorOffset);

			status_t status = generic_memcpy(
				(generic_addr_t)current->buffer_log + bufferOffset, false,
				vector[vectorIndex].base + vectorOffset, physical, length);
			ASSERT_ALWAYS(status == B_OK);

			actualLength += length;
			vectorOffset += length;
			bufferOffset += length;

			if (vectorOffset >= vector[vectorIndex].length) {
				if (++vectorIndex >= vectorCount) {
					TRACE("wrote descriptor chain (%ld bytes, no more vectors)"
						"\n", actualLength);
					return actualLength;
				}

				vectorOffset = 0;
			}

			if (bufferOffset >= current->buffer_size) {
				bufferOffset = 0;
				break;
			}
		}

		if (current->next_phy & EHCI_ITEM_TERMINATE)
			break;

		current = current->next_log;
	}

	TRACE("wrote descriptor chain (%ld bytes)\n", actualLength);
	return actualLength;
}


size_t
EHCI::ReadDescriptorChain(ehci_qtd *topDescriptor, generic_io_vec *vector,
	size_t vectorCount, bool physical, bool *nextDataToggle)
{
	uint32 dataToggle = 0;
	ehci_qtd *current = topDescriptor;
	size_t actualLength = 0;
	size_t vectorIndex = 0;
	size_t vectorOffset = 0;
	size_t bufferOffset = 0;

	while (current && (current->token & EHCI_QTD_STATUS_ACTIVE) == 0) {
		if (!current->buffer_log)
			break;

		dataToggle = current->token & EHCI_QTD_DATA_TOGGLE;
		size_t bufferSize = current->buffer_size;
		bufferSize -= (current->token >> EHCI_QTD_BYTES_SHIFT)
			& EHCI_QTD_BYTES_MASK;

		while (true) {
			size_t length = min_c(bufferSize - bufferOffset,
				vector[vectorIndex].length - vectorOffset);

			status_t status = generic_memcpy(
				vector[vectorIndex].base + vectorOffset, physical,
				(generic_addr_t)current->buffer_log + bufferOffset, false, length);
			ASSERT_ALWAYS(status == B_OK);

			actualLength += length;
			vectorOffset += length;
			bufferOffset += length;

			if (vectorOffset >= vector[vectorIndex].length) {
				if (++vectorIndex >= vectorCount) {
					TRACE("read descriptor chain (%ld bytes, no more vectors)"
						"\n", actualLength);
					*nextDataToggle = dataToggle > 0 ? true : false;
					return actualLength;
				}

				vectorOffset = 0;
			}

			if (bufferOffset >= bufferSize) {
				bufferOffset = 0;
				break;
			}
		}

		if (current->next_phy & EHCI_ITEM_TERMINATE)
			break;

		current = current->next_log;
	}

	TRACE("read descriptor chain (%ld bytes)\n", actualLength);
	*nextDataToggle = dataToggle > 0 ? true : false;
	return actualLength;
}


size_t
EHCI::ReadActualLength(ehci_qtd *topDescriptor, bool *nextDataToggle)
{
	size_t actualLength = 0;
	ehci_qtd *current = topDescriptor;
	uint32 dataToggle = 0;

	while (current && (current->token & EHCI_QTD_STATUS_ACTIVE) == 0) {
		dataToggle = current->token & EHCI_QTD_DATA_TOGGLE;
		size_t length = current->buffer_size;
		length -= (current->token >> EHCI_QTD_BYTES_SHIFT)
			& EHCI_QTD_BYTES_MASK;
		actualLength += length;

		if (current->next_phy & EHCI_ITEM_TERMINATE)
			break;

		current = current->next_log;
	}

	TRACE("read actual length (%ld bytes)\n", actualLength);
	*nextDataToggle = dataToggle > 0 ? true : false;
	return actualLength;
}


/*!	Returns the frame after \a pipe's last isochronous transfer, at which its
	next one should start, or -1 if the pipe has no transfer queued anymore
	(or never had one): then the next one starts near the controller's
	current frame. A transfer leaves the list when the finisher has passed
	its last frame, or (when canceled) when it retires it; canceled ones are
	still in the schedule until then, so they are chained after too.
	The caller holds fIsochronousLock.
*/
int32
EHCI::GetIsoAnchor(Pipe *pipe)
{
	bool queued = false;
	for (isochronous_transfer_data *transfer = fFirstIsochronousTransfer;
			transfer != NULL; transfer = transfer->link) {
		if (transfer->transfer->TransferPipe() == pipe) {
			queued = true;
			break;
		}
	}
	if (!queued)
		return -1;

	for (int i = 0; i < kIsoAnchorCount; i++) {
		if (fIsoAnchors[i].pipe == pipe)
			return fIsoAnchors[i].next_frame;
	}
	return -1;
}


//!	The caller holds fIsochronousLock.
void
EHCI::SetIsoAnchor(Pipe *pipe, int32 frame)
{
	// The frame counts modulo the whole frame list (see SubmitIsochronous()).
	frame &= EHCI_FRAMELIST_ENTRIES_COUNT - 1;

	int free = -1;
	for (int i = 0; i < kIsoAnchorCount; i++) {
		if (fIsoAnchors[i].pipe == pipe) {
			fIsoAnchors[i].next_frame = frame;
			return;
		}
		if (fIsoAnchors[i].pipe == NULL && free < 0)
			free = i;
	}

	if (free < 0) {
		free = fIsoAnchorEvict;
		fIsoAnchorEvict = (fIsoAnchorEvict + 1) % kIsoAnchorCount;
	}

	fIsoAnchors[free].pipe = pipe;
	fIsoAnchors[free].next_frame = frame;
}


//!	The caller holds fIsochronousLock.
void
EHCI::ClearIsoAnchor(Pipe *pipe)
{
	for (int i = 0; i < kIsoAnchorCount; i++) {
		if (fIsoAnchors[i].pipe == pipe) {
			fIsoAnchors[i].pipe = NULL;
			fIsoAnchors[i].next_frame = -1;
		}
	}
}


size_t
EHCI::WriteIsochronousDescriptorChain(isochronous_transfer_data *transfer)
{
	// An isochronous OUT transfer used to complete with every packet
	// descriptor exactly as the submitter filled it in -- actual_length 0 and
	// an untouched status -- because this was a stub. A driver watching those
	// fields therefore saw a flawless stream whatever the controller did on
	// the wire, which is how a device that is playing nothing can be "ruled
	// out" as healthy.
	//
	// The controller does not write back a transmitted byte count for OUT
	// transactions: the transaction length field keeps the value we
	// programmed. It does clear the Active bit once the transaction has run,
	// and it records babble, transaction and data-buffer errors. So report the
	// programmed length for every packet that came back clean, and zero with
	// an error status for the rest.
	usb_isochronous_data *isochronousData
		= transfer->transfer->IsochronousData();
	uint32 packet = 0;
	size_t totalLength = 0;

	// Walk the slots the fill actually programmed (see itd_slot_stride).
	const uint32 slotStride
		= itd_slot_stride(transfer->transfer->TransferPipe());

	for (uint32 i = 0; i <= transfer->last_to_process; i++) {
		ehci_itd *itd = transfer->descriptors[i];
		for (uint32 j = 0; j <= itd->last_token
			&& packet < isochronousData->packet_count;
			j += slotStride, packet++) {

			size_t length = EHCI_ITD_TLENGTH_GET(itd->token[j]);
			uint32 status = EHCI_ITD_STATUS_GET(itd->token[j]);
			if (status != 0) {
				// Still active means the controller never reached this
				// transaction before its frame passed.
				isochronousData->packet_descriptors[packet].actual_length = 0;
				isochronousData->packet_descriptors[packet].status
					= (status & EHCI_ITD_STATUS_ACTIVE) != 0
						? B_DEV_TIMEOUT : B_DEV_CRC_ERROR;
				continue;
			}

			isochronousData->packet_descriptors[packet].actual_length = length;
			isochronousData->packet_descriptors[packet].status = B_OK;
			totalLength += length;
		}
	}

	return totalLength;
}


size_t
EHCI::ReadIsochronousDescriptorChain(isochronous_transfer_data *transfer)
{
	generic_io_vec *vector = transfer->transfer->Vector();
	size_t vectorCount = transfer->transfer->VectorCount();
	const bool physical = transfer->transfer->IsPhysical();
	size_t vectorOffset = 0;
	size_t vectorIndex = 0;
	usb_isochronous_data *isochronousData
		= transfer->transfer->IsochronousData();
	uint32 packet = 0;
	size_t totalLength = 0;
	size_t bufferOffset = 0;

	size_t packetSize = transfer->transfer->DataLength();
	packetSize /= isochronousData->packet_count;

	// Walk the slots the fill actually programmed (see itd_slot_stride).
	const uint32 slotStride
		= itd_slot_stride(transfer->transfer->TransferPipe());

	for (uint32 i = 0; i <= transfer->last_to_process; i++) {
		ehci_itd *itd = transfer->descriptors[i];
		for (uint32 j = 0; j <= itd->last_token
			&& packet < isochronousData->packet_count; j += slotStride) {

			size_t bufferSize = EHCI_ITD_TLENGTH_GET(itd->token[j]);
			if (EHCI_ITD_STATUS_GET(itd->token[j]) != 0)
				bufferSize = 0;
			isochronousData->packet_descriptors[packet].actual_length
				= bufferSize;

			if (bufferSize > 0)
				isochronousData->packet_descriptors[packet].status = B_OK;
			else
				isochronousData->packet_descriptors[packet].status = B_ERROR;

			totalLength += bufferSize;

			size_t offset = bufferOffset;
			size_t skipSize = packetSize - bufferSize;
			while (bufferSize > 0) {
				size_t length = min_c(bufferSize,
					vector[vectorIndex].length - vectorOffset);
				status_t status = generic_memcpy(
					vector[vectorIndex].base + vectorOffset, physical,
					(generic_addr_t)transfer->buffer_log + bufferOffset, false, length);
				ASSERT_ALWAYS(status == B_OK);

				offset += length;
				vectorOffset += length;
				bufferSize -= length;

				if (vectorOffset >= vector[vectorIndex].length) {
					if (++vectorIndex >= vectorCount) {
						TRACE("read isodescriptor chain (%ld bytes, no more "
							"vectors)\n", totalLength);
						return totalLength;
					}

					vectorOffset = 0;
				}
			}

			// skip to next packet offset
			while (skipSize > 0) {
				size_t length = min_c(skipSize,
					vector[vectorIndex].length - vectorOffset);
				vectorOffset += length;
				skipSize -= length;
				if (vectorOffset >= vector[vectorIndex].length) {
					if (++vectorIndex >= vectorCount) {
						TRACE("read isodescriptor chain (%ld bytes, no more "
							"vectors)\n", totalLength);
						return totalLength;
					}

					vectorOffset = 0;
				}
			}

			bufferOffset += packetSize;
			if (bufferOffset >= transfer->buffer_size)
				return totalLength;

			packet++;
		}
	}

	TRACE("ReadIsochronousDescriptorChain packet count %" B_PRId32 "\n",
		packet);

	return totalLength;
}


bool
EHCI::LockIsochronous()
{
	return (mutex_lock(&fIsochronousLock) == B_OK);
}


void
EHCI::UnlockIsochronous()
{
	mutex_unlock(&fIsochronousLock);
}


inline void
EHCI::WriteOpReg(uint32 reg, uint32 value)
{
	memory_full_barrier();
	*(volatile uint32 *)(fOperationalRegisters + reg) = value;
	memory_full_barrier();
}


inline uint32
EHCI::ReadOpReg(uint32 reg)
{
	uint32 value = *(volatile uint32 *)(fOperationalRegisters + reg);
	memory_full_barrier();
	return value;
}


inline uint8
EHCI::ReadCapReg8(uint32 reg)
{
	return *(volatile uint8 *)(fCapabilityRegisters + reg);
}


inline uint16
EHCI::ReadCapReg16(uint32 reg)
{
	return *(volatile uint16 *)(fCapabilityRegisters + reg);
}


inline uint32
EHCI::ReadCapReg32(uint32 reg)
{
	return *(volatile uint32 *)(fCapabilityRegisters + reg);
}
