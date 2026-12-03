/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "FingerprintServer.h"

#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <Catalog.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <Fingerprint.h>
#include <MessageRunner.h>
#include <Path.h>
#include <Roster.h>

#include "SynapticsDevice.h"
#include "Trace.h"
#include "VerifyWindow.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "FingerprintServer"


bool gTrace = false;

static const uint32 kMsgReaderAdded = 'fsRA';
static const uint32 kMsgReaderRemoved = 'fsRR';
static const uint32 kMsgRequestTimeout = 'fsRT';

static const bigtime_t kDefaultVerifyTimeout = 60000000;
static const int32 kDefaultAttempts = 5;


static void
random_bytes(void* buffer, size_t size)
{
	int fd = open("/dev/urandom", O_RDONLY);
	if (fd >= 0) {
		ssize_t bytes = read(fd, buffer, size);
		close(fd);
		if (bytes == (ssize_t)size)
			return;
	}
	bigtime_t now = system_time();
	memcpy(buffer, &now, min_c(size, sizeof(now)));
}


static BString
make_print_id(int32 finger, size_t maxLength)
{
	// libfprint's format: FP1-<date>-<finger>-<random>-<user>
	time_t now = time(NULL);
	struct tm date;
	localtime_r(&now, &date);
	uint32 random;
	random_bytes(&random, sizeof(random));

	const char* user = "user";
	struct passwd* entry = getpwuid(getuid());
	if (entry != NULL && entry->pw_name != NULL)
		user = entry->pw_name;

	char id[128];
	snprintf(id, sizeof(id), "FP1-%04d%02d%02d-%X-%08" B_PRIX32 "-%s",
		date.tm_year + 1900, date.tm_mon + 1, date.tm_mday, (int)finger,
		random, user);
	BString result(id);
	result.Truncate(maxLength);
	return result;
}


static BString
device_path(BUSBDevice* device)
{
	// Location() leaves out "/dev/bus/usb"
	BString path("/dev/bus/usb");
	path << device->Location();
	return path;
}


static bool
valid_finger(int32 finger)
{
	return finger >= B_FINGER_LEFT_THUMB && finger <= B_FINGER_RIGHT_LITTLE;
}


// #pragma mark -


FingerprintServer::FingerprintServer()
	:
	BServer(B_FINGERPRINT_SERVER_SIGNATURE, true, NULL),
	fStarting(true),
	fNextRequest(1)
{
	BPath tracePath;
	if (getenv("FINGERPRINT_TRACE") != NULL)
		gTrace = true;
	else if (find_directory(B_USER_SETTINGS_DIRECTORY, &tracePath) == B_OK
		&& tracePath.Append("system/fingerprint/trace") == B_OK
		&& BEntry(tracePath.Path()).Exists()) {
		gTrace = true;
	}

	fMessenger = BMessenger(this);
	fGallery.Load();

	// Finds the readers there are now, before the first request is looked
	// at; later ones are announced to the looper.
	BUSBRoster::Start();
	fStarting = false;
}


FingerprintServer::~FingerprintServer()
{
	BUSBRoster::Stop();
	for (size_t i = 0; i < fReaders.size(); i++)
		delete fReaders[i];
}


void
FingerprintServer::ReadyToRun()
{
	SetPulseRate(1000000);
	INFORM("started, %zu reader(s), %zu print(s) known\n", fReaders.size(),
		(size_t)(fReaders.empty()
			? 0 : fGallery.CountPrints(fReaders[0]->Serial())));
}


bool
FingerprintServer::QuitRequested()
{
	while (!fRequests.empty())
		_Finish(fRequests.begin()->second, B_CANCELED);
	return true;
}


void
FingerprintServer::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case B_FINGERPRINT_GET_STATUS:
			_HandleGetStatus(message);
			break;
		case B_FINGERPRINT_LIST_PRINTS:
			_HandleListPrints(message);
			break;
		case B_FINGERPRINT_VERIFY:
			_HandleVerify(message);
			break;
		case B_FINGERPRINT_ENROLL:
			_HandleEnroll(message);
			break;
		case B_FINGERPRINT_CANCEL:
			_HandleCancel(message);
			break;
		case B_FINGERPRINT_DELETE_PRINT:
			_HandleDelete(message);
			break;
		case B_FINGERPRINT_ERASE_READER:
			_HandleErase(message);
			break;
		case B_FINGERPRINT_RENAME_PRINT:
			_HandleRename(message);
			break;
		case B_FINGERPRINT_START_WATCHING:
		case B_FINGERPRINT_STOP_WATCHING:
			_HandleWatching(message);
			break;

		case kMsgJobEvent:
			_HandleJobEvent(message);
			break;
		case kMsgJobDone:
			_HandleJobDone(message);
			break;

		case kMsgReaderAdded:
			_AddReader(message->GetString("path"),
				message->GetString("serial"),
				message->GetUInt16("vendor", 0),
				message->GetUInt16("product", 0));
			break;
		case kMsgReaderRemoved:
			_RemoveReader(message->GetString("path"));
			break;
		case kMsgReaderStopped:
		{
			Reader* reader;
			if (message->FindPointer("reader", (void**)&reader) == B_OK) {
				// a reader removed earlier
				for (size_t i = 0; i < fReaders.size(); i++) {
					if (fReaders[i] == reader)
						return;
				}
				delete reader;
			}
			break;
		}

		case kMsgRequestTimeout:
		{
			Request* request = _FindRequest(message->GetInt32("request", -1));
			if (request != NULL) {
				TRACE("request %d timed out\n", (int)request->id);
				_Finish(request, B_TIMED_OUT);
			}
			break;
		}

		case kMsgPromptCancel:
		{
			Request* request = _FindRequest(message->GetInt32("request", -1));
			if (request != NULL)
				_Finish(request, B_CANCELED);
			break;
		}

		default:
			BServer::MessageReceived(message);
	}
}


void
FingerprintServer::Pulse()
{
	// requests of applications that have gone away
	std::vector<Request*> gone;
	for (std::map<int32, Request*>::iterator iterator = fRequests.begin();
			iterator != fRequests.end(); iterator++) {
		if (!iterator->second->target.IsValid())
			gone.push_back(iterator->second);
	}
	for (size_t i = 0; i < gone.size(); i++) {
		TRACE("request %d: its application is gone\n", (int)gone[i]->id);
		_Finish(gone[i], B_CANCELED);
	}

	for (size_t i = fWatchers.size(); i-- > 0;) {
		if (!fWatchers[i].IsValid())
			fWatchers.erase(fWatchers.begin() + i);
	}
}


// #pragma mark - readers


status_t
FingerprintServer::DeviceAdded(BUSBDevice* device)
{
	if (!SynapticsDevice::Supports(device->VendorID(), device->ProductID()))
		return B_ERROR;

	BString path = device_path(device);
	if (fStarting) {
		_AddReader(path.String(), device->SerialNumberString(),
			device->VendorID(), device->ProductID());
	} else {
		BMessage message(kMsgReaderAdded);
		message.AddString("path", path);
		message.AddString("serial", device->SerialNumberString());
		message.AddUInt16("vendor", device->VendorID());
		message.AddUInt16("product", device->ProductID());
		fMessenger.SendMessage(&message);
	}
	return B_OK;
		// to be told when it goes
}


void
FingerprintServer::DeviceRemoved(BUSBDevice* device)
{
	BMessage message(kMsgReaderRemoved);
	message.AddString("path", device_path(device));
	fMessenger.SendMessage(&message);
}


void
FingerprintServer::_AddReader(const char* path, const char* serial,
	uint16 vendor, uint16 product)
{
	if (path == NULL)
		return;
	for (size_t i = 0; i < fReaders.size(); i++) {
		if (strcmp(fReaders[i]->Device()->Path(), path) == 0)
			return;
	}

	BString readerSerial(serial);
	if (readerSerial.IsEmpty()) {
		// prints are kept per reader: one without a serial number goes by
		// its kind
		readerSerial.SetToFormat("%04x:%04x", vendor, product);
	}

	SynapticsDevice* device = new(std::nothrow) SynapticsDevice(path);
	Reader* reader = device != NULL
		? new(std::nothrow) Reader(device, readerSerial.String(), fMessenger)
		: NULL;
	if (reader == NULL || reader->Start() != B_OK) {
		ERROR("cannot run the reader at %s\n", path);
		if (reader != NULL)
			delete reader;
		else
			delete device;
		return;
	}

	INFORM("reader %04x:%04x at %s, serial %s\n", vendor, product, path,
		readerSerial.String());
	fReaders.push_back(reader);
	if (!fStarting)
		_NotifyWatchers();
}


void
FingerprintServer::_RemoveReader(const char* path)
{
	if (path == NULL)
		return;

	for (size_t i = 0; i < fReaders.size(); i++) {
		Reader* reader = fReaders[i];
		if (strcmp(reader->Device()->Path(), path) != 0)
			continue;

		INFORM("reader at %s removed\n", path);
		fReaders.erase(fReaders.begin() + i);
		reader->Device()->SetRemoved();
		reader->Stop();
			// deleted once its worker has stopped

		std::vector<Request*> requests;
		for (std::map<int32, Request*>::iterator iterator = fRequests.begin();
				iterator != fRequests.end(); iterator++) {
			if (iterator->second->reader == reader)
				requests.push_back(iterator->second);
		}
		for (size_t j = 0; j < requests.size(); j++) {
			requests[j]->reader = NULL;
			_Finish(requests[j], B_FINGERPRINT_NO_READER);
		}

		for (std::map<int32, BMessage*>::iterator iterator
					= fPendingReplies.begin();
				iterator != fPendingReplies.end(); iterator++) {
			_Reply(iterator->second, B_FINGERPRINT_NO_READER);
			delete iterator->second;
		}
		fPendingReplies.clear();

		_NotifyWatchers();
		return;
	}
}


Reader*
FingerprintServer::_DefaultReader() const
{
	return fReaders.empty() ? NULL : fReaders[0];
}


// #pragma mark - requests


void
FingerprintServer::_HandleGetStatus(BMessage* message)
{
	BMessage reply(B_REPLY);
	Reader* reader = _DefaultReader();
	reply.AddBool("available", reader != NULL);
	if (reader != NULL) {
		reply.AddString("reader", reader->Name());
		reply.AddInt32("enroll_stages", reader->Device()->EnrollStages());
		std::vector<Print> prints;
		fGallery.GetPrints(reader->Serial(), prints);
		reply.AddInt32("enrolled", prints.size());
		for (size_t i = 0; i < prints.size(); i++)
			reply.AddInt32("finger", prints[i].finger);
	} else
		reply.AddInt32("enrolled", 0);
	_Reply(message, B_OK, &reply);
}


void
FingerprintServer::_HandleListPrints(BMessage* message)
{
	BMessage reply(B_REPLY);
	Reader* reader = _DefaultReader();
	if (reader != NULL) {
		std::vector<Print> prints;
		fGallery.GetPrints(reader->Serial(), prints);
		for (size_t i = 0; i < prints.size(); i++) {
			BMessage print;
			print.AddString("id", prints[i].id);
			print.AddInt32("finger", prints[i].finger);
			print.AddString("name", prints[i].name);
			print.AddInt64("created", prints[i].created);
			reply.AddMessage("print", &print);
		}
	}
	_Reply(message, reader != NULL ? B_OK : B_FINGERPRINT_NO_READER, &reply);
}


void
FingerprintServer::_HandleVerify(BMessage* message)
{
	Reader* reader = _DefaultReader();
	if (reader == NULL) {
		_Reply(message, B_FINGERPRINT_NO_READER);
		return;
	}
	if (fGallery.CountPrints(reader->Serial()) == 0) {
		_Reply(message, B_FINGERPRINT_NO_PRINTS);
		return;
	}

	BMessenger target;
	if (message->FindMessenger("target", &target) != B_OK
		|| !target.IsValid()) {
		_Reply(message, B_BAD_VALUE);
		return;
	}

	Request* request = new(std::nothrow) Request;
	if (request == NULL) {
		_Reply(message, B_NO_MEMORY);
		return;
	}
	request->id = fNextRequest++;
	request->what = B_FINGERPRINT_VERIFY;
	request->reader = reader;
	request->target = target;
	request->team = message->ReturnAddress().Team();
	_AppName(request->team, request->appName);
	request->flags = message->GetInt32("flags", 0);
	request->attemptsLeft = message->GetInt32("attempts", kDefaultAttempts);
	if (request->attemptsLeft < 1 || request->attemptsLeft > 20)
		request->attemptsLeft = kDefaultAttempts;
	request->identifyKnown = false;
	request->identifyStatus = B_OK;
	request->window = NULL;
	request->finger = 0;

	bigtime_t timeout = message->GetInt64("timeout", kDefaultVerifyTimeout);
	if (timeout <= 0)
		timeout = kDefaultVerifyTimeout;
	BMessage timeoutMessage(kMsgRequestTimeout);
	timeoutMessage.AddInt32("request", request->id);
	request->timeout = new(std::nothrow) BMessageRunner(fMessenger,
		&timeoutMessage, timeout, 1);

	fRequests[request->id] = request;

	if ((request->flags & B_FINGERPRINT_NO_PROMPT) == 0) {
		request->window = new VerifyWindow(request->id, request->team,
			request->appName.String(), message->GetString("reason", NULL));
		request->window->Show();
		request->window->Activate();
	}

	TRACE("request %d: %s verifies (%s)\n", (int)request->id,
		request->appName.String(), message->GetString("reason", ""));

	Job job;
	job.kind = kJobIdentify;
	job.request = request->id;
	reader->Queue(job);

	BMessage reply(B_REPLY);
	reply.AddInt32("request", request->id);
	_Reply(message, B_OK, &reply);
}


void
FingerprintServer::_HandleEnroll(BMessage* message)
{
	Reader* reader = _DefaultReader();
	if (reader == NULL) {
		_Reply(message, B_FINGERPRINT_NO_READER);
		return;
	}

	int32 finger = message->GetInt32("finger", 0);
	BMessenger target;
	if (!valid_finger(finger)
		|| message->FindMessenger("target", &target) != B_OK
		|| !target.IsValid()) {
		_Reply(message, B_BAD_VALUE);
		return;
	}
	if (fGallery.FindFinger(reader->Serial(), finger) != NULL) {
		_Reply(message, B_FINGERPRINT_ALREADY_ENROLLED);
		return;
	}

	Request* request = new(std::nothrow) Request;
	if (request == NULL) {
		_Reply(message, B_NO_MEMORY);
		return;
	}
	request->id = fNextRequest++;
	request->what = B_FINGERPRINT_ENROLL;
	request->reader = reader;
	request->target = target;
	request->team = message->ReturnAddress().Team();
	_AppName(request->team, request->appName);
	request->flags = 0;
	request->attemptsLeft = 0;
	request->identifyKnown = false;
	request->identifyStatus = B_OK;
	request->timeout = NULL;
	request->window = NULL;
	request->finger = finger;
	request->name = message->GetString("name", "");
	request->printID = make_print_id(finger, reader->Device()->MaxIDLength());

	fRequests[request->id] = request;
	TRACE("request %d: %s enrolls finger %d as %s\n", (int)request->id,
		request->appName.String(), (int)finger, request->printID.String());

	Job job;
	job.kind = kJobEnroll;
	job.request = request->id;
	job.id = request->printID;
	reader->Queue(job);

	BMessage reply(B_REPLY);
	reply.AddInt32("request", request->id);
	reply.AddInt32("stages", reader->Device()->EnrollStages());
	_Reply(message, B_OK, &reply);
}


void
FingerprintServer::_HandleCancel(BMessage* message)
{
	Request* request = _FindRequest(message->GetInt32("request", -1));
	if (request == NULL) {
		_Reply(message, B_BAD_VALUE);
		return;
	}
	_Finish(request, B_CANCELED);
	_Reply(message, B_OK);
}


void
FingerprintServer::_HandleDelete(BMessage* message)
{
	Reader* reader = _DefaultReader();
	if (reader == NULL) {
		_Reply(message, B_FINGERPRINT_NO_READER);
		return;
	}

	const Print* print = NULL;
	const char* id;
	int32 finger;
	if (message->FindString("id", &id) == B_OK)
		print = fGallery.Find(reader->Serial(), id);
	else if (message->FindInt32("finger", &finger) == B_OK)
		print = fGallery.FindFinger(reader->Serial(), finger);
	if (print == NULL) {
		_Reply(message, B_ENTRY_NOT_FOUND);
		return;
	}

	int32 pending = fNextRequest++;
	fPendingReplies[pending] = DetachCurrentMessage();

	Job job;
	job.kind = kJobDelete;
	job.request = pending;
	job.id = print->id;
	reader->Queue(job);
}


void
FingerprintServer::_HandleErase(BMessage* message)
{
	Reader* reader = _DefaultReader();
	if (reader == NULL) {
		_Reply(message, B_FINGERPRINT_NO_READER);
		return;
	}

	int32 pending = fNextRequest++;
	fPendingReplies[pending] = DetachCurrentMessage();

	Job job;
	job.kind = kJobErase;
	job.request = pending;
	reader->Queue(job);
}


void
FingerprintServer::_HandleRename(BMessage* message)
{
	Reader* reader = _DefaultReader();
	if (reader == NULL) {
		_Reply(message, B_FINGERPRINT_NO_READER);
		return;
	}

	const char* name;
	if (message->FindString("name", &name) != B_OK) {
		_Reply(message, B_BAD_VALUE);
		return;
	}

	const Print* print = NULL;
	const char* id;
	int32 finger;
	if (message->FindString("id", &id) == B_OK)
		print = fGallery.Find(reader->Serial(), id);
	else if (message->FindInt32("finger", &finger) == B_OK)
		print = fGallery.FindFinger(reader->Serial(), finger);
	if (print == NULL) {
		_Reply(message, B_ENTRY_NOT_FOUND);
		return;
	}

	// (only the list knows names: the reader is not asked)
	fGallery.Rename(reader->Serial(), BString(print->id), name);
	status_t status = fGallery.Save();
	_Reply(message, status);
	_NotifyWatchers();
}


void
FingerprintServer::_HandleWatching(BMessage* message)
{
	BMessenger target;
	if (message->FindMessenger("target", &target) != B_OK) {
		_Reply(message, B_BAD_VALUE);
		return;
	}

	for (size_t i = fWatchers.size(); i-- > 0;) {
		if (fWatchers[i] == target)
			fWatchers.erase(fWatchers.begin() + i);
	}
	if (message->what == B_FINGERPRINT_START_WATCHING)
		fWatchers.push_back(target);
	_Reply(message, B_OK);
}


// #pragma mark - jobs


void
FingerprintServer::_HandleJobEvent(BMessage* message)
{
	Request* request = _FindRequest(message->GetInt32("request", -1));
	if (request == NULL)
		return;

	int32 event = message->GetInt32("event", 0);
	if (event != kEventIdentifyResult) {
		BMessage forward(*message);
		forward.what = B_FINGERPRINT_EVENT;
		_SendEvent(request, forward);
	}

	switch (event) {
		case B_FINGERPRINT_PLACE_FINGER:
			if (!request->identifyKnown) {
				_PromptStatus(request,
					B_TRANSLATE("Touch the fingerprint reader."),
					FingerprintView::kWaiting);
			} else
				_PromptStatus(request, NULL, FingerprintView::kWaiting);
			break;

		case B_FINGERPRINT_FINGER_DOWN:
			_PromptStatus(request, NULL, FingerprintView::kFingerDown);
			break;

		case B_FINGERPRINT_FINGER_UP:
			_PromptStatus(request, NULL, FingerprintView::kWaiting);
			break;

		case kEventIdentifyResult:
		{
			status_t status = message->GetInt32("status", B_ERROR);
			const char* id = message->GetString("id", NULL);
			request->identifyKnown = true;
			request->identifyStatus = status;
			request->identifyID = id;

			if (status == B_OK) {
				const Print* print = request->reader != NULL
					? fGallery.Find(request->reader->Serial(), id) : NULL;
				if (print != NULL) {
					_Finish(request, B_OK, print);
					return;
				}
				// a print that another system put on the reader
				TRACE("request %d: \"%s\" is not ours\n", (int)request->id,
					id);
				status = request->identifyStatus = B_FINGERPRINT_NO_MATCH;
			}

			if (status == B_FINGERPRINT_NO_MATCH) {
				request->attemptsLeft--;
				BMessage noMatch(B_FINGERPRINT_EVENT);
				noMatch.AddInt32("request", request->id);
				noMatch.AddInt32("event", B_FINGERPRINT_NOT_RECOGNIZED);
				noMatch.AddInt32("attempts_left", request->attemptsLeft);
				_SendEvent(request, noMatch);
				if (request->attemptsLeft <= 0) {
					_Finish(request, B_FINGERPRINT_NO_MATCH);
					return;
				}
				_PromptStatus(request,
					B_TRANSLATE("Not recognized. Try again."),
					FingerprintView::kFailed);
			} else if (status == B_BUSY) {
				BMessage retry(B_FINGERPRINT_EVENT);
				retry.AddInt32("request", request->id);
				retry.AddInt32("event", B_FINGERPRINT_RETRY);
				retry.AddInt32("retry", B_FINGERPRINT_RETRY_REMOVE_FINGER);
				_SendEvent(request, retry);
				_PromptStatus(request,
					B_TRANSLATE("Lift your finger, then touch the reader "
						"again."),
					FingerprintView::kFailed);
			} else
				_Finish(request, status);
			break;
		}
	}
}


void
FingerprintServer::_HandleJobDone(BMessage* message)
{
	Reader* reader = NULL;
	message->FindPointer("reader", (void**)&reader);
	int32 id = message->GetInt32("request", -1);
	int32 kind = message->GetInt32("kind", -1);
	status_t status = message->GetInt32("status", B_ERROR);
	const char* printID = message->GetString("id", "");

	TRACE("job %d for request %d: %s\n", (int)kind, (int)id,
		strerror(status));

	if (kind == kJobDelete || kind == kJobErase) {
		std::map<int32, BMessage*>::iterator found = fPendingReplies.find(id);
		if (status == B_OK && reader != NULL) {
			if (kind == kJobDelete)
				fGallery.Remove(reader->Serial(), printID);
			else
				fGallery.RemoveAll(reader->Serial());
			fGallery.Save();
			_NotifyWatchers();
		}
		if (found != fPendingReplies.end()) {
			_Reply(found->second, status);
			delete found->second;
			fPendingReplies.erase(found);
		}
		return;
	}

	Request* request = _FindRequest(id);

	if (kind == kJobEnroll) {
		if (request == NULL) {
			if (status == B_OK && reader != NULL) {
				// enrolled after all, but nobody wants it any more
				Job job;
				job.kind = kJobDelete;
				job.request = 0;
				job.id = printID;
				reader->Queue(job);
			}
			return;
		}
		if (status != B_OK) {
			_Finish(request, status);
			return;
		}

		Print print;
		print.id = printID;
		print.finger = request->finger;
		print.name = request->name;
		print.created = time(NULL);
		print.reader = reader != NULL ? reader->Serial() : "";
		fGallery.Add(print);
		fGallery.Save();
		_Finish(request, B_OK, &print);
		_NotifyWatchers();
		return;
	}

	if (kind != kJobIdentify || request == NULL)
		return;

	if (request->identifyKnown) {
		status_t result = request->identifyStatus;
		if ((result == B_FINGERPRINT_NO_MATCH && request->attemptsLeft > 0)
			|| result == B_BUSY) {
			// once more
			request->identifyKnown = false;
			Job job;
			job.kind = kJobIdentify;
			job.request = request->id;
			if (request->reader != NULL)
				request->reader->Queue(job);
			else
				_Finish(request, B_FINGERPRINT_NO_READER);
			return;
		}
		_Finish(request, result);
		return;
	}

	_Finish(request, status == B_OK ? B_FINGERPRINT_READER_ERROR : status);
}


// #pragma mark -


Request*
FingerprintServer::_FindRequest(int32 id) const
{
	std::map<int32, Request*>::const_iterator found = fRequests.find(id);
	return found != fRequests.end() ? found->second : NULL;
}


void
FingerprintServer::_SendEvent(Request* request, BMessage& event)
{
	event.RemoveName("request");
	event.AddInt32("request", request->id);
	request->target.SendMessage(&event, (BHandler*)NULL, 1000000);
}


/*!	Ends a request: its target gets B_FINGERPRINT_DONE, the prompt closes,
	and a job that still runs for it is cancelled. \a request is deleted.
*/
void
FingerprintServer::_Finish(Request* request, status_t status,
	const Print* print)
{
	TRACE("request %d done: %s\n", (int)request->id, strerror(status));
	fRequests.erase(request->id);

	BMessage done(B_FINGERPRINT_EVENT);
	done.AddInt32("event", B_FINGERPRINT_DONE);
	done.AddInt32("status", status);
	if (print != NULL) {
		done.AddInt32("finger", print->finger);
		done.AddString("name", print->name);
		if (request->what == B_FINGERPRINT_ENROLL)
			done.AddString("id", print->id);
	}
	_SendEvent(request, done);

	// A match leaves the reader to wait for the finger to be lifted.
	if (status != B_OK && request->reader != NULL)
		request->reader->Cancel(request->id);

	delete request->timeout;

	if (request->window != NULL) {
		BMessenger window(request->window);
		if (status == B_OK) {
			request->window->SetStatus(B_TRANSLATE("Recognized."),
				FingerprintView::kMatched);
			BMessage close(kMsgPromptClose);
			BMessageRunner::StartSending(window, &close, 600000, 1);
		} else
			window.SendMessage(kMsgPromptClose);
	}

	delete request;
}


void
FingerprintServer::_PromptStatus(Request* request, const char* text,
	int32 state)
{
	if (request->window == NULL)
		return;

	BMessage message(kMsgPromptStatus);
	if (text != NULL)
		message.AddString("text", text);
	message.AddInt32("state", state);
	request->window->PostMessage(&message);
}


void
FingerprintServer::_NotifyWatchers()
{
	BMessage changed(B_FINGERPRINT_CHANGED);
	Reader* reader = _DefaultReader();
	changed.AddBool("available", reader != NULL);
	changed.AddInt32("enrolled",
		reader != NULL ? fGallery.CountPrints(reader->Serial()) : 0);
	for (size_t i = 0; i < fWatchers.size(); i++)
		fWatchers[i].SendMessage(&changed, (BHandler*)NULL, 1000000);
}


void
FingerprintServer::_Reply(BMessage* message, status_t status, BMessage* reply)
{
	BMessage simple(B_REPLY);
	if (reply == NULL)
		reply = &simple;
	reply->RemoveName("status");
	reply->AddInt32("status", status);
	message->SendReply(reply);
}


void
FingerprintServer::_AppName(team_id team, BString& name) const
{
	app_info info;
	if (be_roster->GetRunningAppInfo(team, &info) == B_OK) {
		name = info.ref.name;
		return;
	}

	team_info teamInfo;
	if (get_team_info(team, &teamInfo) == B_OK) {
		name = teamInfo.args;
		int32 space = name.FindFirst(' ');
		if (space > 0)
			name.Truncate(space);
		int32 slash = name.FindLast('/');
		if (slash >= 0)
			name.Remove(0, slash + 1);
		if (!name.IsEmpty())
			return;
	}
	name = B_TRANSLATE("An application");
}


// #pragma mark -


int
main()
{
	FingerprintServer* server = new FingerprintServer;
	server->Run();
	delete server;
	return 0;
}
