/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_RTKIT_H
#define APPLE_RTKIT_H


/*!	Apple's coprocessors (the SSD controller, the system management
	controller, the display coprocessor and others) run a firmware built on
	RTKit and talk to the main CPU through a mailbox of two 64 bit words.
	This is the main CPU's side: start the coprocessor, go through RTKit's
	management protocol with it (version, endpoints, power state), give it the
	buffers it asks for and print what it logs.

	The mailbox is polled unless the owner asks for its interrupt
	(EnableInterrupt()): the owner calls Poll() when it has reason to (before
	it talks to the device, say, or when WaitForMessage() says something
	came). The owner also serialises the calls.
*/


#include <KernelExport.h>
#include <OS.h>
#include <SupportDefs.h>


/*!	How a coprocessor is given access to a buffer in main memory: an address
	filter (SART) or an IOMMU (DART) stands in between.
*/
class AppleRTKitMemory {
public:
	virtual						~AppleRTKitMemory();

	/*!	Lets the coprocessor at \a size bytes at \a address (both multiples
		of 16 KiB) and returns the address it has to use for them.
	*/
	virtual	status_t			Map(phys_addr_t address, size_t size,
									uint64* _deviceAddress) = 0;
	virtual	void				Unmap(phys_addr_t address, size_t size) = 0;

	/*!	A buffer the firmware brought along (its own memory, at a device
		address it names): where it is for the main CPU. Coprocessors
		behind an IOMMU do that; the default knows of none.
	*/
	virtual	status_t			Lookup(uint64 deviceAddress, size_t size,
									phys_addr_t* _address);
};


/*!	What an application endpoint (32 and up) received. Called from Poll(),
	in the context of whoever called that.
*/
typedef void (*apple_rtkit_handler)(void* cookie, uint32 endpoint,
	uint64 message);


class AppleRTKit {
public:
								AppleRTKit(const char* name);
								~AppleRTKit();

	/*!	\a cpuControl is the coprocessor's own register block (the one with
		its CPU control register), \a mailbox its ASC mailbox.
	*/
			status_t			Init(phys_addr_t cpuControl,
									phys_addr_t mailbox,
									AppleRTKitMemory* memory);

	//!	Whether the coprocessor's CPU is running (someone started it).
			bool				IsRunning() const;

	/*!	Starts the coprocessor's CPU and RTKit: on return the firmware is in
		its "on" power state and knows that the main CPU is up.
	*/
			status_t			Boot();

	/*!	The same for a coprocessor whose CPU the owner has started itself
		(the GPU's, which sets up memory shared with the driver before RTKit
		comes up): no "init" is sent, the firmware's hello is awaited, and
		the main CPU's "on" goes with the answer to the endpoint list, as
		m1n1 does it. Boot() as before for every other owner.
	*/
			status_t			BootStarted();

	/*!	Starts an application endpoint of the firmware (32 to 63): from then
		on it takes messages on it and sends its own, which go to the handler.
	*/
			status_t			StartEndpoint(uint32 endpoint);
			status_t			Send(uint32 endpoint, uint64 message);
			void				SetHandler(apple_rtkit_handler handler,
									void* cookie);

	/*!	Handles what the coprocessor has sent: buffer requests, its log.
		Fails with B_DEV_NOT_READY once the firmware has crashed (its crash
		report goes to the syslog); nothing more can be done with it then.
	*/
			status_t			Poll();

	/*!	Puts RTKit to sleep and stops the coprocessor's CPU, then gives the
		shared buffers back. The owner resets the device afterwards.
	*/
			status_t			Sleep();

	/*!	Puts the main CPU's and the firmware's power state to "quiesced", as
		the boot loaders leave a coprocessor that keeps working by itself
		(the display's): its CPU keeps running and Boot() wakes it again;
		the shared buffers are given back. A restart needs the main CPU's
		state "quiesced".
	*/
			status_t			Quiesce();

	/*!	Takes the mailbox's "something received" interrupt (\a vector, a
		level): its handler moves what came into a queue and wakes
		WaitForMessage(). Poll() works as before.
	*/
			status_t			EnableInterrupt(uint32 vector);
			void				DisableInterrupt();

	/*!	Waits until something was received or \a timeout passed (B_TIMED_OUT);
		without the interrupt it sleeps a millisecond and says B_OK.
	*/
			status_t			WaitForMessage(bigtime_t timeout);

	//!	Ends a WaitForMessage() early (from another thread).
			void				Wake();

	/*!	Whether something was received that Poll() has not taken yet (queued
		by the interrupt, or still in the mailbox). Can be called with
		interrupts disabled.
	*/
			bool				HasReceived();
	//!	How many messages the interrupt handler has taken so far.
			uint32				InterruptMessages() const
									{ return fInterruptMessages; }

			bool				HasCrashed() const { return fCrashed; }

	//!	Every message received and sent into the syslog (off by default).
			void				SetTrace(bool trace) { fTrace = trace; }

	//!	Whether the firmware listed \a endpoint (known after Boot()).
			bool				HasEndpoint(uint32 endpoint) const
									{ return endpoint < 64
										&& (fEndpoints & (1ULL << endpoint))
											!= 0; }

private:
			struct Buffer {
				area_id			area;
				uint8*			address;
				phys_addr_t		physical_address;
				size_t			size;
				bool			borrowed;
					// the firmware's own memory, only mapped here
			};

			struct Message {
				uint64			message;
				uint32			endpoint;
			};

			bool				_Receive(uint64& message, uint32& endpoint);
			bool				_ReadMailbox(uint64& message, uint32& endpoint);
	static	int32				_HandleInterrupt(void* data);
			status_t			_SetPowerState(uint32 type, uint16& state,
									uint16 wanted);
			status_t			_HandleOSLog(uint64 message);
			status_t			_Send(uint32 endpoint, uint64 message);
			status_t			_SendManagement(uint32 type, uint64 data);
			status_t			_Handle(uint32 endpoint, uint64 message);
			status_t			_HandleManagement(uint64 message);
			status_t			_HandleBufferRequest(uint32 endpoint,
									uint64 message, Buffer& buffer);
			void				_PrintLogEntry(uint64 message);
			void				_PrintCrashReport();
			status_t			_WaitFor(uint16& state, uint16 wanted,
									bigtime_t timeout);
			void				_FreeBuffer(Buffer& buffer);

			char				fName[32];
			area_id				fCPUArea;
			volatile uint32*	fCPU;
			area_id				fMailboxArea;
			volatile uint8*		fMailbox;
			AppleRTKitMemory*	fMemory;

			uint16				fCoprocessorPower;
			uint16				fMainPower;
			uint64				fEndpoints;
				// the system endpoints (below 32) the firmware has
			bool				fCrashed;
			apple_rtkit_handler	fHandler;
			void*				fHandlerCookie;

			Buffer				fLogBuffer;
			Buffer				fCrashBuffer;
			Buffer				fReportBuffer;
			Buffer				fOSLogBuffer;

			spinlock			fQueueLock;
			Message				fQueue[256];
			uint32				fQueueHead;
			uint32				fQueueCount;
			uint32				fQueueLost;
			uint32				fInterruptMessages;
			sem_id				fQueueSem;
			int32				fVector;
			uint32				fLogEntries;
			uint32				fLogEntrySize;
			bool				fHaveCrashBuffer;
			bool				fMainPowerAtMap;
			bool				fTrace;
};


#endif	// APPLE_RTKIT_H
