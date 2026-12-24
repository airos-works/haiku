/*
 * Copyright 2007-2008, Marcus Overhagen. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _AHCI_PORT_H
#define _AHCI_PORT_H


#include <ATAInfoBlock.h>
#include <arch/atomic.h>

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

	status_t	PortReset();
	status_t	StartPortReset();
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
	bool							fFlushSupported;
	bool							fFlushExtSupported;
	bool							fTrimSupported;
	bool							fTrimReturnsZeros;
	uint32							fMaxTrimRangeBlocks;

	volatile fis *					fFIS;
	volatile command_list_entry *	fCommandList;
	volatile command_table *		fCommandTable;
	volatile prd *					fPRDTable;
};


inline void
AHCIPort::FlushPostedWrites()
{
	memory_full_barrier();
	volatile uint32 dummy = fRegs->cmd;
	dummy = dummy;
	memory_full_barrier();
}


#endif	// _AHCI_PORT_H
