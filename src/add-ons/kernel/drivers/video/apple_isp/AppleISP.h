/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_ISP_DEVICE_H
#define APPLE_ISP_DEVICE_H


#include <OS.h>

#include <condition_variable.h>
#include <lock.h>

#include <drivers/apple_isp.h>

#include "apple_dart.h"
#include "isp_firmware_13_5.h"


#define ISP_DART_COUNT			3
#define ISP_MAX_CHANNELS		8
#define ISP_MAX_FRAME_BUFFERS	8


/*!	Memory shared with the firmware: pieces of physically contiguous memory
	(write combining for the CPU, as the coprocessor's DMA is not known to
	be coherent), one run of device addresses. Only a surface of one piece
	has a CPU address.
*/
struct IspSurface {
	IspSurface*		next;
	uint64			address;		// device address
	size_t			size;
	uint32			tag;
	uint8*			cpu;			// NULL unless one piece
	int32			areaCount;
	area_id			areas[];
};


struct IspChannel {
	char			name[16];
	uint32			type;
	uint32			source;
	uint32			count;
	uint64			address;
	isp_message*	messages;		// CPU address
	uint32			cursor;
};


struct IspFrameBuffer {
	IspSurface*		surface;
	enum {
		FREE,		// ours, to be given to the firmware
		QUEUED,		// the firmware's
		READY,		// filled, not yet read
		READING		// being copied out
	}				state;
	uint32			sequence;
	bigtime_t		timestamp;
};


class AppleISP {
public:
								AppleISP(int node);
								~AppleISP();

			status_t			Init(bool trace, uint32 buffers);

			status_t			GetInfo(apple_isp_info* info);
			status_t			Start(uint32 preset, apple_isp_start* start);
			status_t			Stop();
			status_t			ReadFrame(void* buffer, size_t size,
									bigtime_t timeout, uint32* _sequence,
									uint32* _dropped, bigtime_t* _timestamp);
			void				GetStats(apple_isp_stats* stats);
			bool				IsStreaming() const { return fStreaming; }

			void				Shutdown();

private:
	// power, registers, memory
			status_t			_PowerUp();
			void				_PowerDown();
			status_t			_MapRegisters();
			status_t			_MapFirmware();
			IspSurface*			_Allocate(size_t size, uint32 tag,
									bool cpu, bool cached = false);
			void				_InvalidateCache(const void* address,
									size_t size);
			void				_FreeSurfaces();
			void*				_Translate(uint64 address, size_t size);

	// the coprocessor
			status_t			_Boot();
			status_t			_ResetCoprocessor();
			status_t			_WaitGpio(uint32 index, uint32 value,
									bigtime_t timeout, const char* what);
			status_t			_ReadChannels(uint64 table, uint32 count);
			void				_ShutdownFirmware();
			status_t			_StartProcessor();
			status_t			_Detect();
			status_t			_Configure(uint32 preset);
			status_t			_LoadCalibration();

	// channels and commands
	static	int32				_HandleInterrupt(void* data);
	static	status_t			_ServiceThread(void* data);
			void				_Service();
			void				_HandleIncoming(IspChannel* channel);
			void				_HandleMemoryRequest(isp_message& message);
			void				_HandleLog(isp_message& message);
			void				_HandleBuffers(isp_message& message);
			void				_WriteMessage(IspChannel* channel,
									uint32 index, const isp_message& message);
			void				_Ring(IspChannel* channel);
			status_t			_Send(IspChannel* channel,
									const isp_message& message,
									bigtime_t timeout);
			status_t			_Command(const char* name, void* arguments,
									size_t inSize, size_t outSize = 0);
			void				_Requeue();

			uint32				_Read(volatile uint32* base, uint32 offset)
									{ return base[offset / 4]; }
			void				_Write(volatile uint32* base, uint32 offset,
									uint32 value)
									{ base[offset / 4] = value; }

			int					fNode;
			bool				fTrace;
			uint32				fBufferCount;
			mutex				fLock;
				// Start, Stop, GetInfo
			mutex				fCommandLock;
			mutex				fBufferLock;

			area_id				fCoprocArea;
			volatile uint32*	fCoproc;
			area_id				fMboxArea;
			volatile uint8*		fMboxPage;
			volatile uint32*	fMbox;
			volatile uint32*	fGpio;
			volatile uint32*	fMbox2;
			uint32				fVector;
			bool				fInterruptInstalled;

			AppleDart*			fDarts[ISP_DART_COUNT];
			bool				fPowered;
			bool				fBooted;
			uint64				fHeapTop;
			uint32				fPlatform;
			uint32				fCacheLine;

			IspSurface*			fSurfaces;
			IspSurface*			fIpc;
			IspSurface*			fData;
			IspSurface*			fLists;
			uint8*				fCommandBuffer;
			uint64				fCommandAddress;
			uint32				fFirmwareMemory;

			IspChannel			fChannels[ISP_MAX_CHANNELS];
			uint32				fChannelCount;
			IspChannel*			fChannelIO;
			IspChannel*			fChannelLog;
			IspChannel*			fChannelToFirmware;
			IspChannel*			fChannelFromFirmware;
			IspChannel*			fChannelMemory;

			sem_id				fInterruptSem;
			thread_id			fServiceThread;
			volatile bool		fServiceQuit;
			ConditionVariable	fReplyCondition;
			ConditionVariable	fFrameCondition;
			IspSurface*			fLogSurface;
			int32				fLogLines;

			// what was found at the first start
			bool				fDetected;
			apple_isp_info		fInfo;
			uint32				fPresetIndex[APPLE_ISP_MAX_PRESETS];

			// streaming
			bool				fStreaming;
			uint32				fWidth;
			uint32				fHeight;
			uint32				fStride;
			uint32				fFrameSize;
			IspSurface*			fMeta[ISP_META_COUNT];
			bool				fMetaQueued[ISP_META_COUNT];
			IspFrameBuffer		fFrames[ISP_MAX_FRAME_BUFFERS];
			uint32				fListSlot;
			uint32				fSequence;
			uint32				fLastRead;
			apple_isp_stats		fStats;
};


#endif	// APPLE_ISP_DEVICE_H
