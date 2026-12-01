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

	The mailbox is polled, nothing here takes an interrupt: the owner calls
	Poll() when it has reason to (before it talks to the device, say). The
	owner also serialises the calls.
*/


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

			bool				HasCrashed() const { return fCrashed; }

private:
			struct Buffer {
				area_id			area;
				uint8*			address;
				phys_addr_t		physical_address;
				size_t			size;
			};

			bool				_Receive(uint64& message, uint32& endpoint);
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
			uint32				fLogEntries;
			uint32				fLogEntrySize;
};


#endif	// APPLE_RTKIT_H
