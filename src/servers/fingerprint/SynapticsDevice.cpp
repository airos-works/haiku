/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 *
 * The protocol follows libfprint's synaptics driver (LGPL-2.1, Copyright 2019
 * Synaptics Inc), written again for the USB Kit.
 */


#include "SynapticsDevice.h"

#include <new>
#include <stdio.h>
#include <string.h>

#include <Fingerprint.h>
#include <USBKit.h>

#include "Trace.h"


static const uint16 kSynapticsVendor = 0x06cb;
static const uint16 kSynapticsProducts[] = {
	0x00bd, 0x00c2, 0x00c4, 0x00c6, 0x00df, 0x00e9, 0x00f0, 0x00f9, 0x00fc,
	0x0100, 0x0103, 0x0104, 0x0106, 0x0107, 0x0108, 0x0109, 0x010a, 0x010b,
	0x010d, 0x010e, 0x0123, 0x0124, 0x0126, 0x0129, 0x015f, 0x0168, 0x0169,
	0x016c, 0x0173, 0x0174, 0x019d, 0x019f, 0x01a0, 0x01a4
};

// endpoints
static const uint8 kRequestEndpoint = 0x01;
static const uint8 kReplyEndpoint = 0x81;
static const uint8 kInterruptEndpoint = 0x83;
static const uint8 kAsyncMessagePending = 0x04;

// firmware commands
static const uint8 kFirmwareGetVersion = 1;
static const uint8 kFirmwareACECommand = 167;
static const uint8 kFirmwareAsyncRead = 168;
static const size_t kFirmwareReplyHeader = 2;

// BMKT messages
static const uint8 kMessageHeaderID = 0xfe;
static const size_t kMessageHeaderLength = 4;

static const uint8 kCommandInit = 0x11;
static const uint8 kCommandCancel = 0x41;
static const uint8 kCommandEnroll = 0x51;
static const uint8 kCommandIdentify = 0x61;
static const uint8 kCommandDeletePrint = 0x81;
static const uint8 kCommandDeleteAll = 0x84;
static const uint8 kCommandPowerDown = 0xa1;

static const uint8 kResponseInitFailed = 0x12;
static const uint8 kResponseInitOK = 0x13;
static const uint8 kResponseCancelOK = 0x42;
static const uint8 kResponseCancelFailed = 0x43;
static const uint8 kResponseEnrollReady = 0x54;
static const uint8 kResponseEnrollReport = 0x55;
static const uint8 kResponseEnrollFailed = 0x58;
static const uint8 kResponseEnrollOK = 0x59;
static const uint8 kResponseCaptureComplete = 0x60;
static const uint8 kResponseIdentifyReady = 0x62;
static const uint8 kResponseIdentifyFailed = 0x63;
static const uint8 kResponseIdentifyOK = 0x64;
static const uint8 kResponseDeletePrintFailed = 0x82;
static const uint8 kResponseDeletePrintOK = 0x83;
static const uint8 kResponseDeleteAllFailed = 0x85;
static const uint8 kResponseDeleteAllOK = 0x86;
static const uint8 kResponseDeleteProgress = 0x87;
static const uint8 kEventFingerReport = 0x91;
static const uint8 kResponsePowerDownReady = 0xa2;
static const uint8 kResponseGeneralError = 0xc1;

// results
static const int32 kResultSuccess = 0;
static const int32 kResultBusy = 102;
static const int32 kResultOperationDenied = 103;
static const int32 kResultStimulusError = 213;
static const int32 kResultEnrollmentExists = 303;
static const int32 kResultNoMatch = 404;
static const int32 kResultDatabaseFull = 501;
static const int32 kResultDatabaseEmpty = 502;
static const int32 kResultNoRecord = 504;

static const int32 kEnrollStages = 8;
static const size_t kMaxIDLength = 100;

static const bigtime_t kRequestTimeout = 1000000;
static const bigtime_t kReplyTimeout = 5000000;
static const bigtime_t kInterruptSlice = 400000;
	// how soon a wait for the reader notices a cancel
static const bigtime_t kRemovalWait = 5000000;
	// how long a result waits for the finger to be lifted


struct SynapticsDevice::Response {
	uint8			buffer[512];
	uint16			firmwareStatus;
	uint8			sequence;
	uint8			id;
	uint8			length;
	const uint8*	payload;
	int32			result;
	bool			complete;
};


class SynapticsDevice::Handler {
public:
								Handler()
									:
									fStatus(B_OK),
									fFollowUp(false)
								{
								}
	virtual						~Handler()
								{
								}

	virtual	void				Handle(SynapticsDevice& device,
									const Response& response,
									FingerprintListener* listener) = 0;

			status_t			Status() const { return fStatus; }

			status_t			fStatus;
			bool				fFollowUp;
				// the handler sent the reader another command
};


static bool
is_failure(uint8 id)
{
	switch (id) {
		case 0x02: case 0x09: case 0x12: case 0x22: case 0x32: case 0x35:
		case 0x43: case 0x58: case 0x63: case 0x67: case 0x79: case 0x82:
		case 0x85: case 0x93: case 0xa3: case 0xb3: case 0xc3: case 0xc6:
		case 0xd3: case 0xe5:
			return true;
	}
	return false;
}


/*!	Whether a response ends its command, as bmkt_parse_message_payload()
	has it.
*/
static bool
is_complete(uint8 id)
{
	if (is_failure(id))
		return true;

	switch (id) {
		case 0x13: case 0x42: case 0x86: case 0x83: case 0x23: case 0x33:
		case 0x36: case 0x59: case 0x64: case 0x68: case 0x77: case 0x78:
		case 0x76: case 0xb2: case 0xa2:
			return true;
	}
	return false;
}


// #pragma mark - handlers


class InitHandler : public SynapticsDevice::Handler {
public:
	virtual void Handle(SynapticsDevice& device,
		const SynapticsDevice::Response& response,
		FingerprintListener* listener);
};


class EnrollHandler : public SynapticsDevice::Handler {
public:
	EnrollHandler() : fStage(0) {}

	virtual void Handle(SynapticsDevice& device,
		const SynapticsDevice::Response& response,
		FingerprintListener* listener)
	{
		switch (response.id) {
			case kResponseEnrollReady:
				fStage = 0;
				if (listener != NULL)
					listener->FingerNeeded();
				break;

			case kResponseCaptureComplete:
				if (listener != NULL)
					listener->Captured();
				break;

			case kResponseEnrollReport:
			{
				if (response.length != 1)
					break;
				int32 progress = response.payload[0];
				int32 done = (progress * kEnrollStages + 99) / 100;
				if (progress < 100 && done > kEnrollStages - 1)
					done = kEnrollStages - 1;
				TRACE("enroll: %d %%\n", (int)progress);

				// Some firmware asks for more touches than eight: no
				// progress is a scan to retry.
				if (done == fStage && listener != NULL)
					listener->Retry(B_FINGERPRINT_RETRY_SAME_PLACE);
				while (fStage < done) {
					fStage++;
					if (listener != NULL)
						listener->EnrollProgress(fStage, kEnrollStages);
				}
				break;
			}

			case kResponseEnrollFailed:
				TRACE("enroll failed: %d\n", (int)response.result);
				if (response.result == kResultDatabaseFull)
					fStatus = B_FINGERPRINT_READER_FULL;
				else if (response.result == kResultEnrollmentExists)
					fStatus = B_FINGERPRINT_ALREADY_ENROLLED;
				else
					fStatus = B_FINGERPRINT_READER_ERROR;
				break;

			case kResponseEnrollOK:
				fStatus = B_OK;
				while (fStage < kEnrollStages) {
					fStage++;
					if (listener != NULL)
						listener->EnrollProgress(fStage, kEnrollStages);
				}
				break;
		}
	}

private:
	int32	fStage;
};


class IdentifyHandler : public SynapticsDevice::Handler {
public:
	IdentifyHandler() : fKnown(false) {}

	virtual void Handle(SynapticsDevice& device,
		const SynapticsDevice::Response& response,
		FingerprintListener* listener);

	bool	fKnown;
	BString	fID;
};


class DeleteHandler : public SynapticsDevice::Handler {
public:
	virtual void Handle(SynapticsDevice& device,
		const SynapticsDevice::Response& response,
		FingerprintListener* listener)
	{
		switch (response.id) {
			case kResponseDeletePrintOK:
			case kResponseDeleteAllOK:
				fStatus = B_OK;
				break;
			case kResponseDeletePrintFailed:
			case kResponseDeleteAllFailed:
				TRACE("delete failed: %d\n", (int)response.result);
				if (response.result == kResultNoRecord
					|| response.result == kResultDatabaseEmpty) {
					fStatus = B_OK;
				} else
					fStatus = B_FINGERPRINT_READER_ERROR;
				break;
		}
	}
};


class PowerDownHandler : public SynapticsDevice::Handler {
public:
	virtual void Handle(SynapticsDevice& device,
		const SynapticsDevice::Response& response,
		FingerprintListener* listener)
	{
		fStatus = response.id == kResponsePowerDownReady
			? B_OK : B_FINGERPRINT_READER_ERROR;
	}
};


// #pragma mark - SynapticsDevice


SynapticsDevice::SynapticsDevice(const char* path)
	:
	FingerprintDevice(path),
	fDevice(NULL),
	fRequest(NULL),
	fReply(NULL),
	fInterrupt(NULL),
	fLastSequence(0),
	fCommandSequence(0),
	fFingerOnSensor(false),
	fCompleteOnRemoval(false),
	fTimedOut(false),
	fVersionMajor(0),
	fVersionMinor(0),
	fBuildNumber(0)
{
	fName = "Synaptics fingerprint reader";
}


SynapticsDevice::~SynapticsDevice()
{
	delete fDevice;
}


/*static*/ bool
SynapticsDevice::Supports(uint16 vendor, uint16 product)
{
	if (vendor != kSynapticsVendor)
		return false;
	for (size_t i = 0; i < B_COUNT_OF(kSynapticsProducts); i++) {
		if (kSynapticsProducts[i] == product)
			return true;
	}
	return false;
}


int32
SynapticsDevice::EnrollStages() const
{
	return kEnrollStages;
}


size_t
SynapticsDevice::MaxIDLength() const
{
	return kMaxIDLength;
}


bool
SynapticsDevice::IsOpen() const
{
	return fDevice != NULL;
}


status_t
SynapticsDevice::Open()
{
	if (fDevice != NULL)
		return B_OK;
	if (IsRemoved())
		return B_FINGERPRINT_NO_READER;

	fDevice = new(std::nothrow) BUSBDevice(fPath.String());
	if (fDevice == NULL)
		return B_NO_MEMORY;
	if (fDevice->InitCheck() != B_OK) {
		delete fDevice;
		fDevice = NULL;
		return B_FINGERPRINT_NO_READER;
	}

	const BUSBConfiguration* configuration = fDevice->ActiveConfiguration();
	if (configuration == NULL) {
		fDevice->SetConfiguration(fDevice->ConfigurationAt(0));
		configuration = fDevice->ActiveConfiguration();
	}
	fRequest = fReply = fInterrupt = NULL;
	const BUSBInterface* interface = configuration != NULL
		? configuration->InterfaceAt(0) : NULL;
	for (uint32 i = 0; interface != NULL && i < interface->CountEndpoints();
			i++) {
		const BUSBEndpoint* endpoint = interface->EndpointAt(i);
		uint8 address = endpoint->Descriptor()->endpoint_address;
		if (address == kRequestEndpoint)
			fRequest = endpoint;
		else if (address == kReplyEndpoint)
			fReply = endpoint;
		else if (address == kInterruptEndpoint)
			fInterrupt = endpoint;
	}
	if (fRequest == NULL || fReply == NULL || fInterrupt == NULL) {
		ERROR("%s: the reader's endpoints are missing\n", fPath.String());
		Close();
		return B_FINGERPRINT_READER_ERROR;
	}

	if (fSerial.IsEmpty())
		fSerial = fDevice->SerialNumberString();
	fFingerOnSensor = false;

	status_t status = _Drain();
	if (status == B_NOT_SUPPORTED) {
		ERROR("usb_raw has no transfers with a time limit\n");
		delete fDevice;
		fDevice = NULL;
		return B_NOT_SUPPORTED;
	}

	status = _GetVersion();
	if (status != B_OK)
		status = _GetVersion();
	if (status != B_OK) {
		Close();
		return status;
	}

	InitHandler handler;
	status = _Run(kCommandInit, NULL, 0, handler, NULL,
		system_time() + 10000000);
	if (status == B_OK || status == B_CANCELED)
		status = handler.Status();
	if (status != B_OK) {
		ERROR("initializing the reader failed: %s\n", strerror(status));
		delete fDevice;
		fDevice = NULL;
		return status;
	}

	TRACE("%s open: firmware %u.%u build %" B_PRIu32 ", serial %s\n",
		fPath.String(), fVersionMajor, fVersionMinor, fBuildNumber,
		fSerial.String());
	return B_OK;
}


void
SynapticsDevice::Close()
{
	if (fDevice == NULL)
		return;

	if (fRequest != NULL && fReply != NULL && fInterrupt != NULL
		&& !IsRemoved()) {
		ClearCancel();
		PowerDownHandler handler;
		status_t status = _Run(kCommandPowerDown, NULL, 0, handler, NULL,
			system_time() + 3000000);
		if (status == B_OK)
			status = handler.Status();
		TRACE("power down: %s\n", strerror(status));
	}

	delete fDevice;
	fDevice = NULL;
	fRequest = fReply = fInterrupt = NULL;
}


status_t
SynapticsDevice::Enroll(const char* id, FingerprintListener* listener)
{
	if (fDevice == NULL)
		return B_NO_INIT;

	size_t idLength = min_c(strlen(id), kMaxIDLength);
	uint8 payload[2 + kMaxIDLength];
	payload[0] = 0;
		// no backup options on Prometheus
	payload[1] = 1;
		// the reader's finger number: the ID tells prints apart
	memcpy(payload + 2, id, idLength);

	EnrollHandler handler;
	status_t status = _Run(kCommandEnroll, payload, idLength + 2, handler,
		listener);
	if (status == B_OK)
		status = handler.Status();
	return status;
}


status_t
SynapticsDevice::Identify(BString& id, FingerprintListener* listener)
{
	if (fDevice == NULL)
		return B_NO_INIT;

	IdentifyHandler handler;
	status_t status = _Run(kCommandIdentify, NULL, 0, handler, listener);
	if (handler.fKnown) {
		// The result stands, even if the finger was not lifted in time.
		if (status != B_OK)
			TRACE("identify: after the result: %s\n", strerror(status));
		id = handler.fID;
		return handler.Status();
	}
	return status;
}


status_t
SynapticsDevice::Delete(const char* id)
{
	if (fDevice == NULL)
		return B_NO_INIT;

	size_t idLength = min_c(strlen(id), kMaxIDLength);
	uint8 payload[1 + kMaxIDLength];
	payload[0] = 1;
	memcpy(payload + 1, id, idLength);

	DeleteHandler handler;
	status_t status = _Run(kCommandDeletePrint, payload, idLength + 1,
		handler, NULL, system_time() + 30000000);
	if (status == B_OK)
		status = handler.Status();
	return status;
}


status_t
SynapticsDevice::EraseAll()
{
	if (fDevice == NULL)
		return B_NO_INIT;

	DeleteHandler handler;
	status_t status = _Run(kCommandDeleteAll, NULL, 0, handler, NULL,
		system_time() + 60000000);
	if (status == B_OK)
		status = handler.Status();
	return status;
}


// #pragma mark - protocol


status_t
SynapticsDevice::_GetVersion()
{
	status_t status = _SendFirmwareCommand(kFirmwareGetVersion);
	if (status != B_OK)
		return status;

	uint8 reply[64];
	ssize_t length = fReply->BulkTransfer(reply, 40, kReplyTimeout);
	if (length < 0) {
		ERROR("version: %s\n", strerror(length));
		return length;
	}
	if (length < 38) {
		ERROR("version: the reply is too short (%zd bytes)\n", length);
		return B_FINGERPRINT_READER_ERROR;
	}

	uint16 status16 = reply[0] | (reply[1] << 8);
	if (status16 != 0) {
		ERROR("version: the reader answered %u\n", status16);
		return B_FINGERPRINT_READER_ERROR;
	}

	fBuildNumber = reply[6] | (reply[7] << 8) | (reply[8] << 16)
		| ((uint32)reply[9] << 24);
	fVersionMajor = reply[10];
	fVersionMinor = reply[11];
	char name[64];
	snprintf(name, sizeof(name), "Synaptics fingerprint reader (%u.%u)",
		fVersionMajor, fVersionMinor);
	fName = name;
	return B_OK;
}


status_t
SynapticsDevice::_SendFirmwareCommand(uint8 command)
{
	ssize_t length = fRequest->BulkTransfer(&command, 1, kRequestTimeout);
	if (length < 0)
		return length;
	return length == 1 ? B_OK : B_IO_ERROR;
}


/*!	\a sequence 0 starts a command with the next sequence number, -1 uses the
	next number without making it the command's (a cancel), and a positive
	one continues the command that has it.
*/
status_t
SynapticsDevice::_Send(uint8 messageID, const uint8* payload, size_t length,
	int32 sequence)
{
	if (length > 255)
		return B_BAD_VALUE;

	uint8 number;
	if (sequence <= 0) {
		fLastSequence = fLastSequence == 255 ? 1 : fLastSequence + 1;
		number = fLastSequence;
		if (sequence == 0)
			fCommandSequence = number;
	} else {
		number = sequence;
		fLastSequence = number;
	}

	uint8 buffer[1 + kMessageHeaderLength + 255];
	buffer[0] = kFirmwareACECommand;
	buffer[1] = kMessageHeaderID;
	buffer[2] = number;
	buffer[3] = messageID;
	buffer[4] = length;
	if (length > 0)
		memcpy(buffer + 5, payload, length);

	TRACE("> 0x%02x seq %u, %zu bytes\n", messageID, number, length);
	ssize_t written = fRequest->BulkTransfer(buffer,
		1 + kMessageHeaderLength + length, kRequestTimeout);
	if (written < 0) {
		ERROR("sending 0x%02x: %s\n", messageID, strerror(written));
		return written;
	}
	return (size_t)written == 1 + kMessageHeaderLength + length
		? B_OK : B_IO_ERROR;
}


status_t
SynapticsDevice::_Receive(Response& response)
{
	ssize_t length = fReply->BulkTransfer(response.buffer,
		sizeof(response.buffer), kReplyTimeout);
	if (length < 0) {
		ERROR("receiving: %s\n", strerror(length));
		return length;
	}
	if ((size_t)length < kFirmwareReplyHeader + kMessageHeaderLength) {
		ERROR("a reply of %zd bytes\n", length);
		return B_FINGERPRINT_READER_ERROR;
	}

	response.firmwareStatus = response.buffer[0] | (response.buffer[1] << 8);
	const uint8* message = response.buffer + kFirmwareReplyHeader;
	size_t messageLength = length - kFirmwareReplyHeader;
	if (message[0] != kMessageHeaderID) {
		ERROR("a corrupt reply (firmware status %u)\n",
			response.firmwareStatus);
		return B_FINGERPRINT_READER_ERROR;
	}

	response.sequence = message[1];
	response.id = message[2];
	response.length = message[3];
	if (response.length > messageLength - kMessageHeaderLength) {
		ERROR("a reply that is cut short\n");
		return B_FINGERPRINT_READER_ERROR;
	}
	response.payload = message + kMessageHeaderLength;
	response.complete = is_complete(response.id);
	response.result = kResultSuccess;
	if (is_failure(response.id) || response.id == kResponseGeneralError) {
		if (response.length != 2) {
			ERROR("a failure (0x%02x) without its code\n", response.id);
			return B_FINGERPRINT_READER_ERROR;
		}
		response.result = (response.payload[0] << 8) | response.payload[1];
	}

	TRACE("< 0x%02x seq %u, %u bytes, result %d%s\n", response.id,
		response.sequence, response.length, (int)response.result,
		response.complete ? ", complete" : "");
	return B_OK;
}


/*!	Waits until the reader has another message for the command that runs,
	and asks for it; or, once the operation is cancelled, removed or past
	its deadline, cancels it on the reader (whose answer comes next).
*/
status_t
SynapticsDevice::_WaitForMessage(bool& cancelSent, bigtime_t deadline)
{
	while (true) {
		if (!cancelSent) {
			bool timedOut = deadline != B_INFINITE_TIMEOUT
				&& system_time() >= deadline;
			if (IsCancelled() || IsRemoved() || timedOut) {
				fTimedOut = timedOut && !IsCancelled();
				status_t status = _Send(kCommandCancel, NULL, 0, -1);
				if (status != B_OK)
					return status;
				cancelSent = true;
				return B_OK;
			}
		}

		uint8 data[8];
		ssize_t length = fInterrupt->InterruptTransfer(data, sizeof(data),
			kInterruptSlice);
		if (length == B_TIMED_OUT)
			continue;
		if (length < 0) {
			ERROR("waiting for the reader: %s\n", strerror(length));
			return length;
		}
		if (length > 0 && (data[0] & kAsyncMessagePending) != 0)
			return _SendFirmwareCommand(kFirmwareAsyncRead);
	}
}


/*!	Runs a command until its last answer: like libfprint's command state
	machine. The handler sees every answer that belongs to the command.
*/
status_t
SynapticsDevice::_Run(uint8 messageID, const uint8* payload, size_t length,
	Handler& handler, FingerprintListener* listener, bigtime_t deadline)
{
	fCompleteOnRemoval = false;
	fTimedOut = false;

	status_t status = _Send(messageID, payload, length, 0);
	if (status != B_OK)
		return status;

	bool cancelSent = false;
	while (true) {
		Response response;
		status = _Receive(response);
		if (status != B_OK)
			return status;

		if (response.id == kEventFingerReport) {
			bool down = response.length == 1 && response.payload[0] == 1;
			fFingerOnSensor = down;
			if (listener != NULL)
				listener->FingerState(down);
			if (!down && fCompleteOnRemoval)
				return B_OK;
		} else if (response.id == kResponseCancelOK) {
			return fTimedOut ? B_TIMED_OUT : B_CANCELED;
		} else if (response.id == kResponseCancelFailed) {
			ERROR("the reader could not cancel (%d)\n", (int)response.result);
			return B_FINGERPRINT_READER_ERROR;
		} else if (response.sequence == 0) {
			if (response.id == kResponseGeneralError) {
				ERROR("general error %d\n", (int)response.result);
				return B_FINGERPRINT_READER_ERROR;
			}
			// anything else without a sequence number is not ours
		} else {
			if (response.sequence != fCommandSequence) {
				TRACE("sequence %u, expected %u\n", response.sequence,
					fCommandSequence);
			}
			handler.fFollowUp = false;
			handler.Handle(*this, response, listener);
			if (handler.fFollowUp)
				continue;
			if (response.complete && !fCompleteOnRemoval)
				return B_OK;
			if (fCompleteOnRemoval) {
				bigtime_t removal = system_time() + kRemovalWait;
				if (deadline == B_INFINITE_TIMEOUT || removal < deadline)
					deadline = removal;
			}
		}

		status = _WaitForMessage(cancelSent, deadline);
		if (status != B_OK)
			return status;
	}
}


/*!	Reads what an earlier session left behind on the reader. The first
	transfer also finds out whether usb_raw has time limits
	(B_NOT_SUPPORTED when it has not).
*/
status_t
SynapticsDevice::_Drain()
{
	for (int32 i = 0; i < 8; i++) {
		uint8 data[8];
		ssize_t length = fInterrupt->InterruptTransfer(data, sizeof(data),
			50000);
		if (length == B_NOT_SUPPORTED)
			return B_NOT_SUPPORTED;
		if (length <= 0 || (data[0] & kAsyncMessagePending) == 0)
			return B_OK;
		if (_SendFirmwareCommand(kFirmwareAsyncRead) != B_OK)
			return B_OK;
		Response response;
		if (_Receive(response) != B_OK)
			return B_OK;
		TRACE("drained 0x%02x\n", response.id);
	}
	return B_OK;
}


// #pragma mark - handlers


void
InitHandler::Handle(SynapticsDevice& device,
	const SynapticsDevice::Response& response, FingerprintListener* listener)
{
	if (response.id == kResponseInitOK) {
		fStatus = B_OK;
		return;
	}
	if (response.id != kResponseInitFailed)
		return;

	if (response.result == kResultOperationDenied) {
		// initialized already
		fStatus = B_OK;
	} else if (response.result == kResultBusy) {
		// an operation of an earlier session still runs: cancel it
		TRACE("the reader is busy: cancelling\n");
		fStatus = device._Send(kCommandCancel, NULL, 0,
			device.fCommandSequence);
		fFollowUp = fStatus == B_OK;
	} else {
		ERROR("init failed: %d\n", (int)response.result);
		fStatus = B_FINGERPRINT_READER_ERROR;
	}
}


void
IdentifyHandler::Handle(SynapticsDevice& device,
	const SynapticsDevice::Response& response, FingerprintListener* listener)
{
	switch (response.id) {
		case kResponseIdentifyReady:
			if (listener != NULL)
				listener->FingerNeeded();
			return;

		case kResponseCaptureComplete:
			if (listener != NULL)
				listener->Captured();
			return;

		case kResponseIdentifyFailed:
			if (response.result == kResultStimulusError)
				fStatus = B_BUSY;
			else if (response.result == kResultNoMatch)
				fStatus = B_FINGERPRINT_NO_MATCH;
			else if (response.result == kResultNoRecord
				|| response.result == kResultDatabaseEmpty) {
				fStatus = B_FINGERPRINT_NO_PRINTS;
			} else {
				ERROR("identify failed: %d\n", (int)response.result);
				fStatus = B_FINGERPRINT_READER_ERROR;
				fKnown = true;
				if (listener != NULL)
					listener->IdentifyResult(fStatus, NULL);
				return;
			}
			break;

		case kResponseIdentifyOK:
		{
			if (response.length < 3) {
				fStatus = B_FINGERPRINT_READER_ERROR;
				fKnown = true;
				if (listener != NULL)
					listener->IdentifyResult(fStatus, NULL);
				return;
			}
			size_t idLength = strnlen((const char*)response.payload + 3,
				response.length - 3);
			fID.SetTo((const char*)response.payload + 3, idLength);
			TRACE("identified \"%s\" (score %u.%02u)\n", fID.String(),
				response.payload[0], response.payload[1]);
			fStatus = B_OK;
			break;
		}

		default:
			return;
	}

	fKnown = true;
	if (listener != NULL)
		listener->IdentifyResult(fStatus, fStatus == B_OK ? fID.String() : NULL);
	if (device.fFingerOnSensor)
		device.fCompleteOnRemoval = true;
}
