/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef CLOUD_STORAGE_SERVER_H
#define CLOUD_STORAGE_SERVER_H


#include <Application.h>
#include <MessageRunner.h>
#include <Node.h>
#include <ObjectList.h>
#include <String.h>
#include <StringList.h>

#include <CloudStorage.h>

#include "Rclone.h"


class SettingsSync;


class JsonObject;
struct cloud_provider;


// What a sync job does in place of a sync, when one side of a two-way sync
// has lost all its files and the user has confirmed it (Account::clearing).
enum {
	kClearNothing		= 0,
	kClearFiles			= 1,	// deleting the other side's files
	kClearDirectories	= 2		// ... and the directories left empty
};

// The confirmation that the user has been told about (Account::told): one
// of these, or the cloud_side that lost its files.
enum {
	kAskedNothing		= -1,
	kAskedDeleteLimit	= 0
};


struct Account {
								Account();

	// kept in the settings
	BString						id;
	BString						provider;
	BString						name;
	BString						folder;
	node_ref					folderNode;		// what "folder" was set up as
	int32						mode;
	bool						paused;
	bool						setupDone;		// folders chosen, sync started
	bool						needsResync;	// the next two-way sync merges
	bool						emptyRecords;	// the last one left nothing
	bool						needsSignIn;
	time_t						lastSync;
	BStringList					excluded;

	// while running
	int32						state;
	BString						error;
	bool						hasUsage;
	int64						used;
	int64						total;
	bool						syncRequested;
	bool						allowDeletes;
	int32						emptySide;		// kCloudSide*: lost all files
	int32						clearing;		// kClear*: what the job does
	int32						told;			// the confirmation asked for:
												// a cloud_side, or less
	bool						retried;		// one repair per failure
	bool						dirty;			// files changed since the last sync
	bool						changedInSync;	// ... or during it: look again
	bigtime_t					lastChange;
	bigtime_t					lastAttempt;	// 0: none in this session
	bigtime_t					lastEnd;
	int32						failures;
	bool						watching;
	BString						watchedFolder;

	// the running sync
	int64						bytes;
	int64						totalBytes;
	int32						files;
	int32						totalFiles;
	double						speed;
	BStringList					current;

	// the running sign-in
	bool						isNew;
	BString						configState;
	BString						authURL;
	bool						browserOpened;
	bool						hasQuestion;
	BMessage					question;
};


enum job_kind {
	kJobSync,
	kJobAbout,
	kJobList,
	kJobConfig,
	// a look at the account's top folder: the sign-in works
	kJobVerify
};


struct Job {
	int64						id;
	job_kind					kind;
	BString						account;
	BMessage*					request;	// waits for the reply, or NULL
};


class CloudStorageServer : public BApplication {
public:
								CloudStorageServer();
	virtual						~CloudStorageServer();

	virtual	void				ReadyToRun();
	virtual	void				MessageReceived(BMessage* message);
	virtual	bool				QuitRequested();

private:
			// settings
			void				_LoadSettings();
			void				_SaveSettings();
			void				_LoadActivity();
			void				_SaveActivity();
			void				_ApplyLimits();

			// the engine
			void				_EnsureEngine();
	static	status_t			_StartEngineThread(void* data);
			void				_EngineStarted(BMessage* message);
			void				_EngineExited(BMessage* message);

			// accounts
			Account*			_FindAccount(const char* id) const;
			Account*			_AccountFor(BMessage* message,
									BMessage& reply) const;
			BString				_NewAccountID(const char* provider) const;
			status_t			_CheckFolder(const BString& folder,
									const Account* account,
									BString& _message) const;
			status_t			_PrepareFolder(Account* account,
									BString& _message);
			bool				_FolderIsUsable(Account* account);
			void				_RemoveAccount(Account* account,
									bool deleteRemote);
			void				_RemoveRecords(const char* id);
			bool				_RecordsAreEmpty(const char* id);
			int32				_WriteKnownFiles(const Account* account,
									int32 side, BString& _path);
			void				_Watch(Account* account);
			void				_Unwatch(Account* account);
			void				_PathChanged(BMessage* message);

			// requests
			void				_AddAccount(BMessage* message);
			void				_SignInAgain(BMessage* message);
			void				_Answer(BMessage* message);
			void				_CancelSignIn(BMessage* message);
			void				_SetAccount(BMessage* message);
			void				_SetFolders(BMessage* message);
			void				_ListFolders(BMessage* message);
			void				_SetSettings(BMessage* message);
			void				_GetActivity(BMessage* message);

			// sign-in
			status_t			_StartSignIn(Account* account,
									const BMessage& fields, BString& _error);
			void				_ContinueSignIn(Account* account,
									const char* answer);
			void				_ConfigFinished(Account* account, bool success,
									const BString& error,
									const BMessage& output);
			void				_SignedIn(Account* account);
			void				_ForgetOneTimeCode(Account* account);
			bool				_HasOneTimeCode(
									const cloud_provider* provider);
			void				_SignInFailed(Account* account,
									const BString& error);
			void				_PollBrowser(Account* account);

			// syncing
			void				_Tick();
			void				_PollJobs();
			void				_Schedule();
			bool				_IsDue(const Account* account,
									bigtime_t now) const;
			status_t			_StartSync(Account* account);
			status_t			_WriteFilters(const Account* account,
									BString& _path) const;
			void				_PollSync(Account* account, const Job* job);
			void				_SyncFinished(Account* account, const Job* job,
									bool success, const BString& error,
									const BMessage& output);
			void				_ReadTransfers(Account* account,
									const Job* job);
			void				_ReadBisyncOutput(Account* account,
									const BString& output);
			void				_RefreshUsage(Account* account);

			// jobs
			status_t			_StartJob(job_kind kind, const char* account,
									const char* method, JsonObject& params,
									BMessage* request, BString* _error = NULL);
			Job*				_FindJob(job_kind kind,
									const char* account) const;
			void				_StopJobs(const char* account);
			void				_JobFinished(Job* job, bool success,
									const BString& error,
									const BMessage& output);

			// telling the world
			void				_FillState(BMessage& state) const;
			void				_FillAccount(const Account* account,
									BMessage& message) const;
			void				_Changed();
			void				_Broadcast();
			void				_AddActivity(const Account* account,
									int32 kind, const char* path,
									const char* text = NULL);
			void				_Notify(const Account* account,
									const char* text, bool error);
			void				_ReplyError(BMessage* message, status_t error,
									const char* text) const;

			Rclone				fRclone;
			int32				fEngine;
			BString				fEngineMessage;
			bool				fEngineStarting;
			int32				fEngineExits;
			bigtime_t			fFirstExit;

			BObjectList<Account, true> fAccounts;
			BObjectList<Job, true>	fJobs;
			BObjectList<BMessenger, true> fSubscribers;
			BObjectList<BMessage, true> fActivity;
			int64				fSerial;
			int64				fSavedSerial;

			int32				fInterval;
			bool				fWatch;
			bool				fNotify;
			bool				fAutostart;
			int32				fUploadLimit;
			int32				fDownloadLimit;

			BMessageRunner*		fTicker;
			bool				fChanged;
			BStringList			fCleanup;
			bigtime_t			fCleanupTime;
			BString				fEventID;
			BString				fEventError;
			BPath				fSettingsPath;
			SettingsSync*		fSettingsSync;
			bool				fSettingsSyncLaunch;
};


#endif	// CLOUD_STORAGE_SERVER_H
