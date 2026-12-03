/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 *
 * The protocol follows libfprint's synaptics driver (LGPL-2.1, Copyright 2019
 * Synaptics Inc), written again for the USB Kit.
 */
#ifndef SYNAPTICS_DEVICE_H
#define SYNAPTICS_DEVICE_H


#include <OS.h>

#include "FingerprintDevice.h"


class BUSBDevice;
class BUSBEndpoint;


/*!	Synaptics match-on-chip readers ("Prometheus", USB 06cb:00bd and kin):
	BMKT messages wrapped in the firmware's ACE command, a bulk pipe each
	way, and an interrupt pipe that says when the reader has something more
	to say (it is then fetched with an ASYNCMSG_READ command).
*/
class SynapticsDevice : public FingerprintDevice {
public:
								SynapticsDevice(const char* path);
	virtual						~SynapticsDevice();

	static	bool				Supports(uint16 vendor, uint16 product);

	virtual	int32				EnrollStages() const;
	virtual	size_t				MaxIDLength() const;

	virtual	status_t			Open();
	virtual	void				Close();
	virtual	bool				IsOpen() const;

	virtual	status_t			Enroll(const char* id,
									FingerprintListener* listener);
	virtual	status_t			Identify(BString& id,
									FingerprintListener* listener);
	virtual	status_t			Delete(const char* id);
	virtual	status_t			EraseAll();

			struct Response;
			class Handler;

private:
	friend class InitHandler;
	friend class IdentifyHandler;

			status_t			_GetVersion();
			status_t			_Send(uint8 messageID, const uint8* payload,
									size_t length, int32 sequence);
			status_t			_SendFirmwareCommand(uint8 command);
			status_t			_Receive(Response& response);
			status_t			_WaitForMessage(bool& cancelSent,
									bigtime_t deadline);
			status_t			_Run(uint8 messageID, const uint8* payload,
									size_t length, Handler& handler,
									FingerprintListener* listener,
									bigtime_t deadline = B_INFINITE_TIMEOUT);
			status_t			_Drain();

private:
			BUSBDevice*			fDevice;
			const BUSBEndpoint*	fRequest;
			const BUSBEndpoint*	fReply;
			const BUSBEndpoint*	fInterrupt;

			uint8				fLastSequence;
			uint8				fCommandSequence;
			bool				fFingerOnSensor;
			bool				fCompleteOnRemoval;
			bool				fTimedOut;

			uint8				fVersionMajor;
			uint8				fVersionMinor;
			uint32				fBuildNumber;
};


#endif	// SYNAPTICS_DEVICE_H
