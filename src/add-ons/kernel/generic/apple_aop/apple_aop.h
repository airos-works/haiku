/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_AOP_H
#define APPLE_AOP_H


#include <KernelExport.h>
#include <OS.h>
#include <condition_variable.h>
#include <lock.h>
	// (before hmulti_audio.h: the kernel's ASSERT, not the Support Kit's)
#include <hmulti_audio.h>

#include "apple_afk.h"
#include "apple_aop_module.h"
#include "apple_dart.h"
#include "apple_rtkit.h"


#define APPLE_AOP_SETTINGS		"apple_aop"

#define INFO(x...)	dprintf("apple_aop: " x)
#define TRACE(x...)	do { if (gAppleAOPTrace) dprintf("apple_aop: " x); } \
	while (0)

extern bool gAppleAOPTrace;

//!	10 ^ (dB / 20)
float apple_aop_gain_factor(int32 dB);

// What the always-on processor gives: three microphones, 48 kHz, 32 bit
// floats, interleaved (Linux' AOP audio driver offers exactly that).
#define MIC_RATE				48000
#define MIC_CHANNELS			3
#define MIC_SAMPLE_BYTES		4
#define MIC_FRAME_BYTES			(MIC_CHANNELS * MIC_SAMPLE_BYTES)

// the DMA controller goes round DMA_BUFFERS buffers; the client gets
// CLIENT_BUFFERS (converted to 32 bit integers)
#define DMA_BUFFERS				4
#define CLIENT_BUFFERS			2
#define DEFAULT_FRAMES			1024
#define MIN_FRAMES				256
#define MAX_FRAMES				4096

#define GAIN_MIN				0
#define GAIN_MAX				60
#define GAIN_DEFAULT			20

#define AFK_FIRST_ENDPOINT		0x20
#define AFK_ENDPOINT_COUNT		15
#define AOP_MAX_SERVICES		16


class AppleAOP;
class AOPLightSensor;


/*!	A service of the coprocessor's firmware, as it announced itself: its
	name ("aop-audio", "als", ...), the endpoint and the channel on it.
*/
struct aop_service {
	char				name[24];
	uint32				endpoint;
	uint32				channel;
};

/*!	A report of a service (EPIC "fakehid" report): what comes after the
	EPIC header. Called with the coprocessor's lock held, from whichever
	thread reads the mailbox: it must not call the coprocessor.
*/
typedef void (*aop_report_hook)(void* cookie, const uint8* data,
	size_t length);


/*!	The coprocessor's memory: stream 0 of its DART, translated. */
class AOPMemory : public AppleRTKitMemory {
public:
								AOPMemory(AppleDart& dart, uint32 stream);

	virtual	status_t			Map(phys_addr_t address, size_t size,
									uint64* _deviceAddress);
	virtual	void				Unmap(phys_addr_t address, size_t size);
	virtual	status_t			Lookup(uint64 deviceAddress, size_t size,
									phys_addr_t* _address);

private:
			struct Mapping {
				phys_addr_t		address;
				size_t			size;
				uint64			device_address;
			};

			AppleDart&			fDart;
			uint32				fStream;
			Mapping				fMappings[32];
};


/*!	The receiving channel of the AOP's audio DMA controller (ADMAC), which
	the coprocessor feeds with the microphones' samples (aop_capture.cpp).
*/
struct aop_capture {
	// from the device tree
	int					node;
	uint32				channel;
	uint32				interrupt_index;
		// which of the controller's interrupt outputs is wired
	uint32				interrupt;
		// of the interrupt controller
	uint32				dart_stream;

	area_id				registers_area;
	volatile uint32*	registers;
	int32				vector;
	bool				handler_installed;

	// the DMA buffers: DMA_BUFFERS of buffer_frames frames of floats
	area_id				dma_area;
	uint8*				dma;
	size_t				dma_area_size;
	uint64				dma_device_address;
	bool				dma_mapped;
	// the client's: CLIENT_BUFFERS of the same frames as 32 bit integers
	area_id				client_area;
	int32*				client;
	size_t				client_area_size;
	uint32				buffer_frames;

	// the interrupt handler's, under lock
	spinlock			lock;
	bool				running;
	uint32				next_buffer;
		// for the next descriptor
	uint32				queued;
	uint64				completed;
		// buffers the controller has finished, since the start
	bigtime_t			completed_time[DMA_BUFFERS];
	int32				ring_errors;
	uint32				interrupts;
	sem_id				completed_sem;

	// the exchange's
	uint64				consumed;
	uint32				overruns;
	bigtime_t			start_time;
	bigtime_t			last_exchange;
};


/*!	The always-on processor: started once, and shared by its services. It
	owns the coprocessor (RTKit, the AFK endpoints, the thread that reads
	its mailbox) and the audio service (the microphones); the light sensor
	(aop_als.cpp) attaches to it through Call() and SetReportHook().
*/
class AppleAOP {
public:
								AppleAOP(int node);
								~AppleAOP();

			status_t			Init();
			void				Uninit();
			void				Shutdown();

			bool				HasMicrophones() const
									{ return fAudioReady; }
			AOPLightSensor*		LightSensor() const { return fLightSensor; }

	// the multi audio interface (multi_audio.cpp)
			status_t			Control(uint32 op, void* buffer,
									size_t length);
			void				Opened();
			void				Closed();

			const char*			FriendlyName() const { return fFriendlyName; }

	// for the other services
	/*!	An EPIC call of \a service: a "notify" of \a subtype, answered by
		a reply with a return code and, if \a output is given, up to
		\a *_outputLength bytes after it.
	*/
			status_t			Call(const aop_service& service,
									uint16 subtype, const void* data,
									size_t length, uint32* _retcode,
									void* output = NULL,
									size_t* _outputLength = NULL,
									bigtime_t timeout = 2000000);
	//!	Reports of \a service go to \a hook (NULL: dropped again).
			void				SetReportHook(const aop_service& service,
									aop_report_hook hook, void* cookie);

private:
	friend class AOPMemory;

	static	status_t			_ThreadEntry(void* data);
			void				_Run();
			status_t			_FindDevices();
			status_t			_FindAudioDevices();
			const aop_service*	_FindService(const char* name) const;
			bool				_WaitForServices(bool audio, bool als);
			status_t			_Call(const aop_service& service,
									uint16 subtype, const void* data,
									size_t length, uint32* _retcode,
									void* output, size_t* _outputLength,
									bigtime_t timeout, const char* what);
			status_t			_PatchBootArguments();
			status_t			_Start();
			void				_Stop();
			status_t			_Pump();
			status_t			_WaitForMessages(bigtime_t timeout);

	static	void				_ReceiveMessage(void* cookie, uint32 endpoint,
									uint64 message);
	static	void				_ServiceAnnounced(void* cookie,
									uint32 endpoint, uint32 channel,
									const char* name);
	static	void				_ReportReceived(void* cookie, uint32 endpoint,
									uint32 channel, uint16 subtype,
									const uint8* data, size_t length);

			// the audio service (aop_audio.cpp)
			status_t			_AudioCall(const char* what, const void* data,
									size_t length,
									bigtime_t timeout = 2000000);
			status_t			_AudioAttach(uint32 device);
			status_t			_AudioSetup();
			status_t			_AudioSetPower(uint32 state, uint32 unknown);
			status_t			_AudioState(uint32 device, uint32* _state);

			// capturing (aop_capture.cpp)
			status_t			_CaptureInit();
			void				_CaptureUninit();
			status_t			_CaptureAllocate(uint32 frames);
			void				_CaptureFree();
			status_t			_CaptureStart();
			void				_CaptureStop();
	static	int32				_CaptureInterrupt(void* data);
			void				_CaptureService();
			void				_CaptureFill();
			status_t			_CaptureExchange(multi_buffer_info* info);
			void				_Convert(uint32 dmaBuffer,
									uint32 clientBuffer);

			// starting and stopping the microphones
			status_t			_StartMicrophones();
			void				_StopMicrophones(const char* why);

			// the multi audio interface (multi_audio.cpp)
			status_t			_GetDescription(multi_description* data);
			status_t			_GetEnabledChannels(
									multi_channel_enable* data);
			status_t			_GetGlobalFormat(multi_format_info* data);
			status_t			_SetGlobalFormat(
									const multi_format_info* data);
			status_t			_GetBuffers(multi_buffer_list* data);
			status_t			_BufferExchange(multi_buffer_info* data);
			status_t			_ListMixControls(
									multi_mix_control_info* data);
			status_t			_GetOrSetMix(multi_mix_value_info* data,
									bool set);

			int					fNode;
			int					fAudioNode;
			int					fLightSensorNode;
			bool				fWantMicrophones;
			bool				fWantLightSensor;
			int					fDartNode;
			phys_addr_t			fNub;
			size_t				fNubSize;
			phys_addr_t			fCoprocessor;
			phys_addr_t			fMailbox;
			uint32				fMailboxVector;
			uint32				fStream;
			char				fFriendlyName[64];

			mutex				fLock;
				// the coprocessor: whoever holds it reads the mailbox
			mutex				fStreamLock;
				// starting, stopping and the buffers
			thread_id			fThread;
			sem_id				fReadySem;
			volatile bool		fQuit;
			bool				fShutDown;
			bool				fReady;
			bool				fFailed;
			bool				fWasRunning;
				// the coprocessor's CPU, when the driver came

			AppleDart			fDart;
			AOPMemory			fMemory;
			AppleRTKit			fRTKit;
			bool				fRTKitAwake;
			AppleAFKEndpoint	fEndpoints[AFK_ENDPOINT_COUNT];

			// what announced itself
			aop_service			fServices[AOP_MAX_SERVICES];
			int32				fServiceCount;
			// who gets the reports of which service
			struct ReportHook {
				uint32			endpoint;
				uint32			channel;
				aop_report_hook	hook;
				void*			cookie;
			};
			ReportHook			fReportHooks[2];

			AOPLightSensor*		fLightSensor;

			// the audio service
			int32				fAudioEndpoint;
			uint32				fAudioChannel;
			bool				fAudioReady;
			uint32				fPowerCookie;
			uint32				fPowerState;

			aop_capture			fCapture;
			bool				fCapturing;
			int32				fGain;
				// dB
			float				fGainFactor;
			bigtime_t			fIdleStop;
			int32				fOpenCount;
};


/*!	The ambient light sensor, the AOP's service "als" (aop_als.cpp):
	published as /dev/sensor/apple_als/0, which reads as acpi_als' devices
	do (the illuminance in lux, a whole number and a new line). The sensor
	runs while the device is open.
*/
class AOPLightSensor {
public:
								AOPLightSensor(AppleAOP& aop,
									const aop_service& service);
								~AOPLightSensor();

			status_t			Init();
			void				Uninit();

			status_t			Open();
			void				Close();
			status_t			Read(off_t position, void* buffer,
									size_t* _length);
			status_t			Control(uint32 op, void* buffer,
									size_t length);

private:
	static	void				_Report(void* cookie, const uint8* data,
									size_t length);
			status_t			_GetProperty(uint32 key, void* output,
									size_t* _length);
			status_t			_SetProperty(uint32 key, const void* data,
									size_t length, uint32* _retcode);
			status_t			_SendCalibration();
			status_t			_Enable(bool enable);

			AppleAOP&			fAOP;
			aop_service			fService;
			mutex				fLock;
				// opening, closing, the calls
			char				fSensorName[20];
			uint32				fLuxOffset;
				// of the lux (a float) in a report
			int32				fOpenCount;
			bool				fEnabled;
			uint32				fEnableCount;
			bool				fCalibrated;
			bool				fCalibrationMissingLogged;
			uint32				fInterval;
				// us between reports

			// the reports', under fReportLock
			spinlock			fReportLock;
			float				fLux;
			uint32				fReports;
			uint32				fReportsSinceEnable;
			bigtime_t			fLastReport;
			uint32				fBadReports;
			ConditionVariable	fReportCondition;
};


#endif	// APPLE_AOP_H
