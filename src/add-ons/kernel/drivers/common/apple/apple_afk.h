/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_AFK_H
#define APPLE_AFK_H


/*!	AFK: how the RTKit firmware of some coprocessors (the always-on
	processor's services, the display coprocessor's EPIC endpoints) talks on
	an application endpoint. The firmware asks for one buffer in main memory
	(GET_BUF), then names two ring buffers in it, one each way (INIT_RX,
	INIT_TX); the main CPU starts the rings, and from then on a mailbox
	message only says "the write pointer moved". Each ring has three blocks
	of header (the ring's size, the read pointer, the write pointer) and
	then the entries: a 16 byte header ("IOP " from the main CPU, "AOP "
	from the coprocessor, the size, the channel, a type), and the message.

	The messages are EPIC: a header with a category (report, notify, reply)
	and a subtype. A service announces itself with a report naming its
	channel; the main CPU calls it with a "notify", which the firmware
	answers with a reply that has the call's tag and a return code.

	After m1n1 (proxyclient/m1n1/fw/afk; MIT) and Linux' AOP driver
	(drivers/soc/apple/aop.rs, "GPL-2.0-only OR MIT", used under MIT).

	The owner serialises every call, and calls HandleMessage() for every
	message of the endpoint (its RTKit handler).
*/


#include <OS.h>
#include <SupportDefs.h>

#include "apple_rtkit.h"


// EPIC categories and subtypes
#define EPIC_CATEGORY_REPORT		0x00
#define EPIC_CATEGORY_NOTIFY		0x10
#define EPIC_CATEGORY_REPLY			0x20
#define EPIC_SUBTYPE_WRAPPED_CALL	0x20
#define EPIC_SUBTYPE_RETCODE		0x84
#define EPIC_SUBTYPE_STRING			0x8a
#define EPIC_SUBTYPE_RETCODE_PAYLOAD	0xa0
#define EPIC_SUBTYPE_STD_SERVICE	0xc0
#define EPIC_SUBTYPE_FAKEHID_REPORT	0xc4

#define AFK_MAX_CALLS				8


/*!	A service announced itself (\a name, on \a channel), or a report came
	that is not an announcement.
*/
typedef void (*apple_afk_service_hook)(void* cookie, uint32 endpoint,
	uint32 channel, const char* name);
typedef void (*apple_afk_report_hook)(void* cookie, uint32 endpoint,
	uint32 channel, uint16 subtype, const uint8* data, size_t length);


class AppleAFKEndpoint {
public:
								AppleAFKEndpoint();
								~AppleAFKEndpoint();

			void				Init(AppleRTKit* rtkit,
									AppleRTKitMemory* memory, uint32 endpoint,
									const char* name);
			void				SetHooks(apple_afk_service_hook service,
									apple_afk_report_hook report,
									void* cookie);
			void				SetTrace(bool trace) { fTrace = trace; }

			uint32				Endpoint() const { return fEndpoint; }

	/*!	Starts the RTKit endpoint and the AFK handshake: the firmware asks
		for its buffer and names its rings in the messages that follow.
	*/
			status_t			Start();
	//!	Asks the firmware to let the endpoint go; Stopped() once it has.
			status_t			Stop();

			bool				Running() const { return fRunning; }
			bool				Stopped() const { return fStopped; }
			bool				Failed() const { return fFailed; }

	//!	A message of this endpoint, from the owner's RTKit handler.
			status_t			HandleMessage(uint64 message);

	/*!	Calls a service: an EPIC "notify" of \a subtype on \a channel. The
		answer is a reply with the call's tag (\a _tag), see CallDone().
	*/
			status_t			Call(uint32 channel, uint16 subtype,
									const void* data, size_t length,
									int32* _tag);
	/*!	Whether the reply came; then the return code and what came with it
		(up to \a *_outputLength bytes, which is set to what was copied).
		The tag is free again once this said true.
	*/
			bool				CallDone(int32 tag, uint32* _retcode,
									void* output = NULL,
									size_t* _outputLength = NULL);
			void				CancelCall(int32 tag);

	/*!	Gives the shared buffer back. Only once the firmware no longer uses
		it: after Stopped(), or with its CPU stopped.
	*/
			void				FreeMemory();

private:
			struct Ring {
				uint32			offset;
				uint32			block_size;
				uint32			size;
					// of the entries
				bool			valid;
			};

			struct CallSlot {
				bool			used;
				bool			done;
				uint32			retcode;
				uint8			output[64];
				size_t			output_length;
			};

			status_t			_AllocateBuffer(uint64 message);
			status_t			_InitRing(Ring& ring, uint64 message,
									const char* which);
			status_t			_Receive();
			void				_HandleEntry(uint32 channel, uint32 type,
									const uint8* data, size_t length);
			uint32				_Read32(uint32 offset) const;
			void				_Write32(uint32 offset, uint32 value);

			AppleRTKit*			fRTKit;
			AppleRTKitMemory*	fMemory;
			uint32				fEndpoint;
			char				fName[32];
			bool				fTrace;

			apple_afk_service_hook fServiceHook;
			apple_afk_report_hook fReportHook;
			void*				fHookCookie;

			area_id				fArea;
			uint8*				fBuffer;
			size_t				fBufferSize;
				// what the firmware asked for
			size_t				fAllocatedSize;
			phys_addr_t			fPhysicalAddress;
			uint64				fDeviceAddress;

			Ring				fRx;
			Ring				fTx;
			bool				fRunning;
			bool				fStopped;
			bool				fFailed;
			uint16				fSequence;
			CallSlot			fCalls[AFK_MAX_CALLS];
			uint8				fEntry[0x1000];
				// one received entry, copied out of the ring
};


#endif	// APPLE_AFK_H
