/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Native command queuing: a drive gets up to 31 reads and writes at once.

	A port works in one of two ways at any time. Either one command runs in
	slot 0, as for a drive that cannot queue (ahci_port.cpp): everything but
	reads and writes, and those too if they cannot be queued. Or any number of
	queued commands run in the other slots. ATA does not allow to mix the two;
	the gate (StartTransfer(), _AcquireTag()) lets a command of the first kind
	wait until the queue is empty, and new queued commands behind it. So a
	FLUSH CACHE still comes after everything that was reported as written.

	The interrupt handler only notes which commands are done; the queue thread
	reports them. When a drive reports an error, it drops all commands it has.
	The queue thread then gets the port going again and reports all of them as
	failed, for the upper layers to repeat them. For a while after that, the
	port does not queue, so that the repeated commands run one at a time, and
	only the one that is to blame fails again. After too many errors, the port
	does not queue anymore at all.
*/


#include "ahci_port.h"

#include <new>
#include <string.h>
#include <strings.h>

#include <KernelExport.h>

#include <ATACommands.h>
#include <ATAInfoBlock.h>
#include <util/AutoLock.h>
#include <util/BitUtils.h>

#include "ahci_controller.h"
#include "ahci_quirks.h"
#include "sata_request.h"
#include "util.h"


#define ERROR(a...) dprintf("ahci: " a)


// NCQ commands take a drive as long as it needs to work off its queue, and it
// may have to spin up first.
static const bigtime_t kQueueTimeout = 30000000;

// How often the queue thread looks after the running commands.
static const bigtime_t kQueueCheckInterval = 1000000;

// How long the port runs one command at a time after an error.
static const bigtime_t kQueuePause = 10000000;

// The errors after which queuing is given up: those that point to a problem
// with queuing itself, or with the link, and all of them.
static const uint32 kMaxQueueProtocolErrors = 3;
static const uint32 kMaxQueueErrors = 12;


struct AHCIPort::QueuedCommand {
	scsi_ccb*					request;
	volatile command_table*		table;
	volatile prd*				prds;
	bigtime_t					startTime;
};


/*!	Sets up queuing, if the controller and the drive with the given identify
	data can do it. Called whenever the drive was identified, as it may have
	been replaced.
*/
void
AHCIPort::InitQueue(const ata_device_infoblock& ataData, uint32 driveQuirks)
{
	uint32 tags = 0;
	if (!fIsATAPI && fRegs->sig == SATA_SIG_ATA && fUse48BitCommands
		&& ataData.native_command_queuing_supported
		&& !ataData.word_76_bit_0_reserved
			// else the drive did not fill in the word (0xffff)
		&& fController->CanQueue(driveQuirks)) {
		// Slot 0 is for the commands that are not queued.
		int depth = min_c(fController->fCommandSlotCount,
			ataData.max_queue_depth_minus_one + 1);
		tags = (depth >= 32 ? 0xffffffff : (1u << depth) - 1) & ~1u;
		if (depth < 3)
			tags = 0;
	}

	// Two INQUIRY commands may get here at the same time. (Memory must not be
	// allocated while the port is stopped: it may have to be written back to
	// this disk to get some.)
	MutexLocker locker(fQueueInitLock);
	if (tags == fQueueTags)
		return;

	if (tags != 0 && fQueue == NULL && _AllocateQueue() != B_OK) {
		ERROR("port %d: no memory for command queuing\n", fIndex);
		return;
	}

	if (StartTransfer() != B_OK)
		return;
	fQueueTags = tags;
	fFreeTags = tags;
	fQueueErrors = 0;
	fQueueProtocolErrors = 0;
	FinishTransfer();

	if (tags != 0) {
		dprintf("ahci: port %d: native command queuing, %d commands\n", fIndex,
			count_set_bits(tags));
	}
}


status_t
AHCIPort::_AllocateQueue()
{
	QueuedCommand* queue = new(std::nothrow) QueuedCommand[
		COMMAND_LIST_ENTRY_COUNT];
	if (queue == NULL)
		return B_NO_MEMORY;

	const size_t tableSize = sizeof(command_table)
		+ sizeof(prd) * PRD_TABLE_ENTRY_COUNT;
	STATIC_ASSERT(tableSize % 128 == 0);

	char* address;
	phys_addr_t physicalAddress;
	fQueueArea = alloc_mem((void**)&address, &physicalAddress,
		tableSize * COMMAND_LIST_ENTRY_COUNT,
		B_KERNEL_READ_AREA | B_KERNEL_WRITE_AREA, "AHCI command queue",
		(fController->fRegs->cap & CAP_S64A) != 0);
	if (fQueueArea < B_OK) {
		delete[] queue;
		return fQueueArea;
	}
	memset(address, 0, tableSize * COMMAND_LIST_ENTRY_COUNT);

	for (int i = 1; i < COMMAND_LIST_ENTRY_COUNT; i++) {
		queue[i].request = NULL;
		queue[i].table = (command_table*)(address + i * tableSize);
		queue[i].prds = (prd*)(queue[i].table + 1);

		const phys_addr_t tableAddress = physicalAddress + i * tableSize;
		fCommandList[i].ctba = LO32(tableAddress);
		fCommandList[i].ctbau = HI32(tableAddress);
	}
	memory_full_barrier();

	fQueueThread = spawn_kernel_thread(&_QueueThreadEntry, "ahci queue",
		B_URGENT_DISPLAY_PRIORITY + 1, this);
	if (fQueueThread < B_OK) {
		delete_area(fQueueArea);
		fQueueArea = -1;
		delete[] queue;
		return fQueueThread;
	}

	fQueue = queue;
	resume_thread(fQueueThread);
	return B_OK;
}


/*!	Ends the queue thread, which reports what is still running as failed. The
	caller has made sure that the port gets no new commands.
*/
void
AHCIPort::UninitQueue()
{
	if (fQueue == NULL)
		return;

	cpu_status state = disable_interrupts();
	acquire_spinlock(&fSpinlock);
	fQueueTerminating = true;
	fQueueCondition.NotifyAll();
	release_spinlock(&fSpinlock);
	restore_interrupts(state);

	wait_for_thread(fQueueThread, NULL);
}


/*!	Frees the memory; the controller must not use it anymore. */
void
AHCIPort::FreeQueue()
{
	if (fQueue == NULL)
		return;

	delete_area(fQueueArea);
	fQueueArea = -1;
	delete[] fQueue;
	fQueue = NULL;
}


//	#pragma mark - the gate


/*!	Waits until nothing else runs on the port, and keeps it that way until
	FinishTransfer().
*/
status_t
AHCIPort::StartTransfer()
{
	status_t status;
	do {
		status = acquire_sem(fRequestSem);
	} while (status == B_INTERRUPTED);
	if (status != B_OK)
		return status;

	MutexLocker locker(fGateLock);
	while (fQueuedTurn)
		fGateCondition.Wait(&fGateLock);
	fExclusive = true;
	while (fFreeTags != fQueueTags)
		fGateCondition.Wait(&fGateLock);
	locker.Unlock();

	// What came in late from a command before must not end the next one.
	while (acquire_sem_etc(fResponseSem, 1, B_RELATIVE_TIMEOUT, 0) == B_OK) {}
	return B_OK;
}


void
AHCIPort::FinishTransfer()
{
	MutexLocker locker(fGateLock);
	fExclusive = false;
	if (fQueuedWaiting > 0) {
		// Let them have a turn, before the next command that wants the port
		// for itself.
		fQueuedTurn = true;
		fGateCondition.NotifyAll();
	}
	locker.Unlock();

	release_sem(fRequestSem);
}


bool
AHCIPort::_CanQueue() const
{
	return fQueueTags != 0 && !fDMAFailed
		&& fQueueProtocolErrors < kMaxQueueProtocolErrors
		&& fQueueErrors < kMaxQueueErrors
		&& (fQueuePauseEnd == 0 || system_time() >= fQueuePauseEnd);
}


/*!	Waits for a free slot, and returns it, or -1 if the port does not queue
	(anymore).
*/
int
AHCIPort::_AcquireTag()
{
	MutexLocker locker(fGateLock);

	bool canQueue = _CanQueue();
	while (canQueue && (fExclusive || fFreeTags == 0)) {
		fQueuedWaiting++;
		fGateCondition.Wait(&fGateLock);
		fQueuedWaiting--;
		canQueue = _CanQueue();
	}

	if (fQueuedTurn) {
		fQueuedTurn = false;
		fGateCondition.NotifyAll();
	}

	if (!canQueue)
		return -1;

	const int tag = ffs(fFreeTags) - 1;
	fFreeTags &= ~(1u << tag);
	return tag;
}


void
AHCIPort::_ReleaseTag(int tag)
{
	MutexLocker locker(fGateLock);
	fFreeTags |= 1u << tag;
	if (fQueuedWaiting > 0 || (fExclusive && fFreeTags == fQueueTags))
		fGateCondition.NotifyAll();
}


//	#pragma mark - commands


/*!	Starts a read or write as a queued command. Its end is reported by the
	queue thread.

	\return \c false, if the caller has to run it as the only command.
*/
bool
AHCIPort::QueueReadWrite(scsi_ccb* request, uint64 lba, size_t sectorCount,
	bool isWrite)
{
	if (fQueueTags == 0)
		return false;

#if defined(__aarch64__)
	// There is only one buffer for what the controller cannot reach.
	if (!IsDirectDMA(request->sg_list, request->sg_count,
			request->data_length))
		return false;
#endif

	const int tag = _AcquireTag();
	if (tag < 0)
		return false;

	QueuedCommand& command = fQueue[tag];

	int prdCount = 0;
	if (FillPrdTable(command.prds, &prdCount, PRD_TABLE_ENTRY_COUNT,
			request->sg_list, request->sg_count, request->data_length)
				!= B_OK) {
		_ReleaseTag(tag);
		return false;
	}
#if defined(__aarch64__)
	ahci_dma_sync(request->sg_list, request->sg_count, request->data_length);
#endif

	sata_request sataRequest(request);
	sataRequest.SetQueuedCommand(isWrite, lba, sectorCount, tag);
	memcpy((char*)command.table->cfis, sataRequest.FIS(), 20);

	volatile command_list_entry& entry = fCommandList[tag];
	entry.prdtl_flags_cfl = 0;
	entry.cfl = 5;
		// 20 bytes, length in DWORDS
	if (isWrite)
		entry.w = 1;
	entry.prdtl = prdCount;
	entry.prdbc = 0;

	command.request = request;
	command.startTime = system_time();

	const uint32 bit = 1u << tag;

	cpu_status state = disable_interrupts();
	acquire_spinlock(&fSpinlock);

	if (fQueueStopped) {
		// The queue thread is about to clean up after an error, and takes care
		// of this one as well.
		fUnsentTags |= bit;
	} else {
		fActiveTags |= bit;
		memory_full_barrier();
		fRegs->sact = bit;
		fRegs->ci = bit;
		FlushPostedWrites();

		if (fQueueIdle) {
			// have the thread look after the command
			fQueueIdle = false;
			fQueueCondition.NotifyAll();
		}
	}

	release_spinlock(&fSpinlock);
	restore_interrupts(state);
	return true;
}


/*!	Notes which commands are done.
	Must be called with \c fSpinlock held and interrupts turned off.
*/
void
AHCIPort::_CheckQueue()
{
	const uint32 done = fActiveTags & ~fRegs->sact;
	if (done == 0)
		return;

	fActiveTags &= ~done;
	fDoneTags |= done;
	fQueueCondition.NotifyAll();
}


/*!	The part of the interrupt handler for queued commands. \a interrupts are
	those that were pending.
	Must be called with \c fSpinlock held and interrupts turned off.
*/
void
AHCIPort::QueueInterrupt(uint32 interrupts)
{
	if ((interrupts & PORT_INT_QUEUE_ERROR) != 0) {
		// The commands that are done by now cannot be told apart reliably from
		// those the drive has dropped: all of them are repeated.
		fQueueStopped = true;
		fQueueErrorInterrupts |= interrupts & PORT_INT_QUEUE_ERROR;
		fQueueCondition.NotifyAll();
		return;
	}

	_CheckQueue();
}


/*static*/ status_t
AHCIPort::_QueueThreadEntry(void* self)
{
	((AHCIPort*)self)->_QueueThread();
	return B_OK;
}


void
AHCIPort::_QueueThread()
{
	bool idle = false;

	while (true) {
		InterruptsSpinLocker locker(fSpinlock);

		const uint32 done = fDoneTags;
		fDoneTags = 0;
		if (done == 0 && !fQueueStopped) {
			if (fQueueTerminating) {
				if (fActiveTags == 0)
					return;
				fQueueStopped = true;
				continue;
			}

			// Sleep until there is something to do. As long as there are
			// commands, look after them from time to time.
			ConditionVariableEntry entry;
			fQueueCondition.Add(&entry);
			fQueueIdle = idle && fActiveTags == 0;
			const bool wait = fQueueIdle;
			locker.Unlock();

			status_t status = entry.Wait(wait ? 0 : B_RELATIVE_TIMEOUT,
				wait ? 0 : kQueueCheckInterval);
			idle = status == B_TIMED_OUT;
			if (idle)
				_CheckTimeouts();
			continue;
		}

		const bool stopped = fQueueStopped;
		locker.Unlock();

		memory_full_barrier();
		for (uint32 tags = done; tags != 0; tags &= tags - 1)
			_FinishQueued(ffs(tags) - 1, NULL);

		if (stopped)
			_RecoverQueue();
	}
}


/*!	Looks for commands that are done although no interrupt said so, and for
	those that take too long.
*/
void
AHCIPort::_CheckTimeouts()
{
	const bigtime_t now = system_time();

	InterruptsSpinLocker locker(fSpinlock);
	if (fQueueStopped)
		return;

	_CheckQueue();

	for (uint32 tags = fActiveTags; tags != 0; tags &= tags - 1) {
		if (now - fQueue[ffs(tags) - 1].startTime > kQueueTimeout) {
			fQueueStopped = true;
			break;
		}
	}
}


/*!	Gives the slot free, and tells the SCSI manager that its command is done,
	or that it has failed, with the task file \a error, if there is one.
*/
void
AHCIPort::_FinishQueued(int tag, const QueueError* error)
{
	scsi_ccb* request = fQueue[tag].request;
	fQueue[tag].request = NULL;

#if defined(__aarch64__)
	// what the CPU may have loaded of it during the transfer
	if ((request->flags & SCSI_DIR_MASK) == SCSI_DIR_IN) {
		ahci_dma_sync(request->sg_list, request->sg_count,
			request->data_length);
	}
#endif

	_ReleaseTag(tag);

	sata_request sataRequest(request);
	if (error == NULL)
		sataRequest.SetResult(ATA_STATUS_DEVICE_READY, request->data_length);
	else if (error->tag == tag)
		sataRequest.SetResult(error->status | (error->error << 8), 0);
	else
		request->subsys_status = SCSI_REQ_ABORTED;

	gSCSI->finished(request, 1);
}


/*!	Gets the port going again after an error or a timeout, and reports all
	commands it had as failed.
*/
void
AHCIPort::_RecoverQueue()
{
	InterruptsSpinLocker locker(fSpinlock);
	uint32 tags = fActiveTags | fDoneTags;
	const uint32 interrupts = fQueueErrorInterrupts;
	const bool terminating = fQueueTerminating;
	fActiveTags = 0;
	fDoneTags = 0;
	fQueueErrorInterrupts = 0;
	locker.Unlock();
		// From here on the interrupt handler takes this for a port with a
		// single command. No other thread sends one: the slots are not free.

	const uint32 taskFile = fRegs->tfd;
	ERROR("port %d: %s with queued commands %#" B_PRIx32 ", interrupts %#"
		B_PRIx32 ", active %#" B_PRIx32 ", task file %#" B_PRIx32 "\n", fIndex,
		interrupts != 0 ? "error" : terminating ? "stopped" : "timeout", tags,
		interrupts, fRegs->sact, taskFile);

	// If it was the drive that has reported an error, it waits for us to read
	// what happened, and is fine after that. Everything else needs a reset.
	QueueError error = {-1, 0, 0};
	bool recovered = false;
	if (interrupts == PORT_INT_TFE && !terminating
		&& (taskFile & (ATA_STATUS_BUSY | ATA_STATUS_DATA_REQUEST)) == 0
		&& Disable()) {
		_ClearErrorRegister();
		fRegs->is = fRegs->is;
		FlushPostedWrites();
		recovered = Enable() && _ReadQueueError(error) == B_OK;
	}
	if (terminating)
		Disable();
	else if (!recovered && PortReset(true) != B_OK) {
		fDMAFailed = true;
		fDevicePresent = false;
	}
	fPortReset = false;
	fError = false;

	MutexLocker gateLocker(fGateLock);
	fQueueErrors++;
	if (!recovered)
		fQueueProtocolErrors++;
	fQueuePauseEnd = system_time() + kQueuePause;
	if (fQueueErrors == kMaxQueueErrors
		|| (!recovered && fQueueProtocolErrors == kMaxQueueProtocolErrors)) {
		ERROR("port %d: too many errors, no more command queuing\n", fIndex);
	}
	gateLocker.Unlock();

	if (error.tag >= 0) {
		ERROR("port %d: command %d has failed: status %#x, error %#x\n",
			fIndex, error.tag, error.status, error.error);
	}

	locker.Lock();
	tags |= fUnsentTags;
	fUnsentTags = 0;
	fQueueErrorInterrupts = 0;
	fQueueStopped = false;
	locker.Unlock();

	for (; tags != 0; tags &= tags - 1)
		_FinishQueued(ffs(tags) - 1, &error);
}


/*!	Reads the drive's log about the error of a queued command. This also makes
	the drive accept commands again.
*/
status_t
AHCIPort::_ReadQueueError(QueueError& _error)
{
	uint8 log[512];
	memset(log, 0, sizeof(log));

	sata_request request;
	request.SetData(log, sizeof(log));
	request.SetATA48Command(ATA_COMMAND_READ_LOG_EXT,
		ATA_LOG_QUEUED_ERROR, 1);

	int taskFile = 0;
	size_t transferred = 0;
	status_t status = RunCommand(&request, false, 5000000, &taskFile,
		&transferred);
	if (status != B_OK)
		return status;
	if ((taskFile & (ATA_STATUS_ERROR | ATA_STATUS_DEVICE_FAULT)) != 0)
		return B_ERROR;

	uint8 sum = 0;
	for (size_t i = 0; i < sizeof(log); i++)
		sum += log[i];
	if (transferred != sizeof(log) || sum != 0) {
		ERROR("port %d: error log is invalid\n", fIndex);
		return B_BAD_DATA;
	}

	if ((log[0] & 0x80) == 0) {
		// else it was not a queued command
		_error.tag = log[0] & 0x1f;
		_error.status = log[2] | ATA_STATUS_ERROR;
			// The command did not succeed, whatever the drive says here.
		_error.error = log[3];
	}
	return B_OK;
}
