/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_AVD_DEVICE_H
#define APPLE_AVD_DEVICE_H


#include <OS.h>
#include <condition_variable.h>
#include <lock.h>

#include <apple_avd.h>

#include "apple_dart.h"


namespace agx {
struct AgxMemory;
}


/*!	The video decoder of Apple's M1 (apple_avd.h): power, the IOMMU, the
	buffers and the polled decode of one picture.

	What the registers are comes from m1n1's MIT-licensed fw/avd (eiln,
	2023: the instruction register of each pipe, the start word, the status
	bits) and the tunables of Asahi's MIT avd-fw (tunables_v2.h); the
	offsets of the instruction FIFO registers are those of the MIT avd-hw.c
	of the Asahi Linux driver.

	The block's Cortex-M3 runs a firmware of ours (cm3/avd_cm3.S, after
	Asahi's MIT avd-fw) that only turns the pipes' interrupts into mailbox
	words, whose interrupt reaches the AIC: a decode waits for that instead
	of polling the status register (#293). Without it ("interrupts false"
	in the settings, or when it does not start) the status register is
	polled as before.
*/
class AppleAVD {
public:
								AppleAVD(int node, bool interrupts);
								~AppleAVD();

			status_t			Init();

			//!	\a _client identifies the file descriptor from then on.
			status_t			Open(uint32* _client);
			void				Close(uint32 client);

			status_t			GetInfo(uint32 client, apple_avd_info* info);
			status_t			Allocate(uint32 client,
									apple_avd_allocate* request);
			status_t			Free(uint32 client, uint32 buffer);
			status_t			Sync(uint32 client,
									const apple_avd_sync& request);
			status_t			Decode(uint32 client, uint32 pipe,
									const uint32* userWords,
									uint32 count, uint32 submits,
									bigtime_t timeout, uint32* _status,
									uint32* _pipeTime);

			void				Shutdown();

private:
			struct Buffer {
				agx::AgxMemory*	memory;
				uint32			device_address;
				uint32			client;
			};

			/*!	A file descriptor: an address space of its own in the
				DART (its buffers and its instruction FIFO, nothing else),
				selected for its pictures only. */
			struct Client {
				uint32			id;		// 0: a free slot
				uint32			space;
				agx::AgxMemory*	fifo;
				uint32			fifo_address;
			};

			enum cache_op {
				CACHE_CLEAN,
				CACHE_INVALIDATE,
				CACHE_CLEAN_INVALIDATE
			};
			void				_CacheOp(const agx::AgxMemory* memory,
									uint64 offset, uint64 size, cache_op op);
			status_t			_PowerUp();
			void				_PowerDown();
			status_t			_Reset(const char* why);
			Client*				_Client(uint32 id);
			status_t			_SelectSpace(const Client& client);
			void				_Tunables();
			void				_FreeBuffers(uint32 client);
			Buffer*				_Buffer(uint32 client, uint32 index);
			status_t			_WaitQueue(uint32 vp, bigtime_t deadline,
									uint32* _room, uint32* _status);
			status_t			_WaitStatus(uint32 mask, uint32 value,
									bigtime_t deadline, uint32* _status);
			status_t			_WaitThrough(int32 before,
									bigtime_t deadline, uint32* _status);
			status_t			_InitInterrupts();
			void				_StartCM3();
			void				_StopCM3();
	static	int32				_Interrupt(void* data);

			uint32				_Read(uint32 offset) const
									{ return fCtrl[offset / 4]; }
			void				_Write(uint32 offset, uint32 value)
									{ fCtrl[offset / 4] = value; }

			int					fNode;
			int					fDartNode;
			uint32				fStream;
			mutex				fLock;
			area_id				fCtrlArea;
			volatile uint32*	fCtrl;
			AppleDart*			fDart;
			bool				fPowered;
			int32				fClients;
			uint32				fNextClient;
			uint32				fCacheLine;

			Buffer				fBuffers[APPLE_AVD_MAX_BUFFERS];
			Client				fClientSlots[APPLE_AVD_MAX_CLIENTS];

			uint32				fDecodes;
			uint32				fTimeouts;
			uint32				fResets;
			uint32				fQueueWaits;
			bigtime_t			fBusyTime;

			// the Cortex-M3 and its mailbox (#293)
			bool				fWantInterrupts;
			area_id				fCodeArea;
			volatile uint32*	fCode;
			area_id				fMailboxArea;
			volatile uint32*	fMailbox;
			int32				fVector;
			bool				fCM3Running;
			ConditionVariable	fEvent;
			int32				fThroughCount;
				// post-processing pipe "through" words so far
			int32				fErrorCount;
			int32				fOtherCount;
			uint32				fLastWord;
			uint32				fInterrupts;
			uint32				fMissedWakeups;
};


#endif	// APPLE_AVD_DEVICE_H
