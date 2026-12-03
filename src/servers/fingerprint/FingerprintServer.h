/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef FINGERPRINT_SERVER_H
#define FINGERPRINT_SERVER_H


#include <map>
#include <vector>

#include <Application.h>
#include <Messenger.h>
#include <USBKit.h>

#include <Server.h>

#include "PrintGallery.h"
#include "Reader.h"


class BMessageRunner;
class VerifyWindow;


struct Request {
	int32			id;
	uint32			what;
		// B_FINGERPRINT_VERIFY or B_FINGERPRINT_ENROLL
	Reader*			reader;
	BMessenger		target;
	team_id			team;
	BString			appName;
	uint32			flags;

	// verify
	int32			attemptsLeft;
	bool			identifyKnown;
	status_t		identifyStatus;
	BString			identifyID;
	BMessageRunner*	timeout;
	VerifyWindow*	window;

	// enroll
	int32			finger;
	BString			name;
	BString			printID;
};


class FingerprintServer : public BServer, private BUSBRoster {
public:
								FingerprintServer();
	virtual						~FingerprintServer();

	virtual	void				ReadyToRun();
	virtual	void				MessageReceived(BMessage* message);
	virtual	void				Pulse();
	virtual	bool				QuitRequested();

private:
	// BUSBRoster
	virtual	status_t			DeviceAdded(BUSBDevice* device);
	virtual	void				DeviceRemoved(BUSBDevice* device);

			void				_AddReader(const char* path,
									const char* serial, uint16 vendor,
									uint16 product);
			void				_RemoveReader(const char* path);
			Reader*				_DefaultReader() const;

			void				_HandleGetStatus(BMessage* message);
			void				_HandleListPrints(BMessage* message);
			void				_HandleVerify(BMessage* message);
			void				_HandleEnroll(BMessage* message);
			void				_HandleCancel(BMessage* message);
			void				_HandleDelete(BMessage* message);
			void				_HandleErase(BMessage* message);
			void				_HandleRename(BMessage* message);
			void				_HandleWatching(BMessage* message);

			void				_HandleJobEvent(BMessage* message);
			void				_HandleJobDone(BMessage* message);

			Request*			_FindRequest(int32 id) const;
			void				_SendEvent(Request* request, BMessage& event);
			void				_Finish(Request* request, status_t status,
									const Print* print = NULL);
			void				_PromptStatus(Request* request,
									const char* text, int32 state);
			void				_NotifyWatchers();
			void				_Reply(BMessage* message, status_t status,
									BMessage* reply = NULL);
			void				_AppName(team_id team, BString& name) const;

private:
			bool				fStarting;
			BMessenger			fMessenger;
			std::vector<Reader*> fReaders;
			std::map<int32, Request*> fRequests;
			std::map<int32, BMessage*> fPendingReplies;
				// deletes and erases, answered when their job is done
			int32				fNextRequest;
			PrintGallery		fGallery;
			std::vector<BMessenger> fWatchers;
};


#endif	// FINGERPRINT_SERVER_H
