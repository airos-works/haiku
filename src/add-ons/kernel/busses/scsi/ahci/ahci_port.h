/*
 * Copyright 2007-2008, Marcus Overhagen. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _AHCI_PORT_H
#define _AHCI_PORT_H


#include <ATAInfoBlock.h>
#include <arch/atomic.h>
#include <condition_variable.h>
#include <lock.h>

#include "ahci_defs.h"


class AHCIController;
class sata_request;

// how long, and how often, a port is asked for its device after a reset
static const bigtime_t kResetTimeout = 500000;
static const bigtime_t kResetPollInterval = 10000;

#if defined(__aarch64__)
// One command is active per port. Bound its private DMA payload and let the
// SCSI manager split larger disk requests before they reach the controller
// (unless direct DMA hands the controller the request's own memory: util.h).
static const size_t kAHCIMaxDMATransfer = 128 * 1024;
#endif
class AHCIPort {
public:
				AHCIPort(AHCIController *controller, int index);
				~AHCIPort();

	status_t	Init1();
	status_t	Init2();
	bool		PollReset(bigtime_t waited, bigtime_t timeout);
	void		Init3();
	void		Uninit();

	void		Interrupt();
	void		InterruptErrorHandler(uint32 is);


	void		ScsiExecuteRequest(scsi_ccb *request);
	uchar		ScsiAbortRequest(scsi_ccb *request);
	uchar		ScsiTerminateRequest(scsi_ccb *request);
	uchar		ScsiResetDevice();
	void		ScsiGetRestrictions(bool *isATAPI, bool *noAutoSense, uint32 *maxBlocks);

private:
	void		ScsiTestUnitReady(scsi_ccb *request);
	void		ScsiInquiry(scsi_ccb *request);
	void		ScsiVPDInquiry(scsi_ccb* request, ata_device_infoblock* ataData);

	void		ScsiReadCapacity(scsi_ccb *request);
	void		ScsiReadCapacity16(scsi_ccb *request);
	void		ScsiReadWrite(scsi_ccb *request, uint64 lba, size_t sectorCount, bool isWrite);
	void		ScsiSynchronizeCache(scsi_ccb *request);
	void		ScsiUnmap(scsi_ccb* request,
					struct scsi_unmap_parameter_list* unmapBlocks);

	void		ExecuteSataRequest(sata_request *request, bool isWrite = false);

	status_t	RunCommand(sata_request *request, bool isWrite,
					bigtime_t timeout, int *_taskFile,
					size_t *_bytesTransferred);

	status_t	PortReset(bool force = false);
	status_t	StartPortReset(bool force = false);
	status_t	FinishPortReset();
	status_t	Probe();

	bool		Enable();
	bool		Disable();

	void		FlushPostedWrites();
	void		DumpD2HFis();
	void		DumpHBAState();

	status_t	StartTransfer();
	status_t	WaitForTransfer(int *tfd, bigtime_t timeout);
	void		FinishTransfer();

	inline	void				_ClearErrorRegister();

//	uint8 *		SetCommandFis(volatile command_list_entry *cmd, volatile fis *fis, const void *data, size_t dataSize);
	status_t	FillPrdTable(volatile prd *prdTable, int *prdCount, int prdMax, const void *data, size_t dataSize);
	status_t	FillPrdTable(volatile prd *prdTable, int *prdCount, int prdMax, const physical_entry *sgTable, int sgCount, size_t dataSize);
#if defined(__aarch64__)
	bool		IsDirectDMA(const physical_entry *sgTable, int sgCount, size_t dataSize);
#endif

	// ahci_queue.cpp
	struct QueuedCommand;
	struct QueueError {
		int8	tag;
		uint8	status;
		uint8	error;
	};

	void		InitLinkPower(const ata_device_infoblock &ataData,
					uint32 driveQuirks);
	void		SetLinkPower(bool enable);

	void		InitQueue(const ata_device_infoblock &ataData,
					uint32 driveQuirks);
	void		UninitQueue();
	void		FreeQueue();
	bool		QueueReadWrite(scsi_ccb *request, uint64 lba,
					size_t sectorCount, bool isWrite);
	void		QueueInterrupt(uint32 interrupts);

	status_t	_AllocateQueue();
	bool		_CanQueue() const;
	int			_AcquireTag();
	void		_ReleaseTag(int tag);
	void		_CheckQueue();
	void		_CheckTimeouts();
	void		_FinishQueued(int tag, const QueueError *error);
	void		_RecoverQueue();
	status_t	_ReadQueueError(QueueError &_error);
	void		_QueueThread();
	static status_t	_QueueThreadEntry(void *self);

private:
	AHCIController*			fController;
	int						fIndex;
	volatile ahci_port *	fRegs;
	area_id					fArea;
#if defined(__aarch64__)
	area_id					fDMAArea;
	void*					fDMABuffer;
	phys_addr_t				fDMAAddress;
#endif
	bool					fDMAFailed;
	uint32					fDirectTransfers;
	uint32					fCopiedTransfers;
		// with direct DMA: reported at powers of two
	spinlock						fSpinlock;
	volatile uint32					fCommandsActive;
	sem_id							fRequestSem;
	sem_id							fResponseSem;
	bool							fDevicePresent;
	bool							fUse48BitCommands;
	uint32							fSectorSize;
	uint32							fPhysicalSectorSize;
	uint64							fSectorCount;
	bool							fIsATAPI;
	bool							fTestUnitReadyActive;
	bool							fPortReset;
	bool							fResetPending;
									// a reset was started, and the port did
									// not decide yet if it has a device
	bool							fLinkUp;
	bigtime_t						fNoDeviceSince;
	bool							fError;
	bool							fLinkPower;
									// the link sleeps while the port is idle
	bool							fFlushSupported;
	bool							fFlushExtSupported;
	bool							fTrimSupported;
	bool							fTrimReturnsZeros;
	uint32							fMaxTrimRangeBlocks;
	uint64							fMaxTrimSectors;
									// that one command may trim

	// Which commands may run: protected by fGateLock.
	mutex							fGateLock;
	ConditionVariable				fGateCondition;
	bool							fExclusive;
									// a command has the port for itself, or
									// waits until the queue is empty
	bool							fQueuedTurn;
									// ... has to let the queued ones go first
	int32							fQueuedWaiting;
	uint32							fQueueTags;
									// the slots for queued commands, 0: the
									// port does not queue
	uint32							fFreeTags;

	// The state of the queued commands: protected by fSpinlock.
	uint32							fActiveTags;
	uint32							fDoneTags;
	uint32							fUnsentTags;
									// not sent, because the queue was stopped
	uint32							fQueueErrorInterrupts;
	bool							fQueueStopped;
	bool							fQueueIdle;
									// the thread needs to be told of a new
									// command
	bool							fQueueTerminating;

	uint32							fQueueErrors;
	uint32							fQueueProtocolErrors;
	bigtime_t						fQueuePauseEnd;

	mutex							fQueueInitLock;
	QueuedCommand*					fQueue;
	area_id							fQueueArea;
	thread_id						fQueueThread;
	ConditionVariable				fQueueCondition;

	volatile fis *					fFIS;
	volatile command_list_entry *	fCommandList;
	volatile command_table *		fCommandTable;
	volatile prd *					fPRDTable;
};


void
AHCIPort::_ClearErrorRegister()
{
	// clear error bits
	fRegs->serr = fRegs->serr;
	FlushPostedWrites();
}


inline void
AHCIPort::FlushPostedWrites()
{
	memory_full_barrier();
	volatile uint32 dummy = fRegs->cmd;
	dummy = dummy;
	memory_full_barrier();
}


#endif	// _AHCI_PORT_H
