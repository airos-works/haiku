/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * The internal SSD of Apple Silicon Macs ("ANS", "apple,nvme-ans2").
 * The hardware side follows m1n1 (src/nvme.c; MIT) and OpenBSD (aplns(4);
 * ISC); U-Boot's drivers/nvme/nvme_apple.c was read for understanding.
 */


/*!	Apple's SSD controller speaks NVMe, but it is not a PCI device and not
	quite NVMe either:

	- It is a coprocessor running a firmware on RTKit. The boot loaders stop
	  it before the system starts, so this driver starts it: power domains,
	  the address filter (SART) for the buffers RTKit asks for, RTKit's
	  handshake over the mailbox, then a status register says the NVMe side
	  is ready.
	- The submission queues are not rings ("linear" queues): a command goes
	  into the slot of its tag, and the tag is written to the doorbell.
	- Every command needs a second description in a parallel array (a TCB),
	  from which the controller's IOMMU (NVMMU) learns which memory the
	  command may touch. The TCB is invalidated when the command is done.
	- Tags are 8 bits wide and shared by the admin and the I/O queue.

	Everything else is standard NVMe: controller registers, admin commands,
	the completion queues, PRP lists.

	This driver runs one command at a time (always tag 0), waits for its
	completion interrupt, and falls back to looking at the completion queue
	itself if the interrupt does not come. The mailbox is polled before each
	command.

	When the system goes down the controller is shut down the NVMe way and
	the coprocessor stopped and reset (a shutdown hook), which is how the
	boot loaders leave it too.

	With "sleep_suspend true" in the settings a system sleep does the same
	(the driver's suspend hook), and the resume brings the controller up
	again as at boot: firmware, controller, I/O queue. Meanwhile every read
	and write waits (nothing fails): the command lock is free, but a command
	only goes out once the controller is back. "sleep_power_off true" also
	switches its power domains off (and on again first thing in the
	resume). Off by default: on the M1 iMac it saved 0.04 W of 12.4 W
	(the controller idles as well by itself), which is not worth a risk to
	a disk that also holds macOS.

	This disk holds macOS and the machine's recovery system. What may be
	written is decided once, at the start, by the driver settings file
	"apple_nvme":
	- no "writable" at all (the default): the partitions that are air/OS's
	  own by the disk's GUID partition table, of the BFS type or named
	  "airOS" (gpt_policy.h); nothing else, not the table itself, and nothing
	  at all if the table is not one to believe;
	- "writable false": nothing;
	- "writable true": the whole disk, or only the blocks from
	  "write_first_block" to "write_last_block" (a lab names its partition).

	TRIM (B_TRIM_DEVICE) is the NVMe Dataset Management command with the
	"deallocate" attribute, as nvme_disk sends it: only where the controller
	says it has the command (Identify Controller, ONCS bit 2), only while
	writing is allowed, and only inside the writable range, which a trim is
	held to as a write is (every range is checked before anything is sent).
*/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <new>

#include <ByteOrder.h>
#include <Drivers.h>
#include <KernelExport.h>
#include <bus/FDT.h>
#include <device_manager.h>
#include <driver_settings.h>

#include <arch/atomic.h>
#include <condition_variable.h>
#include <fs/devfs.h>
#include <kernel.h>
#include <lock.h>
#include <shutdown_hooks.h>
#include <util/AutoLock.h>
#include <vm/vm.h>

extern "C" {
#include <libfdt.h>
}

#include "dma_resources.h"
#include "IORequest.h"
#include "IOSchedulerSimple.h"

#include "apple_rtkit.h"
#include "apple_sart.h"
#include "apple_soc.h"
#include "gpt_policy.h"
#include "trim_check.h"
#include "trim_range.h"


extern void* gFDT;


#define TRACE_ALWAYS(x...)	dprintf("apple_nvme: " x)
#define TRACE_ERROR(x...)	dprintf("\33[33mapple_nvme:\33[0m " x)

#define APPLE_NVME_DRIVER_MODULE_NAME	"drivers/disk/apple_nvme/driver_v1"
#define APPLE_NVME_DEVICE_MODULE_NAME	"drivers/disk/apple_nvme/device_v1"
// shared with nvme_disk: both publish their disks as disk/nvme/<id>
#define NVME_DISK_DEVICE_ID_GENERATOR	"nvme_disk/device_id"

#define APPLE_NVME_SETTINGS		"apple_nvme"

// standard NVMe controller registers
#define NVME_CAP				0x00
#define NVME_VS					0x08
#define NVME_CC					0x14
#define  NVME_CC_EN				(1 << 0)
#define  NVME_CC_SHN_MASK		(3 << 14)
#define  NVME_CC_SHN_NORMAL		(1 << 14)
#define  NVME_CC_IOSQES			(6 << 16)	// 64 byte commands
#define  NVME_CC_IOCQES			(4 << 20)	// 16 byte completions
#define NVME_CSTS				0x1c
#define  NVME_CSTS_RDY			(1 << 0)
#define  NVME_CSTS_CFS			(1 << 1)
#define  NVME_CSTS_SHST_MASK	(3 << 2)
#define  NVME_CSTS_SHST_DONE	(2 << 2)
#define NVME_AQA				0x24
#define NVME_ASQ				0x28
#define NVME_ACQ				0x30
#define NVME_DB_ACQ				0x1004
#define NVME_DB_IOCQ			0x100c

// Apple's additions
#define ANS_MAX_PEND_CMDS_CTRL	0x1210
#define ANS_BOOT_STATUS			0x1300
#define  ANS_BOOT_STATUS_OK		0xde71ce55
#define ANS_MODESEL				0x1304
#define ANS_LINEAR_SQ_CTRL		0x24908
#define  ANS_LINEAR_SQ_CTRL_EN	(1 << 0)
#define ANS_LINEAR_ASQ_DB		0x2490c
#define ANS_LINEAR_IOSQ_DB		0x24910
#define ANS_NVMMU_NUM			0x28100
#define ANS_NVMMU_BASE_ASQ		0x28108
#define ANS_NVMMU_BASE_IOSQ		0x28110
#define ANS_NVMMU_TCB_INVAL		0x28118
#define ANS_NVMMU_TCB_STAT		0x28120

#define ANS_REGISTER_SIZE		0x40000
#define ANS_QUEUE_DEPTH			64
#define ANS_TCB_COUNT			128
	// the size of a queue's TCB array, whatever the queue's depth
#define ANS_DMA_ALIGNMENT		16384
	// the coprocessor's page size

#define NVME_PAGE_SIZE			4096
	// CC.MPS stays 0; also the size of the kernel's pages
#define NVME_PRP_LIST_ENTRIES	(NVME_PAGE_SIZE / 8)

#define NVME_ADMIN_DELETE_SQ	0x00
#define NVME_ADMIN_CREATE_SQ	0x01
#define NVME_ADMIN_DELETE_CQ	0x04
#define NVME_ADMIN_CREATE_CQ	0x05
#define NVME_ADMIN_IDENTIFY		0x06
#define  NVME_QUEUE_CONTIGUOUS	(1 << 0)
#define  NVME_CQ_INTERRUPT		(1 << 1)

#define NVME_CMD_FLUSH			0x00
#define NVME_CMD_WRITE			0x01
#define NVME_CMD_READ			0x02
#define NVME_CMD_DSM			0x09
#define  NVME_DSM_DEALLOCATE	(1 << 2)
	// command dword 11
#define NVME_ONCS_DSM			(1 << 2)
#define NVME_DSM_MAX_RANGES		256
	// a page of ranges: one command's worth

#define TCB_DMA_FROM_DEVICE		(1 << 0)
#define TCB_DMA_TO_DEVICE		(1 << 1)

#define APPLE_NVME_MAX_TRANSFER	(1024 * 1024)

#define BOOT_TIMEOUT			2000000
#define ENABLE_TIMEOUT			5000000
#define SHUTDOWN_TIMEOUT		5000000
#define ADMIN_TIMEOUT			5000000
#define IO_TIMEOUT				30000000
// how long a waiter trusts the interrupt before it looks itself
#define INTERRUPT_GRACE			20000
#define POLL_INTERVAL			200

struct nvme_command {
	uint8	opcode;
	uint8	flags;
	uint8	tag;
	uint8	reserved;
		// NVMe has a 16 bit command identifier here
	uint32	nsid;
	uint32	cdw2;
	uint32	cdw3;
	uint64	metadata;
	uint64	prp1;
	uint64	prp2;
	uint32	cdw10;
	uint32	cdw11;
	uint32	cdw12;
	uint32	cdw13;
	uint32	cdw14;
	uint32	cdw15;
} _PACKED;

struct nvme_completion {
	uint64	result;
	uint32	reserved;
		// NVMe has the submission queue's head and identifier here
	uint16	tag;
	uint16	status;
} _PACKED;

struct nvmmu_tcb {
	uint8	opcode;
	uint8	dma_flags;
	uint8	tag;
	uint8	unknown0;
	uint32	length;
		// as in the command: blocks minus one
	uint64	unknown1[2];
	uint64	prp1;
	uint64	prp2;
	uint64	unknown2[2];
	uint8	aes_iv[8];
	uint8	aes_unknown[64];
} _PACKED;

STATIC_ASSERT(sizeof(nvme_command) == 64);
STATIC_ASSERT(sizeof(nvme_completion) == 16);
STATIC_ASSERT(sizeof(nvmmu_tcb) == 128);


static device_manager_info* sDeviceManager;


static const uint8 kDriveIcon[] = {
	0x6e, 0x63, 0x69, 0x66, 0x08, 0x03, 0x01, 0x00, 0x00, 0x02, 0x00, 0x16,
	0x02, 0x3c, 0xc7, 0xee, 0x38, 0x9b, 0xc0, 0xba, 0x16, 0x57, 0x3e, 0x39,
	0xb0, 0x49, 0x77, 0xc8, 0x42, 0xad, 0xc7, 0x00, 0xff, 0xff, 0xd3, 0x02,
	0x00, 0x06, 0x02, 0x3c, 0x96, 0x32, 0x3a, 0x4d, 0x3f, 0xba, 0xfc, 0x01,
	0x3d, 0x5a, 0x97, 0x4b, 0x57, 0xa5, 0x49, 0x84, 0x4d, 0x00, 0x47, 0x47,
	0x47, 0xff, 0xa5, 0xa0, 0xa0, 0x02, 0x00, 0x16, 0x02, 0xbc, 0x59, 0x2f,
	0xbb, 0x29, 0xa7, 0x3c, 0x0c, 0xe4, 0xbd, 0x0b, 0x7c, 0x48, 0x92, 0xc0,
	0x4b, 0x79, 0x66, 0x00, 0x7d, 0xff, 0xd4, 0x02, 0x00, 0x06, 0x02, 0x38,
	0xdb, 0xb4, 0x39, 0x97, 0x33, 0xbc, 0x4a, 0x33, 0x3b, 0xa5, 0x42, 0x48,
	0x6e, 0x66, 0x49, 0xee, 0x7b, 0x00, 0x59, 0x67, 0x56, 0xff, 0xeb, 0xb2,
	0xb2, 0x03, 0xa7, 0xff, 0x00, 0x03, 0xff, 0x00, 0x00, 0x04, 0x01, 0x80,
	0x07, 0x0a, 0x06, 0x22, 0x3c, 0x22, 0x49, 0x44, 0x5b, 0x5a, 0x3e, 0x5a,
	0x31, 0x39, 0x25, 0x0a, 0x04, 0x22, 0x3c, 0x44, 0x4b, 0x5a, 0x31, 0x39,
	0x25, 0x0a, 0x04, 0x44, 0x4b, 0x44, 0x5b, 0x5a, 0x3e, 0x5a, 0x31, 0x0a,
	0x04, 0x22, 0x3c, 0x22, 0x49, 0x44, 0x5b, 0x44, 0x4b, 0x08, 0x02, 0x27,
	0x43, 0xb8, 0x14, 0xc1, 0xf1, 0x08, 0x02, 0x26, 0x43, 0x29, 0x44, 0x0a,
	0x05, 0x44, 0x5d, 0x49, 0x5d, 0x60, 0x3e, 0x5a, 0x3b, 0x5b, 0x3f, 0x08,
	0x0a, 0x07, 0x01, 0x06, 0x00, 0x0a, 0x00, 0x01, 0x00, 0x10, 0x01, 0x17,
	0x84, 0x00, 0x04, 0x0a, 0x01, 0x01, 0x01, 0x00, 0x0a, 0x02, 0x01, 0x02,
	0x00, 0x0a, 0x03, 0x01, 0x03, 0x00, 0x0a, 0x04, 0x01, 0x04, 0x10, 0x01,
	0x17, 0x85, 0x20, 0x04, 0x0a, 0x06, 0x01, 0x05, 0x30, 0x24, 0xb3, 0x99,
	0x01, 0x17, 0x82, 0x00, 0x04, 0x0a, 0x05, 0x01, 0x05, 0x30, 0x20, 0xb2,
	0xe6, 0x01, 0x17, 0x82, 0x00, 0x04
};


//	#pragma mark - controller


/*!	Memory the controller reads and writes by itself: physically contiguous
	and aligned to the coprocessor's pages. (m1n1 uses it without any cache
	maintenance, and so does this: the controller's DMA is coherent with the
	CPU caches.)
*/
struct dma_memory {
	area_id		area;
	uint8*		address;
	phys_addr_t	physical_address;
	size_t		size;
};


struct ans_queue {
	bool				admin;
	dma_memory			command_memory;
	dma_memory			completion_memory;
	dma_memory			tcb_memory;
	nvme_command*		commands;
	nvme_completion*	completions;
	nvmmu_tcb*			tcbs;
	uint32				head;
	uint32				phase;
		// completion queue: next entry, and the phase bit new entries have

	// the one command on its way (tag 0)
	bool				pending;
	bool				done;
	nvme_completion		completion;
};


class AppleNVMe {
public:
								AppleNVMe();
								~AppleNVMe();

			status_t			Init(fdt_device_module_info* fdt,
									fdt_device* device);
			void				Shutdown();

			status_t			ReadWrite(bool write, off_t offset,
									const generic_io_vec* vecs, uint32 count,
									generic_size_t length);
			status_t			Flush();
			status_t			Trim(fs_trim_data* trimData);

			// a system sleep
			status_t			Suspend();
			status_t			Resume();

			uint64				BlockCount() const { return fBlockCount; }
			uint32				BlockSize() const { return fBlockSize; }
			size_t				MaxTransferSize() const
									{ return fMaxTransferSize; }
			bool				IsWritable() const { return fWritable; }
			const char*			Model() const { return fModel; }
			const char*			Serial() const { return fSerial; }

private:
			uint32				_Read32(uint32 offset) const
									{ return fRegisters[offset / 4]; }
			void				_Write32(uint32 offset, uint32 value)
									{ fRegisters[offset / 4] = value; }
			void				_Write64(uint32 offset, uint64 value);
			status_t			_WaitStatus(uint32 mask, uint32 value,
									bigtime_t timeout);

			status_t			_AllocateQueue(ans_queue& queue, bool admin);
			void				_FreeQueue(ans_queue& queue);
			void				_ResetQueue(ans_queue& queue);

			status_t			_StartFirmware();
			status_t			_EnableController();
			status_t			_Identify();
			void				_ApplyPartitionPolicy();
			status_t			_ReadWriteLocked(bool write, off_t offset,
									const generic_io_vec* vecs, uint32 count,
									generic_size_t length);
	friend	size_t				read_partition_start(void* cookie,
									uint64_t first, const uint8_t** _data);
			bool				_MayWrite(uint64 block, uint64 count) const;
			status_t			_CreateIOQueue();
			void				_Stop();
			void				_StopController();
			void				_WaitWhileSuspended(MutexLocker& locker);
	static	void				_ShutdownHook(bool reboot, void* cookie);

			status_t			_Execute(ans_queue& queue,
									nvme_command& command, bigtime_t timeout,
									uint64* _result = NULL);
			bool				_ProcessCompletions(ans_queue& queue);
	static	int32				_InterruptHandler(void* data);

			mutex				fLock;
				// one command at a time, the mailbox, bring-up and shutdown
			spinlock			fQueueLock;
				// the completion queues, shared with the interrupt handler
			ConditionVariable	fCompletion;

			int					fNode;
			area_id				fRegisterArea;
			volatile uint32*	fRegisters;
			uint32				fInterrupt;
			bool				fInterruptInstalled;

			AppleSART			fSART;
			AppleRTKit			fRTKit;
			bool				fFirmwareStarted;
			bool				fControllerEnabled;
			bool				fIOQueueCreated;
			bool				fShutdownHook;
			bool				fDead;
				// a command timed out or the firmware crashed: nothing more
				// is sent, the controller may still be busy with our memory
			bool				fSuspended;
				// asleep: commands wait for fResumed
			bool				fPoweredOff;
				// its power domains are off for the sleep
			ConditionVariable	fResumed;
			uint32				fSuspends;
			bigtime_t			fLastResumeTime;

			ans_queue			fAdminQueue;
			ans_queue			fIOQueue;
			dma_memory			fPRPList;
			dma_memory			fIdentifyBuffer;
			dma_memory			fDSMBuffer;
				// the ranges of a trim
			bool				fDeallocate;
				// the controller has Dataset Management
			int64				fTrims;

			bool				fWritable;
			bool				fWritePolicy;
				// the partition table decides (no "writable" setting)
			apple_nvme_write_range fWriteRanges[APPLE_NVME_GPT_MAX_RANGES];
			uint32				fWriteRangeCount;
			uint64				fBlockCount;
			uint32				fBlockSize;
			size_t				fMaxTransferSize;
			char				fModel[41];
			char				fSerial[21];
			char				fFirmware[9];

			// statistics, for the log at shutdown
			int64				fCommands;
			int64				fPolledCompletions;
			int32				fStrayCompletions;
			int32				fTCBErrors;
};


static status_t
allocate_dma_memory(const char* name, size_t size, dma_memory& memory)
{
	size = ROUNDUP(size, ANS_DMA_ALIGNMENT);
	virtual_address_restrictions virtualRestrictions = {};
	virtualRestrictions.address_specification = B_ANY_KERNEL_ADDRESS;
	physical_address_restrictions physicalRestrictions = {};
	physicalRestrictions.alignment = ANS_DMA_ALIGNMENT;
		// no address limit: all memory is above 4 GB on these machines, and
		// the controller takes 64 bit addresses
	void* address;
	area_id area = create_area_etc(B_SYSTEM_TEAM, name, size, B_CONTIGUOUS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, 0, 0, &virtualRestrictions,
		&physicalRestrictions, &address);
	if (area < 0)
		return area;
	physical_entry entry;
	status_t status = get_memory_map(address, size, &entry, 1);
	if (status != B_OK) {
		delete_area(area);
		return status;
	}
	memset(address, 0, size);
	memory.area = area;
	memory.address = (uint8*)address;
	memory.physical_address = entry.address;
	memory.size = size;
	return B_OK;
}


static void
free_dma_memory(dma_memory& memory)
{
	if (memory.area >= 0)
		delete_area(memory.area);
	memory.area = -1;
	memory.address = NULL;
}


static void
copy_identify_string(char* to, size_t toSize, const uint8* from, size_t length)
{
	while (length > 0 && (from[length - 1] == ' ' || from[length - 1] == '\0'))
		length--;
	length = min_c(length, toSize - 1);
	memcpy(to, from, length);
	to[length] = '\0';
}


AppleNVMe::AppleNVMe()
	:
	fNode(-1),
	fRegisterArea(-1),
	fRegisters(NULL),
	fInterrupt(0),
	fInterruptInstalled(false),
	fRTKit("ans"),
	fFirmwareStarted(false),
	fControllerEnabled(false),
	fIOQueueCreated(false),
	fShutdownHook(false),
	fDead(false),
	fSuspended(false),
	fPoweredOff(false),
	fSuspends(0),
	fLastResumeTime(0),
	fDeallocate(false),
	fTrims(0),
	fWritable(false),
	fWritePolicy(false),
	fWriteRangeCount(0),
	fBlockCount(0),
	fBlockSize(0),
	fMaxTransferSize(0),
	fCommands(0),
	fPolledCompletions(0),
	fStrayCompletions(0),
	fTCBErrors(0)
{
	mutex_init(&fLock, "apple_nvme command");
	B_INITIALIZE_SPINLOCK(&fQueueLock);
	fCompletion.Init(this, "apple_nvme completion");
	fResumed.Init(this, "apple_nvme resumed");
	memset(&fAdminQueue, 0, sizeof(fAdminQueue));
	memset(&fIOQueue, 0, sizeof(fIOQueue));
	fAdminQueue.command_memory.area = fAdminQueue.completion_memory.area
		= fAdminQueue.tcb_memory.area = -1;
	fIOQueue.command_memory.area = fIOQueue.completion_memory.area
		= fIOQueue.tcb_memory.area = -1;
	fPRPList.area = fIdentifyBuffer.area = fDSMBuffer.area = -1;
	fModel[0] = fSerial[0] = fFirmware[0] = '\0';
}


AppleNVMe::~AppleNVMe()
{
	Shutdown();
	mutex_destroy(&fLock);
}


void
AppleNVMe::_Write64(uint32 offset, uint64 value)
{
	_Write32(offset, (uint32)value);
	_Write32(offset + 4, (uint32)(value >> 32));
}


status_t
AppleNVMe::_WaitStatus(uint32 mask, uint32 value, bigtime_t timeout)
{
	bigtime_t deadline = system_time() + timeout;
	while ((_Read32(NVME_CSTS) & mask) != value) {
		if (system_time() > deadline)
			return B_TIMED_OUT;
		// the firmware talks while it works
		fRTKit.Poll();
		snooze(100);
	}
	return B_OK;
}


status_t
AppleNVMe::_AllocateQueue(ans_queue& queue, bool admin)
{
	queue.admin = admin;
	status_t status = allocate_dma_memory("apple_nvme commands",
		ANS_QUEUE_DEPTH * sizeof(nvme_command), queue.command_memory);
	if (status == B_OK) {
		status = allocate_dma_memory("apple_nvme completions",
			ANS_QUEUE_DEPTH * sizeof(nvme_completion),
			queue.completion_memory);
	}
	if (status == B_OK) {
		status = allocate_dma_memory("apple_nvme tcbs",
			ANS_TCB_COUNT * sizeof(nvmmu_tcb), queue.tcb_memory);
	}
	if (status != B_OK)
		return status;
	queue.commands = (nvme_command*)queue.command_memory.address;
	queue.completions = (nvme_completion*)queue.completion_memory.address;
	queue.tcbs = (nvmmu_tcb*)queue.tcb_memory.address;
	_ResetQueue(queue);
	return B_OK;
}


void
AppleNVMe::_FreeQueue(ans_queue& queue)
{
	free_dma_memory(queue.command_memory);
	free_dma_memory(queue.completion_memory);
	free_dma_memory(queue.tcb_memory);
	queue.commands = NULL;
	queue.completions = NULL;
	queue.tcbs = NULL;
}


void
AppleNVMe::_ResetQueue(ans_queue& queue)
{
	memset(queue.commands, 0, queue.command_memory.size);
	memset(queue.completions, 0, queue.completion_memory.size);
	memset(queue.tcbs, 0, queue.tcb_memory.size);
	queue.head = 0;
	queue.phase = 1;
	queue.pending = false;
	queue.done = false;
}


//	#pragma mark - bring-up


status_t
AppleNVMe::Init(fdt_device_module_info* fdt, fdt_device* device)
{
	MutexLocker locker(fLock);

	uint64 base, size, coprocessorBase, coprocessorSize, interrupt;
	if (!fdt->get_reg(device, 0, &base, &size) || size < ANS_REGISTER_SIZE
		|| !fdt->get_reg(device, 1, &coprocessorBase, &coprocessorSize)
		|| !fdt->get_interrupt(device, 0, NULL, &interrupt)) {
		TRACE_ERROR("no registers or interrupt in the device tree\n");
		return B_BAD_DATA;
	}
	fInterrupt = interrupt;

	// the node again, in the kernel's own copy of the tree, for what the
	// bus manager has no calls for: power domains, the mailbox, the SART
	fNode = apple_fdt_node_at("apple,nvme-ans2", base);
	int length;
	const fdt32_t* phandle = fNode < 0 ? NULL
		: (const fdt32_t*)fdt_getprop(gFDT, fNode, "mboxes", &length);
	int mailboxNode = phandle == NULL || length < 4 ? -1
		: fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(*phandle));
	phandle = fNode < 0 ? NULL
		: (const fdt32_t*)fdt_getprop(gFDT, fNode, "apple,sart", &length);
	int sartNode = phandle == NULL || length < 4 ? -1
		: fdt_node_offset_by_phandle(gFDT, fdt32_to_cpu(*phandle));
	phys_addr_t mailboxBase;
	size_t mailboxSize;
	if (mailboxNode < 0 || sartNode < 0
		|| !apple_fdt_node_reg(mailboxNode, 0, &mailboxBase, &mailboxSize)) {
		TRACE_ERROR("no mailbox or SART in the device tree\n");
		return B_BAD_DATA;
	}

	void* settings = load_driver_settings(APPLE_NVME_SETTINGS);
	// No "writable" at all: the partition table decides, once the disk can
	// be read (_ApplyPartitionPolicy()).
	fWritePolicy = get_driver_parameter(settings, "writable", NULL, "true")
		== NULL;
	fWritable = !fWritePolicy && get_driver_boolean_parameter(settings,
		"writable", false, true);
	if (fWritable) {
		// "write_first_block" and "write_last_block" narrow what may be
		// written to one range of blocks (a partition): whoever tries the
		// write path on a disk that also holds macOS wants the rest out of
		// reach.
		const char* first = get_driver_parameter(settings,
			"write_first_block", NULL, NULL);
		const char* last = get_driver_parameter(settings, "write_last_block",
			NULL, NULL);
		fWriteRanges[0].first = first != NULL ? strtoull(first, NULL, 0) : 0;
		fWriteRanges[0].last = last != NULL ? strtoull(last, NULL, 0)
			: UINT64_MAX;
		fWriteRanges[0].index = 0;
		fWriteRangeCount = 1;
	}
	unload_driver_settings(settings);

	status_t status = apple_pmgr_power_on(fNode, "apple_nvme");
	if (status == B_OK)
		status = apple_pmgr_power_on(mailboxNode, "apple_nvme mailbox");
	if (status != B_OK)
		return status;

	void* address;
	fRegisterArea = map_physical_memory("apple_nvme registers", base,
		ANS_REGISTER_SIZE, B_ANY_KERNEL_ADDRESS,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, &address);
	if (fRegisterArea < 0)
		return fRegisterArea;
	fRegisters = (volatile uint32*)address;

	status = fSART.Init(sartNode);
	if (status == B_OK)
		status = fRTKit.Init(coprocessorBase, mailboxBase, &fSART);
	if (status == B_OK)
		status = _AllocateQueue(fAdminQueue, true);
	if (status == B_OK)
		status = _AllocateQueue(fIOQueue, false);
	if (status == B_OK) {
		status = allocate_dma_memory("apple_nvme prp list", NVME_PAGE_SIZE,
			fPRPList);
	}
	if (status == B_OK) {
		status = allocate_dma_memory("apple_nvme identify", NVME_PAGE_SIZE,
			fIdentifyBuffer);
	}
	if (status != B_OK)
		return status;

	TRACE_ALWAYS("registers %#" B_PRIx64 ", coprocessor %#" B_PRIx64
		", mailbox %#" B_PRIxPHYSADDR ", interrupt %" B_PRIu32 "\n", base,
		coprocessorBase, mailboxBase, fInterrupt);

	status = _StartFirmware();
	if (status == B_OK)
		status = _EnableController();
	if (status == B_OK)
		status = _Identify();
	if (status == B_OK)
		status = _CreateIOQueue();
	if (status == B_OK && fWritePolicy)
		_ApplyPartitionPolicy();
	if (status == B_OK && fDeallocate && fWritable) {
		status = allocate_dma_memory("apple_nvme trim ranges",
			NVME_DSM_MAX_RANGES * sizeof(apple_nvme_dsm_range), fDSMBuffer);
	}
	if (status != B_OK) {
		TRACE_ERROR("bring-up failed: %s\n", strerror(status));
		return status;
	}

	// a restart is a reset of the whole machine: the controller is told
	// before, as it is by every other system
	fShutdownHook = register_shutdown_hook(_ShutdownHook, this) == B_OK;

	TRACE_ALWAYS("%s, firmware %s: %" B_PRIu64 " blocks of %" B_PRIu32
		" bytes (%" B_PRIu64 " MiB), %s\n", fModel, fFirmware, fBlockCount,
		fBlockSize, fBlockCount * fBlockSize / (1024 * 1024),
		!fWritable ? "read-only"
			: fWritePolicy ? "writable: air/OS's partitions only"
			: "WRITABLE (driver settings)");
	for (uint32 i = 0; fWritable && i < fWriteRangeCount; i++) {
		if (fWriteRanges[i].first == 0 && fWriteRanges[i].last == UINT64_MAX)
			continue;
		TRACE_ALWAYS("writing only to blocks %" B_PRIu64 " to %" B_PRIu64
			"\n", fWriteRanges[i].first, fWriteRanges[i].last);
	}
	return B_OK;
}


struct partition_start_reader {
	AppleNVMe*	controller;
	dma_memory*	buffer;
};


/*!	The first block of a partition, for gpt_policy.h's look for a BFS
	superblock.
*/
size_t
read_partition_start(void* cookie, uint64_t first, const uint8_t** _data)
{
	partition_start_reader* reader = (partition_start_reader*)cookie;
	uint32 blockSize = reader->controller->BlockSize();
	*_data = NULL;
	if (reader->buffer->area < 0 || blockSize < 1024
		|| blockSize > reader->buffer->size) {
		return 0;
	}
	generic_io_vec vec = {
		(generic_addr_t)reader->buffer->physical_address, blockSize };
	if (first >= reader->controller->fBlockCount
		|| reader->controller->_ReadWriteLocked(false,
			(off_t)(first * blockSize), &vec, 1, blockSize) != B_OK) {
		return 0;
	}
	*_data = reader->buffer->address;
	return blockSize;
}


/*!	Without a "writable" setting: reads the GUID partition table and lets
	air/OS write its own partitions (gpt_policy.h), and nothing else. Any
	doubt about the table leaves the disk read-only. Called from Init(),
	with the lock held.
*/
void
AppleNVMe::_ApplyPartitionPolicy()
{
	fWritable = false;
	fWriteRangeCount = 0;

	dma_memory buffer;
	buffer.area = -1;
	const char* why = NULL;
	apple_nvme_gpt_header header = {};
	status_t status = allocate_dma_memory("apple_nvme partition table",
		fBlockSize, buffer);
	if (status == B_OK) {
		generic_io_vec vec = { (generic_addr_t)buffer.physical_address,
			fBlockSize };
		status = _ReadWriteLocked(false, fBlockSize, &vec, 1, fBlockSize);
	}
	if (status == B_OK) {
		why = apple_nvme_gpt_parse_header(buffer.address, fBlockSize,
			fBlockCount, header);
	}
	free_dma_memory(buffer);

	if (status == B_OK && why == NULL) {
		size_t size = ROUNDUP((size_t)header.entry_count * header.entry_size,
			fBlockSize);
		status = allocate_dma_memory("apple_nvme partition entries", size,
			buffer);
		for (size_t done = 0; status == B_OK && done < size;) {
			size_t chunk = min_c(size - done,
				ROUNDDOWN(fMaxTransferSize, fBlockSize));
			generic_io_vec vec = {
				(generic_addr_t)(buffer.physical_address + done), chunk };
			status = _ReadWriteLocked(false,
				(off_t)(header.entries_block * fBlockSize + done), &vec, 1,
				chunk);
			done += chunk;
		}
		if (status == B_OK) {
			dma_memory start;
			start.area = -1;
			if (allocate_dma_memory("apple_nvme partition start", fBlockSize,
					start) != B_OK) {
				start.area = -1;
			}
			partition_start_reader reader = { this, &start };
			why = apple_nvme_gpt_writable(header, buffer.address, size,
				fWriteRanges, B_COUNT_OF(fWriteRanges), &fWriteRangeCount,
				&read_partition_start, &reader);
			free_dma_memory(start);
		}
		free_dma_memory(buffer);
	}

	if (status != B_OK) {
		TRACE_ERROR("the partition table could not be read (%s): read-only\n",
			strerror(status));
		fWriteRangeCount = 0;
		return;
	}
	if (why != NULL) {
		TRACE_ALWAYS("%s: read-only\n", why);
		fWriteRangeCount = 0;
		return;
	}
	if (fWriteRangeCount == 0) {
		TRACE_ALWAYS("no partition of air/OS (BFS, or named \"airOS\") in "
			"the partition table: read-only\n");
		return;
	}
	for (uint32 i = 0; i < fWriteRangeCount; i++) {
		TRACE_ALWAYS("partition %" B_PRIu32 " (blocks %" B_PRIu64 " to %"
			B_PRIu64 ") is air/OS's: writable\n", fWriteRanges[i].index,
			fWriteRanges[i].first, fWriteRanges[i].last);
	}
	fWritable = true;
}


/*!	Whether \a count blocks from \a block lie inside one range that may be
	written.
*/
bool
AppleNVMe::_MayWrite(uint64 block, uint64 count) const
{
	if (!fWritable)
		return false;
	for (uint32 i = 0; i < fWriteRangeCount; i++) {
		if (apple_nvme_trim_writable(block, count, fWriteRanges[i].first,
				fWriteRanges[i].last)) {
			return true;
		}
	}
	return false;
}


status_t
AppleNVMe::_StartFirmware()
{
	if (fRTKit.IsRunning()) {
		// Whoever started it gave it buffers in memory that is ours now, and
		// may have left commands behind: not a state to build on.
		TRACE_ERROR("the coprocessor is already running (boot status %#"
			B_PRIx32 "); not touching it\n", _Read32(ANS_BOOT_STATUS));
		return B_BUSY;
	}

	// from here on Shutdown() has to stop the coprocessor again
	fFirmwareStarted = true;
	status_t status = fRTKit.Boot();
	if (status != B_OK)
		return status;

	bigtime_t deadline = system_time() + BOOT_TIMEOUT;
	while (_Read32(ANS_BOOT_STATUS) != ANS_BOOT_STATUS_OK) {
		if (system_time() > deadline) {
			TRACE_ERROR("the firmware did not get ready (boot status %#"
				B_PRIx32 ")\n", _Read32(ANS_BOOT_STATUS));
			return B_TIMED_OUT;
		}
		fRTKit.Poll();
		snooze(100);
	}
	return B_OK;
}


status_t
AppleNVMe::_EnableController()
{
	TRACE_ALWAYS("NVMe version %#" B_PRIx32 ", CAP %#" B_PRIx32 "%08" B_PRIx32
		", CC %#" B_PRIx32 ", CSTS %#" B_PRIx32 ", mode %#" B_PRIx32 "\n",
		_Read32(NVME_VS), _Read32(NVME_CAP + 4), _Read32(NVME_CAP),
		_Read32(NVME_CC), _Read32(NVME_CSTS), _Read32(ANS_MODESEL));

	// linear submission queues, as many commands on their way as there are
	// tags, and where the NVMMU finds the TCBs
	_Write32(ANS_LINEAR_SQ_CTRL, ANS_LINEAR_SQ_CTRL_EN);
	_Write32(ANS_MAX_PEND_CMDS_CTRL,
		(ANS_QUEUE_DEPTH << 16) | ANS_QUEUE_DEPTH);
	_Write32(ANS_NVMMU_NUM, ANS_TCB_COUNT - 1);
	_Write64(ANS_NVMMU_BASE_ASQ, fAdminQueue.tcb_memory.physical_address);
	_Write64(ANS_NVMMU_BASE_IOSQ, fIOQueue.tcb_memory.physical_address);
	_Write32(ANS_MODESEL, 0);

	// the standard part: admin queue, enable
	_Write32(NVME_CC, _Read32(NVME_CC) & ~NVME_CC_EN);
	status_t status = _WaitStatus(NVME_CSTS_RDY, 0, ENABLE_TIMEOUT);
	if (status != B_OK) {
		TRACE_ERROR("the controller does not get disabled (CSTS %#" B_PRIx32
			")\n", _Read32(NVME_CSTS));
		return status;
	}

	// The interrupt is level triggered and stays up while a completion
	// queue has entries nobody took: the handler has to be there first.
	status = install_io_interrupt_handler(fInterrupt, _InterruptHandler, this,
		0);
	if (status != B_OK) {
		TRACE_ERROR("no interrupt handler: %s\n", strerror(status));
		return status;
	}
	fInterruptInstalled = true;

	_Write64(NVME_ASQ, fAdminQueue.command_memory.physical_address);
	_Write64(NVME_ACQ, fAdminQueue.completion_memory.physical_address);
	_Write32(NVME_AQA, ((ANS_QUEUE_DEPTH - 1) << 16) | (ANS_QUEUE_DEPTH - 1));
	fControllerEnabled = true;
	_Write32(NVME_CC, NVME_CC_IOCQES | NVME_CC_IOSQES | NVME_CC_EN);
	status = _WaitStatus(NVME_CSTS_RDY, NVME_CSTS_RDY, ENABLE_TIMEOUT);
	if (status != B_OK) {
		TRACE_ERROR("the controller does not get ready (CSTS %#" B_PRIx32
			")\n", _Read32(NVME_CSTS));
	}
	return status;
}


status_t
AppleNVMe::_Identify()
{
	const uint8* data = fIdentifyBuffer.address;

	// the controller
	nvme_command command = {};
	command.opcode = NVME_ADMIN_IDENTIFY;
	command.prp1 = fIdentifyBuffer.physical_address;
	command.cdw10 = 1;
	status_t status = _Execute(fAdminQueue, command, ADMIN_TIMEOUT);
	if (status != B_OK) {
		TRACE_ERROR("identify controller: %s\n", strerror(status));
		return status;
	}
	copy_identify_string(fSerial, sizeof(fSerial), data + 4, 20);
	copy_identify_string(fModel, sizeof(fModel), data + 24, 40);
	copy_identify_string(fFirmware, sizeof(fFirmware), data + 64, 8);
	uint8 maxTransferShift = data[77];
	uint32 namespaces = B_LENDIAN_TO_HOST_INT32(*(const uint32*)(data + 516));
	uint16 optionalCommands = data[520] | (data[521] << 8);
	bool writeCache = (data[525] & 1) != 0;
	fDeallocate = (optionalCommands & NVME_ONCS_DSM) != 0;

	fMaxTransferSize = APPLE_NVME_MAX_TRANSFER;
	if (maxTransferShift != 0 && maxTransferShift < 8)
		fMaxTransferSize = (size_t)NVME_PAGE_SIZE << maxTransferShift;

	// its first namespace: the disk. (The others are small, hold data of
	// the firmware's and of Apple's boot loader, and have no partitions.)
	memset(fIdentifyBuffer.address, 0, NVME_PAGE_SIZE);
	command = {};
	command.opcode = NVME_ADMIN_IDENTIFY;
	command.nsid = 1;
	command.prp1 = fIdentifyBuffer.physical_address;
	command.cdw10 = 0;
	status = _Execute(fAdminQueue, command, ADMIN_TIMEOUT);
	if (status != B_OK) {
		TRACE_ERROR("identify namespace 1: %s\n", strerror(status));
		return status;
	}
	uint64 blockCount = B_LENDIAN_TO_HOST_INT64(*(const uint64*)data);
	uint8 format = data[26] & 0xf;
	const uint8* formatData = data + 128 + 4 * format;
	uint16 metadataSize = formatData[0] | (formatData[1] << 8);
	uint8 blockShift = formatData[2];

	TRACE_ALWAYS("%" B_PRIu32 " namespaces, largest transfer %" B_PRIuSIZE
		" bytes (MDTS %u), %svolatile write cache, optional commands %#x "
		"(%sTRIM); namespace 1: format %u, block shift %u, metadata %u\n",
		namespaces, fMaxTransferSize, maxTransferShift,
		writeCache ? "" : "no ", optionalCommands, fDeallocate ? "" : "no ",
		format, blockShift, metadataSize);

	// What the transfer code relies on: whole pages per block, no metadata.
	// Apple's disks have 4096 byte blocks.
	if (blockCount == 0 || blockShift < 12 || blockShift > 16
		|| metadataSize != 0) {
		TRACE_ERROR("unsupported namespace format\n");
		return B_NOT_SUPPORTED;
	}
	fBlockCount = blockCount;
	fBlockSize = 1 << blockShift;
	if (fMaxTransferSize < fBlockSize)
		return B_NOT_SUPPORTED;
	return B_OK;
}


status_t
AppleNVMe::_CreateIOQueue()
{
	nvme_command command = {};
	command.opcode = NVME_ADMIN_CREATE_CQ;
	command.prp1 = fIOQueue.completion_memory.physical_address;
	command.cdw10 = 1 | ((ANS_QUEUE_DEPTH - 1) << 16);
	command.cdw11 = NVME_QUEUE_CONTIGUOUS | NVME_CQ_INTERRUPT;
	status_t status = _Execute(fAdminQueue, command, ADMIN_TIMEOUT);
	if (status != B_OK) {
		TRACE_ERROR("create completion queue: %s\n", strerror(status));
		return status;
	}

	command = {};
	command.opcode = NVME_ADMIN_CREATE_SQ;
	command.prp1 = fIOQueue.command_memory.physical_address;
	command.cdw10 = 1 | ((ANS_QUEUE_DEPTH - 1) << 16);
	command.cdw11 = NVME_QUEUE_CONTIGUOUS | (1 << 16);
		// completions go to queue 1
	status = _Execute(fAdminQueue, command, ADMIN_TIMEOUT);
	if (status != B_OK) {
		TRACE_ERROR("create submission queue: %s\n", strerror(status));
		command = {};
		command.opcode = NVME_ADMIN_DELETE_CQ;
		command.cdw10 = 1;
		_Execute(fAdminQueue, command, ADMIN_TIMEOUT);
		return status;
	}
	fIOQueueCreated = true;
	return B_OK;
}


/*!	Leaves the controller the way the boot loaders do: queues deleted, a
	normal NVMe shutdown, the firmware asleep, its CPU stopped and the device
	reset. Also the way out of a failed bring-up.
*/
void
AppleNVMe::Shutdown()
{
	// not with fLock held: the hook may be running, and takes it
	if (fShutdownHook) {
		unregister_shutdown_hook(_ShutdownHook, this);
		fShutdownHook = false;
	}
	_Stop();
}


void
AppleNVMe::_ShutdownHook(bool reboot, void* cookie)
{
	// The file systems were synced. What still comes afterwards fails.
	((AppleNVMe*)cookie)->_Stop();
}


void
AppleNVMe::_Stop()
{
	MutexLocker locker(fLock);
	if (fRegisters == NULL)
		return;

	_StopController();

	_FreeQueue(fAdminQueue);
	_FreeQueue(fIOQueue);
	free_dma_memory(fPRPList);
	free_dma_memory(fIdentifyBuffer);
	free_dma_memory(fDSMBuffer);
	delete_area(fRegisterArea);
	fRegisterArea = -1;
	fRegisters = NULL;
}


/*!	Queues deleted, a normal NVMe shutdown (which writes the controller's
	cache out), the interrupt handler gone, the firmware asleep, its CPU
	stopped and the device reset: the boot loaders' state, from which
	_StartFirmware() starts it. The memory stays.
*/
void
AppleNVMe::_StopController()
{
	ASSERT_LOCKED_MUTEX(&fLock);

	if (fIOQueueCreated && !fDead) {
		nvme_command command = {};
		command.opcode = NVME_ADMIN_DELETE_SQ;
		command.cdw10 = 1;
		if (_Execute(fAdminQueue, command, ADMIN_TIMEOUT) != B_OK)
			TRACE_ERROR("delete submission queue failed\n");
		command = {};
		command.opcode = NVME_ADMIN_DELETE_CQ;
		command.cdw10 = 1;
		if (_Execute(fAdminQueue, command, ADMIN_TIMEOUT) != B_OK)
			TRACE_ERROR("delete completion queue failed\n");
	}
	fIOQueueCreated = false;

	if (fControllerEnabled) {
		_Write32(NVME_CC, (_Read32(NVME_CC) & ~NVME_CC_SHN_MASK)
			| NVME_CC_SHN_NORMAL);
		if (_WaitStatus(NVME_CSTS_SHST_MASK, NVME_CSTS_SHST_DONE,
				SHUTDOWN_TIMEOUT) != B_OK) {
			TRACE_ERROR("the controller does not shut down (CSTS %#" B_PRIx32
				")\n", _Read32(NVME_CSTS));
		}
		_Write32(NVME_CC, _Read32(NVME_CC) & ~NVME_CC_EN);
		if (_WaitStatus(NVME_CSTS_RDY, 0, ENABLE_TIMEOUT) != B_OK) {
			TRACE_ERROR("the controller does not get disabled (CSTS %#"
				B_PRIx32 ")\n", _Read32(NVME_CSTS));
		}
		fControllerEnabled = false;
	}

	if (fInterruptInstalled) {
		remove_io_interrupt_handler(fInterrupt, _InterruptHandler, this);
		fInterruptInstalled = false;
	}

	if (fFirmwareStarted) {
		fRTKit.Sleep();
		apple_pmgr_reset(fNode, "apple_nvme");
		fFirmwareStarted = false;
		TRACE_ALWAYS("shut down after %" B_PRId64 " commands (%" B_PRId64
			" trims, %" B_PRId64 " completions found without an interrupt, %"
			B_PRId32 " stray, %" B_PRId32 " NVMMU errors)\n", fCommands,
			fTrims, fPolledCompletions, fStrayCompletions, fTCBErrors);
	}
	fSART.Clear();
}


void
AppleNVMe::_WaitWhileSuspended(MutexLocker& locker)
{
	while (fSuspended) {
		ConditionVariableEntry entry;
		fResumed.Add(&entry);
		locker.Unlock();
		entry.Wait();
		locker.Lock();
	}
}


/*!	The device manager's suspend hook: the controller goes down as for a
	restart. What the file systems wrote was synced before; the shutdown
	makes the controller write its own cache out.
*/
status_t
AppleNVMe::Suspend()
{
	// (read before the lock: reading the file may need this disk)
	void* settings = load_driver_settings(APPLE_NVME_SETTINGS);
	bool suspend = get_driver_boolean_parameter(settings, "sleep_suspend",
		false, true);
	bool powerOff = get_driver_boolean_parameter(settings, "sleep_power_off",
		false, true);
	unload_driver_settings(settings);
	if (!suspend)
		return B_OK;

	MutexLocker locker(fLock);
	if (fRegisters == NULL || fDead || !fIOQueueCreated || fSuspended)
		return B_OK;

	bigtime_t start = system_time();
	status_t flushStatus = B_OK;
	if (fWritable) {
		nvme_command command = {};
		command.opcode = NVME_CMD_FLUSH;
		command.nsid = 1;
		flushStatus = _Execute(fIOQueue, command, IO_TIMEOUT);
	}
	fSuspended = true;
	_StopController();

	status_t powerStatus = B_OK;
	if (powerOff) {
		// "apcie0" (apcie_st) depends on "ans" (ans2): the child first
		int length;
		const fdt32_t* domains = (const fdt32_t*)fdt_getprop(gFDT, fNode,
			"power-domains", &length);
		int count = domains != NULL ? length / 4 : 0;
		for (int i = count - 1; i >= 0 && powerStatus == B_OK; i--)
			powerStatus = apple_pmgr_power_off_index(fNode, i, "apple_nvme");
		fPoweredOff = true;
	}
	fSuspends++;
	TRACE_ALWAYS("asleep (sleep %" B_PRIu32 "): flush %s, power domains %s, "
		"in %" B_PRId64 " ms\n", fSuspends, strerror(flushStatus),
		powerOff ? strerror(powerStatus) : "left on",
		(system_time() - start) / 1000);
	return B_OK;
}


/*!	Brings the controller up again as at boot. Commands that came meanwhile
	go out afterwards. If it does not come up, it is tried once more; then
	the disk is given up (every command fails).
*/
status_t
AppleNVMe::Resume()
{
	MutexLocker locker(fLock);
	if (!fSuspended)
		return B_OK;

	bigtime_t start = system_time();
	status_t status = B_OK;
	for (int attempt = 0; attempt < 2; attempt++) {
		if (attempt > 0) {
			TRACE_ERROR("resume: %s; once more\n", strerror(status));
			_StopController();
		}
		if (fPoweredOff) {
			status = apple_pmgr_power_on(fNode, "apple_nvme");
			if (status != B_OK)
				continue;
		}
		_ResetQueue(fAdminQueue);
		_ResetQueue(fIOQueue);
		status = _StartFirmware();
		if (status == B_OK)
			status = _EnableController();
		if (status == B_OK)
			status = _CreateIOQueue();
		if (status == B_OK)
			break;
	}
	fPoweredOff = false;
	if (status != B_OK) {
		TRACE_ERROR("the controller did not come back from the sleep: %s; "
			"the disk is given up\n", strerror(status));
		fDead = true;
	}
	fSuspended = false;
	fResumed.NotifyAll();
	fLastResumeTime = system_time() - start;
	TRACE_ALWAYS("awake (sleep %" B_PRIu32 "): %s in %" B_PRId64 " ms\n",
		fSuspends, strerror(status), fLastResumeTime / 1000);
	return status;
}


//	#pragma mark - commands


/*!	Takes what the controller has completed off \a queue. Called with
	fQueueLock held, by the interrupt handler or by a waiter that lost
	patience.
*/
bool
AppleNVMe::_ProcessCompletions(ans_queue& queue)
{
	if (queue.completions == NULL)
		return false;

	bool found = false;
	while (true) {
		memory_full_barrier();
		nvme_completion completion = queue.completions[queue.head];
		if ((uint32)(completion.status & 1) != queue.phase)
			break;
		found = true;

		if (queue.pending && completion.tag == 0) {
			queue.completion = completion;
			queue.pending = false;
			queue.done = true;
		} else
			fStrayCompletions++;

		// the command's memory is the controller's no longer
		if (completion.tag < ANS_TCB_COUNT)
			memset(&queue.tcbs[completion.tag], 0, sizeof(nvmmu_tcb));
		memory_write_barrier();
		_Write32(ANS_NVMMU_TCB_INVAL, completion.tag);
		if (_Read32(ANS_NVMMU_TCB_STAT) != 0)
			fTCBErrors++;

		if (++queue.head == ANS_QUEUE_DEPTH) {
			queue.head = 0;
			queue.phase ^= 1;
		}
		_Write32(queue.admin ? NVME_DB_ACQ : NVME_DB_IOCQ, queue.head);
	}
	return found;
}


int32
AppleNVMe::_InterruptHandler(void* data)
{
	AppleNVMe* self = (AppleNVMe*)data;

	SpinLocker locker(self->fQueueLock);
	bool found = self->_ProcessCompletions(self->fIOQueue);
	found |= self->_ProcessCompletions(self->fAdminQueue);
	if (!found)
		return B_UNHANDLED_INTERRUPT;
	self->fCompletion.NotifyAll();
	return B_INVOKE_SCHEDULER;
}


/*!	Runs one command and waits for it. fLock is held: there is one command
	on its way at any time, on either queue, and it has tag 0.
*/
status_t
AppleNVMe::_Execute(ans_queue& queue, nvme_command& command,
	bigtime_t timeout, uint64* _result)
{
	ASSERT_LOCKED_MUTEX(&fLock);

	// The last line of defence for what is on the disk: nothing but reads
	// while the device is read-only, and never an admin command that this
	// driver has no use for (format, namespace management, firmware, ...).
	if (queue.admin) {
		switch (command.opcode) {
			case NVME_ADMIN_DELETE_SQ:
			case NVME_ADMIN_CREATE_SQ:
			case NVME_ADMIN_DELETE_CQ:
			case NVME_ADMIN_CREATE_CQ:
			case NVME_ADMIN_IDENTIFY:
				break;
			default:
				return B_NOT_ALLOWED;
		}
	} else if (command.opcode != NVME_CMD_READ) {
		if (!fWritable)
			return B_READ_ONLY_DEVICE;
		if (command.opcode != NVME_CMD_WRITE
			&& command.opcode != NVME_CMD_FLUSH
			&& (command.opcode != NVME_CMD_DSM || !fDeallocate)) {
			return B_NOT_ALLOWED;
		}
	}

	if (fDead || fRegisters == NULL)
		return B_DEV_NOT_READY;
	// the firmware's log, its buffer requests, its crash report
	if (fRTKit.Poll() != B_OK && fRTKit.HasCrashed()) {
		fDead = true;
		return B_DEV_NOT_READY;
	}
	if ((_Read32(NVME_CSTS) & NVME_CSTS_CFS) != 0) {
		TRACE_ERROR("the controller reports a fatal error (CSTS %#" B_PRIx32
			")\n", _Read32(NVME_CSTS));
		fDead = true;
		return B_DEV_NOT_READY;
	}

	const uint8 tag = 0;
	command.tag = tag;
	queue.commands[tag] = command;

	nvmmu_tcb& tcb = queue.tcbs[tag];
	memset(&tcb, 0, sizeof(tcb));
	tcb.opcode = command.opcode;
	if (command.prp1 != 0) {
		// the two low bits of an NVMe opcode are the direction of its data
		if ((command.opcode & 1) != 0)
			tcb.dma_flags |= TCB_DMA_TO_DEVICE;
		if ((command.opcode & 2) != 0)
			tcb.dma_flags |= TCB_DMA_FROM_DEVICE;
	}
	tcb.tag = tag;
	tcb.length = command.cdw12 & 0xffff;
	tcb.prp1 = command.prp1;
	tcb.prp2 = command.prp2;

	InterruptsSpinLocker queueLocker(fQueueLock);
	queue.pending = true;
	queue.done = false;
	// command, TCB and PRP list have to be in memory before the doorbell
	memory_full_barrier();
	_Write32(queue.admin ? ANS_LINEAR_ASQ_DB : ANS_LINEAR_IOSQ_DB, tag);
	fCommands++;

	bigtime_t start = system_time();
	while (!queue.done) {
		ConditionVariableEntry entry;
		fCompletion.Add(&entry);
		queueLocker.Unlock();
		bigtime_t waited = system_time() - start;
		status_t status = entry.Wait(B_RELATIVE_TIMEOUT,
			waited < INTERRUPT_GRACE ? INTERRUPT_GRACE : POLL_INTERVAL);
		queueLocker.Lock();
		if (queue.done)
			break;
		if (status == B_TIMED_OUT && _ProcessCompletions(queue)) {
			// the interrupt should have told us
			if (fPolledCompletions++ == 0) {
				queueLocker.Unlock();
				TRACE_ERROR("a completion came without its interrupt\n");
				queueLocker.Lock();
			}
			continue;
		}
		if (system_time() - start > timeout) {
			// The controller may still be working on it, with the memory
			// the command names: nothing may reuse the slot or that memory.
			queue.pending = false;
			fDead = true;
			queueLocker.Unlock();
			TRACE_ERROR("command %#x on the %s queue timed out (CSTS %#"
				B_PRIx32 "); giving the controller up\n", command.opcode,
				queue.admin ? "admin" : "I/O", _Read32(NVME_CSTS));
			return B_TIMED_OUT;
		}
	}
	nvme_completion completion = queue.completion;
	queueLocker.Unlock();

	uint16 status = completion.status >> 1;
	if (status != 0) {
		TRACE_ERROR("command %#x on the %s queue failed: status type %u code "
			"%#x%s\n", command.opcode, queue.admin ? "admin" : "I/O",
			(status >> 8) & 7, status & 0xff,
			(status & 0x4000) != 0 ? " (do not retry)" : "");
		return B_IO_ERROR;
	}
	if (_result != NULL)
		*_result = completion.result;
	return B_OK;
}


status_t
AppleNVMe::ReadWrite(bool write, off_t offset, const generic_io_vec* vecs,
	uint32 count, generic_size_t length)
{
	if (write && !fWritable)
		return B_READ_ONLY_DEVICE;
	if (write && fBlockSize != 0 && length != 0 && offset >= 0
		&& !_MayWrite((uint64)offset / fBlockSize,
			((uint64)offset + length - 1) / fBlockSize
				- (uint64)offset / fBlockSize + 1)) {
		TRACE_ERROR("write to blocks %" B_PRIu64 " to %" B_PRIu64 " refused: "
			"outside what may be written\n", (uint64)offset / fBlockSize,
			((uint64)offset + length - 1) / fBlockSize);
		return B_READ_ONLY_DEVICE;
	}
	if (fBlockSize == 0 || length == 0 || offset < 0
		|| offset % fBlockSize != 0 || length % fBlockSize != 0
		|| length > fMaxTransferSize
		|| (uint64)offset / fBlockSize + length / fBlockSize > fBlockCount) {
		return B_BAD_VALUE;
	}

	MutexLocker locker(fLock);
	_WaitWhileSuspended(locker);
	return _ReadWriteLocked(write, offset, vecs, count, length);
}


/*!	ReadWrite() with the lock held (and the arguments checked): also for
	the reads of Init(), which holds it.
*/
status_t
AppleNVMe::_ReadWriteLocked(bool write, off_t offset,
	const generic_io_vec* vecs, uint32 count, generic_size_t length)
{
	if (fPRPList.address == NULL)
		return B_DEV_NOT_READY;

	// One PRP entry per page: the first two are in the command, and with
	// more than two the second is the address of a list of all the others.
	// The DMAResource hands out whole pages only.
	uint64* list = (uint64*)fPRPList.address;
	uint64 first = 0, second = 0;
	uint32 pages = 0;
	generic_size_t total = 0;
	for (uint32 i = 0; i < count; i++) {
		if (((vecs[i].base | vecs[i].length) & (NVME_PAGE_SIZE - 1)) != 0)
			return B_BAD_VALUE;
		for (generic_size_t done = 0; done < vecs[i].length;
				done += NVME_PAGE_SIZE) {
			uint64 page = vecs[i].base + done;
			if (pages == 0)
				first = page;
			else if (pages == 1)
				second = page;
			if (pages >= 1) {
				if (pages - 1 >= NVME_PRP_LIST_ENTRIES)
					return B_BAD_VALUE;
				list[pages - 1] = B_HOST_TO_LENDIAN_INT64(page);
			}
			pages++;
		}
		total += vecs[i].length;
	}
	if (total != length)
		return B_BAD_VALUE;

	uint64 block = offset / fBlockSize;
	nvme_command command = {};
	command.opcode = write ? NVME_CMD_WRITE : NVME_CMD_READ;
	command.nsid = 1;
	command.prp1 = first;
	command.prp2 = pages > 2 ? fPRPList.physical_address : second;
	command.cdw10 = (uint32)block;
	command.cdw11 = (uint32)(block >> 32);
	command.cdw12 = length / fBlockSize - 1;
	return _Execute(fIOQueue, command, IO_TIMEOUT);
}


status_t
AppleNVMe::Flush()
{
	// nothing can have been written
	if (!fWritable)
		return B_OK;

	MutexLocker locker(fLock);
	_WaitWhileSuspended(locker);
	nvme_command command = {};
	command.opcode = NVME_CMD_FLUSH;
	command.nsid = 1;
	return _Execute(fIOQueue, command, IO_TIMEOUT);
}


/*!	Deallocates the byte ranges of \a trimData (offsets on the whole disk)
	with Dataset Management commands of up to 256 ranges each. Partial
	blocks at either end of a range are left alone. Every range is checked
	against the disk and the writable range before the first command; one
	outside the writable range refuses the whole request, as a write would
	be refused.
*/
status_t
AppleNVMe::Trim(fs_trim_data* trimData)
{
	trimData->trimmed_size = 0;
	if (!fWritable)
		return B_READ_ONLY_DEVICE;
	if (!fDeallocate)
		return B_UNSUPPORTED;
	if (fBlockSize == 0 || fBlockCount > (uint64)INT64_MAX / fBlockSize
		|| trimData->range_count > NVME_DSM_MAX_RANGES) {
		return B_BAD_VALUE;
	}
	if (trimData->range_count == 0)
		return B_OK;

	const uint64 deviceSize = fBlockCount * fBlockSize;
	uint64 total = 0;
	for (uint32 i = 0; i < trimData->range_count; i++) {
		uint64 lba, blocks;
		if (!nvme_normalize_trim_range(deviceSize, fBlockSize,
				trimData->ranges[i].offset, trimData->ranges[i].size, lba,
				blocks)) {
			return B_BAD_VALUE;
		}
		if (blocks != 0 && !_MayWrite(lba, blocks)) {
			TRACE_ERROR("trim of blocks %" B_PRIu64 " to %" B_PRIu64
				" refused: outside what may be written\n", lba,
				lba + blocks - 1);
			return B_READ_ONLY_DEVICE;
		}
		total += blocks;
	}
	if (total == 0)
		return B_OK;

	MutexLocker locker(fLock);
	_WaitWhileSuspended(locker);
	if (fDSMBuffer.address == NULL)
		return B_DEV_NOT_READY;
	apple_nvme_dsm_range* ranges = (apple_nvme_dsm_range*)fDSMBuffer.address;

	// a range of the command has at most 2^32 - 1 blocks
	NVMeTrimBatch batch(NVME_DSM_MAX_RANGES, UINT32_MAX, 0);
	auto submit = [&]() -> status_t {
		if (batch.Count() == 0)
			return B_OK;
		nvme_command command = {};
		command.opcode = NVME_CMD_DSM;
		command.nsid = 1;
		command.prp1 = fDSMBuffer.physical_address;
		command.cdw10 = batch.Count() - 1;
		command.cdw11 = NVME_DSM_DEALLOCATE;
		status_t status = _Execute(fIOQueue, command, IO_TIMEOUT);
		if (status != B_OK)
			return status;
		if (fTrims++ == 0) {
			TRACE_ALWAYS("first trim: %u ranges, %" B_PRIu64 " blocks from "
				"block %" B_PRIu64 "\n", (unsigned)batch.Count(),
				batch.Blocks(), B_LENDIAN_TO_HOST_INT64(ranges[0].starting_lba));
		}
		trimData->trimmed_size += batch.Blocks() * fBlockSize;
		batch.Reset();
		return B_OK;
	};

	for (uint32 i = 0; i < trimData->range_count; i++) {
		uint64 lba, blocks;
		nvme_normalize_trim_range(deviceSize, fBlockSize,
			trimData->ranges[i].offset, trimData->ranges[i].size, lba, blocks);
		while (blocks != 0) {
			uint32 count = batch.Add(blocks);
			if (count == 0) {
				status_t status = submit();
				if (status != B_OK)
					return status;
				continue;
			}
			apple_nvme_dsm_range& range = ranges[batch.Count() - 1];
			range.attributes = 0;
			range.length = B_HOST_TO_LENDIAN_INT32(count);
			range.starting_lba = B_HOST_TO_LENDIAN_INT64(lba);
			lba += count;
			blocks -= count;
		}
	}
	return submit();
}


//	#pragma mark - device module API


struct apple_nvme_info {
	device_node*	node;
	AppleNVMe*		controller;
	DMAResource*	dma_resource;
	IOScheduler*	scheduler;
};


static status_t
do_io(void* cookie, IOOperation* operation)
{
	apple_nvme_info* info = (apple_nvme_info*)cookie;

	status_t status = info->controller->ReadWrite(operation->IsWrite(),
		operation->Offset(), operation->Vecs(), operation->VecCount(),
		operation->Length());
	info->scheduler->OperationCompleted(operation, status,
		status == B_OK ? operation->Length() : 0);
	return status;
}


static void
apple_nvme_uninit_device(void* cookie)
{
	apple_nvme_info* info = (apple_nvme_info*)cookie;

	delete info->scheduler;
	info->scheduler = NULL;
	delete info->dma_resource;
	info->dma_resource = NULL;
	delete info->controller;
	info->controller = NULL;
}


static status_t
apple_nvme_init_device(void* _info, void** _cookie)
{
	apple_nvme_info* info = (apple_nvme_info*)_info;

	device_node* parent = sDeviceManager->get_parent_node(info->node);
	fdt_device_module_info* fdt;
	fdt_device* device;
	status_t status = sDeviceManager->get_driver(parent,
		(driver_module_info**)&fdt, (void**)&device);
	sDeviceManager->put_node(parent);
	if (status != B_OK)
		return status;

	info->controller = new(std::nothrow) AppleNVMe;
	if (info->controller == NULL)
		return B_NO_MEMORY;
	status = info->controller->Init(fdt, device);

	if (status == B_OK) {
		// Whole pages, so that every one is a PRP entry; as many as the
		// largest transfer has. No address limit: the controller takes
		// 64 bit addresses, and there is no memory below 4 GB anyway.
		dma_restrictions restrictions = {};
		restrictions.alignment = NVME_PAGE_SIZE;
		restrictions.max_transfer_size = info->controller->MaxTransferSize();
		restrictions.max_segment_count
			= info->controller->MaxTransferSize() / NVME_PAGE_SIZE;

		info->dma_resource = new(std::nothrow) DMAResource;
		status = info->dma_resource == NULL ? B_NO_MEMORY
			: info->dma_resource->Init(restrictions,
				info->controller->BlockSize(), 1, 1);
	}
	if (status == B_OK) {
		info->scheduler = new(std::nothrow) IOSchedulerSimple(
			info->dma_resource);
		status = info->scheduler == NULL ? B_NO_MEMORY
			: info->scheduler->Init("apple_nvme");
	}
	if (status != B_OK) {
		apple_nvme_uninit_device(info);
		return status;
	}
	info->scheduler->SetCallback(do_io, info);
	info->scheduler->SetDeviceCapacity(info->controller->BlockCount()
		* info->controller->BlockSize());

	*_cookie = info;
	return B_OK;
}


static status_t
apple_nvme_open(void* _info, const char* path, int openMode, void** _cookie)
{
	*_cookie = _info;
	return B_OK;
}


static status_t
apple_nvme_close(void* cookie)
{
	return B_OK;
}


static status_t
apple_nvme_free(void* cookie)
{
	return B_OK;
}


static status_t
apple_nvme_io(void* cookie, io_request* request)
{
	apple_nvme_info* info = (apple_nvme_info*)cookie;
	AppleNVMe* controller = info->controller;

	status_t status = B_OK;
	off_t size = controller->BlockCount() * controller->BlockSize();
	if (request->IsWrite() && !controller->IsWritable())
		status = B_READ_ONLY_DEVICE;
	else if (request->Offset() < 0 || request->Offset() > size
		|| request->Length() > (generic_size_t)(size - request->Offset())) {
		status = ERANGE;
	}
	if (status != B_OK) {
		request->SetStatusAndNotify(status);
		return status;
	}
	return info->scheduler->ScheduleRequest(request);
}


/*!	read() and write() end at the end of the disk, with what fits: the disk's
	size is no multiple of the sizes programs read with.
*/
static status_t
read_write(apple_nvme_info* info, bool write, off_t position, void* buffer,
	size_t* _length)
{
	AppleNVMe* controller = info->controller;
	size_t length = *_length;
	*_length = 0;

	if (write && !controller->IsWritable())
		return B_READ_ONLY_DEVICE;
	off_t size = controller->BlockCount() * controller->BlockSize();
	if (position < 0 || position > size)
		return B_BAD_VALUE;
	if (length > (uint64)(size - position))
		length = size - position;
	if (length == 0)
		return write ? B_DEVICE_FULL : B_OK;

	IORequest request;
	status_t status = request.Init(position, (addr_t)buffer, length, write, 0);
	if (status != B_OK)
		return status;
	status = info->scheduler->ScheduleRequest(&request);
	if (status != B_OK)
		return status;
	status = request.Wait(0, 0);
	*_length = request.TransferredBytes();
	return status;
}


static status_t
apple_nvme_read(void* cookie, off_t position, void* buffer, size_t* _length)
{
	return read_write((apple_nvme_info*)cookie, false, position, buffer,
		_length);
}


static status_t
apple_nvme_write(void* cookie, off_t position, const void* buffer,
	size_t* _length)
{
	return read_write((apple_nvme_info*)cookie, true, position, (void*)buffer,
		_length);
}


static status_t
apple_nvme_ioctl(void* cookie, uint32 op, void* buffer, size_t length)
{
	apple_nvme_info* info = (apple_nvme_info*)cookie;
	AppleNVMe* controller = info->controller;

	switch (op) {
		case B_GET_MEDIA_STATUS:
		{
			status_t mediaStatus = B_OK;
			return user_memcpy(buffer, &mediaStatus, sizeof(status_t));
		}

		case B_GET_DEVICE_SIZE:
		{
			size_t size = controller->BlockCount() * controller->BlockSize();
			return user_memcpy(buffer, &size, sizeof(size_t));
		}

		case B_GET_GEOMETRY:
		{
			if (buffer == NULL || length > sizeof(device_geometry))
				return B_BAD_VALUE;

			device_geometry geometry;
			devfs_compute_geometry_size(&geometry, controller->BlockCount(),
				controller->BlockSize());
			geometry.bytes_per_physical_sector = controller->BlockSize();
			geometry.device_type = B_DISK;
			geometry.removable = false;
			geometry.read_only = !controller->IsWritable();
			geometry.write_once = false;
			return user_memcpy(buffer, &geometry, length);
		}

		case B_GET_DEVICE_NAME:
		{
			status_t status = user_strlcpy((char*)buffer, controller->Model(),
				length);
			return status < B_OK ? status : B_OK;
		}

		case B_GET_DEVICE_SERIAL_NUMBER:
		{
			status_t status = user_strlcpy((char*)buffer, controller->Serial(),
				length);
			return status < B_OK ? status : B_OK;
		}

		case B_GET_ICON_NAME:
			return user_strlcpy((char*)buffer, "devices/drive-harddisk",
				B_FILE_NAME_LENGTH);

		case B_GET_VECTOR_ICON:
		{
			device_icon iconData;
			if (length != sizeof(device_icon))
				return B_BAD_VALUE;
			if (user_memcpy(&iconData, buffer, sizeof(device_icon)) != B_OK)
				return B_BAD_ADDRESS;

			if (iconData.icon_size >= (int32)sizeof(kDriveIcon)) {
				// the pointer in the structure is the caller's as well
				if (!IS_USER_ADDRESS(iconData.icon_data)
					|| user_memcpy(iconData.icon_data, kDriveIcon,
						sizeof(kDriveIcon)) != B_OK) {
					return B_BAD_ADDRESS;
				}
			}

			iconData.icon_size = sizeof(kDriveIcon);
			return user_memcpy(buffer, &iconData, sizeof(device_icon));
		}

		case B_FLUSH_DRIVE_CACHE:
			return controller->Flush();

		case B_TRIM_DEVICE:
			// devfs has copied the ranges into the kernel and moved them by
			// the partition's offset
			if (buffer == NULL || IS_USER_ADDRESS(buffer))
				return B_BAD_ADDRESS;
			return controller->Trim((fs_trim_data*)buffer);
	}

	return B_DEV_INVALID_IOCTL;
}


//	#pragma mark - driver module API


static bool
has_string(fdt_device_module_info* fdt, fdt_device* device,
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


static float
apple_nvme_supports_device(device_node* parent)
{
	const char* bus;
	if (sDeviceManager->get_attr_string(parent, B_DEVICE_BUS, &bus, false)
			!= B_OK || strcmp(bus, "fdt") != 0) {
		return 0.0f;
	}
	fdt_device_module_info* fdt;
	fdt_device* device;
	if (sDeviceManager->get_driver(parent, (driver_module_info**)&fdt,
			(void**)&device) != B_OK) {
		return 0.0f;
	}
	if (!has_string(fdt, device, "compatible", "apple,nvme-ans2"))
		return 0.0f;
	if (fdt->get_prop(device, "status", NULL) != NULL
		&& !has_string(fdt, device, "status", "okay")
		&& !has_string(fdt, device, "status", "ok")) {
		return 0.0f;
	}
	return 1.0f;
}


static status_t
apple_nvme_register_device(device_node* parent)
{
	device_attr attrs[] = {
		{ B_DEVICE_PRETTY_NAME, B_STRING_TYPE,
			{ .string = "Apple NVMe (ANS)" } },
		{ NULL }
	};

	return sDeviceManager->register_node(parent, APPLE_NVME_DRIVER_MODULE_NAME,
		attrs, NULL, NULL);
}


static status_t
apple_nvme_init_driver(device_node* node, void** _cookie)
{
	apple_nvme_info* info = (apple_nvme_info*)calloc(1,
		sizeof(apple_nvme_info));
	if (info == NULL)
		return B_NO_MEMORY;
	info->node = node;
	*_cookie = info;
	return B_OK;
}


static void
apple_nvme_uninit_driver(void* cookie)
{
	apple_nvme_info* info = (apple_nvme_info*)cookie;
	// uninit_device() is skipped if init_device() failed half way
	apple_nvme_uninit_device(info);
	free(info);
}


static status_t
apple_nvme_suspend(void* cookie, int32 state)
{
	apple_nvme_info* info = (apple_nvme_info*)cookie;
	if (info->controller == NULL)
		return B_OK;
	return info->controller->Suspend();
}


static status_t
apple_nvme_resume(void* cookie)
{
	apple_nvme_info* info = (apple_nvme_info*)cookie;
	if (info->controller == NULL)
		return B_OK;
	return info->controller->Resume();
}


static status_t
apple_nvme_register_child_devices(void* cookie)
{
	apple_nvme_info* info = (apple_nvme_info*)cookie;

	int32 id = sDeviceManager->create_id(NVME_DISK_DEVICE_ID_GENERATOR);
	if (id < 0)
		return id;

	char name[64];
	snprintf(name, sizeof(name), "disk/nvme/%" B_PRId32 "/raw", id);

	status_t status = sDeviceManager->publish_device(info->node, name,
		APPLE_NVME_DEVICE_MODULE_NAME);
	if (status != B_OK)
		sDeviceManager->free_id(NVME_DISK_DEVICE_ID_GENERATOR, id);
	return status;
}


module_dependency module_dependencies[] = {
	{ B_DEVICE_MANAGER_MODULE_NAME, (module_info**)&sDeviceManager },
	{ NULL }
};

struct device_module_info sAppleNVMeDevice = {
	{
		APPLE_NVME_DEVICE_MODULE_NAME,
		0,
		NULL
	},

	apple_nvme_init_device,
	apple_nvme_uninit_device,
	NULL,	// remove

	apple_nvme_open,
	apple_nvme_close,
	apple_nvme_free,
	apple_nvme_read,
	apple_nvme_write,
	apple_nvme_io,
	apple_nvme_ioctl,

	NULL,	// select
	NULL,	// deselect
};

struct driver_module_info sAppleNVMeDriver = {
	{
		APPLE_NVME_DRIVER_MODULE_NAME,
		0,
		NULL
	},

	apple_nvme_supports_device,
	apple_nvme_register_device,
	apple_nvme_init_driver,
	apple_nvme_uninit_driver,
	apple_nvme_register_child_devices,
	NULL,	// rescan
	NULL,	// removed
	apple_nvme_suspend,
	apple_nvme_resume,
};

module_info* modules[] = {
	(module_info*)&sAppleNVMeDriver,
	(module_info*)&sAppleNVMeDevice,
	NULL
};
