/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef CLOUD_STORAGE_SETTINGS_SYNC_H
#define CLOUD_STORAGE_SETTINGS_SYNC_H


#include <Handler.h>
#include <Locker.h>
#include <Message.h>
#include <ObjectList.h>
#include <OS.h>
#include <Path.h>
#include <String.h>
#include <StringList.h>

#include "SyncItems.h"


class Rclone;


// What the server is told when the state changed (it broadcasts it).
static const uint32 kMsgSettingsSyncChanged = 'sscg';


/*!	Settings sync: the accounts and settings of applications, kept the same
	on all computers that use one cloud storage account for it. They are in
	the hidden folder ".airos-settings-sync" of that account, encrypted with
	a passphrase by rclone's crypt (the remote "airos-settings-sync"):

		check							what tells a right passphrase
		devices/<device id>				each computer's name
		items/<item>/<hash>_<device id>_<time>.bundle
										the newest settings of an item

	All of the work, which waits for the network and for applications, is
	done by a thread of its own; the server's thread only asks and reads the
	state. docs/airos/SETTINGS-SYNC.md describes it.
*/
class SettingsSync : public BHandler {
public:
								SettingsSync(const Rclone& rclone,
									const BPath& settings);
	virtual						~SettingsSync();

			void				Start();
			void				Stop();

	virtual	void				MessageReceived(BMessage* message);

			// From the server's thread
			void				SetEngineReady(bool ready);
			void				SetAccounts(const BMessage& accounts);
			void				SetInterval(int32 minutes);
			// Takes the request (DetachCurrentMessage()); the reply comes
			// from the worker.
			void				HandleRequest(BMessage* message);
			void				FillState(BMessage& state) const;
			bool				IsEnabled() const;
			// The folder of the account that the account's own syncs leave
			// alone.
	static	const char*			FolderName();

private:
	struct ItemState;

			void				_LoadSettings();
			void				_SaveSettings();
			ItemState*			_StateFor(const char* id) const;
			void				_Changed();

	static	status_t			_WorkerEntry(void* data);
			void				_Worker();
			void				_Process(BMessage* command);
			void				_ConfigureLocal(BMessage* command);
			void				_Configure(BMessage* command);
			void				_Probe(BMessage* command);
			void				_TurnOff(const char* reason);
			void				_Pass(bool remoteToo, const char* onlyItem);
			void				_SyncItem(const SyncItemDefinition& item,
									const BMessage& remoteEntries,
									bool remoteKnown);

			// local settings
			status_t			_Snapshot(const SyncItemDefinition& item,
									ItemState* state, bool force,
									BMessage& _bundle, BString& _hash,
									bool& _present, BString& _error);
			status_t			_Apply(const SyncItemDefinition& item,
									ItemState* state, const BMessage& bundle,
									BString& _error);
			bool				_IsRunning(const SyncItemDefinition& item,
									BString* _name = NULL) const;
			void				_Backup(const SyncItemDefinition& item,
									const BMessage& bundle);

			// the cloud
			status_t			_Call(const char* method, const BString& json,
									BMessage& _reply, BString* _error,
									bigtime_t timeout = 60000000);
			status_t			_CallJob(const char* method,
									class JsonObject& params,
									BMessage& _output, BString* _error,
									bigtime_t timeout = 600000000);
			bigtime_t			_RetryDelay();
			status_t			_List(const char* fs, const char* remote,
									bool recurse, BMessage& _list,
									BString* _error);
			status_t			_MakeCrypt(const char* account,
									const char* passphrase, BString& _error);
			status_t			_Upload(const BMessage& data,
									const char* remote, BString& _error);
			status_t			_Download(const char* remote,
									BMessage& _data, BString& _error);
			status_t			_Delete(const char* remote);
			void				_UpdateDevices();

			const Rclone&		fRclone;
			BPath				fSettingsPath;
			BPath				fDirectory;
			mutable BLocker		fLock;
			thread_id			fWorker;
			sem_id				fWake;
			bool				fQuitting;
			BObjectList<BMessage, true> fCommands;

			// shared with the server's thread, under fLock
			bool				fEngineReady;
			BMessage			fAccounts;
			int32				fInterval;
			SyncItemList		fItems;
			BObjectList<ItemState, true> fStates;

			bool				fEnabled;
			BString				fAccount;
			BString				fDeviceID;
			BString				fDeviceName;
			int32				fPrefer;
			int32				fState;
			BString				fError;
			time_t				fLastSync;
			BMessage			fDevices;
			BMessage			fProbed;
			bigtime_t			fDeviceWritten;

			// the worker's own
			bigtime_t			fNextRemote;
			// passes in a row that could not reach the cloud
			int32				fRemoteFailures;
			// until then, only a look at the cloud may go to it
			bigtime_t			fCloudHold;
			// the account wants a sign-in: the cloud is left alone
			bool				fAccountSignedOut;
			bigtime_t			fNextLocal;
			bool				fVerified;
			BString				fApplying;
			bool				fPassAgain;
};


#endif	// CLOUD_STORAGE_SETTINGS_SYNC_H
