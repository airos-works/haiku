/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _CLOUD_STORAGE_H
#define _CLOUD_STORAGE_H


/*!	The protocol between cloud_storage_server, which keeps folders in sync
	with cloud storage accounts (it drives rclone), and its clients: the
	Cloud Storage preferences and anything else that wants to show or change
	what is syncing. Every request is a BMessage sent to the server's
	application messenger; every reply carries "error" (a status_t) and, when
	something failed, "message" (text for the user).

	docs/airos/CLOUD-STORAGE.md describes the whole thing.
*/


#include <SupportDefs.h>


static const char* const kCloudStorageServerSignature
	= "application/x-vnd.Haiku-cloud_storage_server";
static const char* const kCloudStoragePreferencesSignature
	= "application/x-vnd.Haiku-CloudStorage";

// The settings directory below B_USER_SETTINGS_DIRECTORY, and the folder
// below the home directory that accounts sync to unless the user picks
// another one: ~/Cloud Storage/<account name>.
static const char* const kCloudStorageSettingsDirectory = "CloudStorage";
static const char* const kCloudStorageFolderName = "Cloud Storage";


// Requests
enum {
	// The whole state: "settings" (a message), "account" (a message per
	// account), "engine", "engine_message", "engine_version" (rclone's) and
	// "serial" (of the newest activity entry), see below.
	kCloudGetState			= 'CSgs',
	// "target" (a messenger): it gets kCloudStateChanged with the state
	// whenever something changes, until it goes away or unsubscribes.
	kCloudSubscribe			= 'CSsu',
	kCloudUnsubscribe		= 'CSun',
	// "provider" (string), "name" (string), "folder" (path) and the
	// provider's fields as strings by their keys. The reply has "id"; the
	// sign-in then runs in the account ("signin" state fields below).
	kCloudAddAccount		= 'CSaa',
	// "id"; signs in again with the provider's fields given anew
	kCloudSignIn			= 'CSsi',
	// "id", "answer" (string): the answer to the account's "question"
	kCloudAnswer			= 'CSan',
	// "id": gives up a running sign-in (a new account goes away with it)
	kCloudCancelSignIn		= 'CSca',
	// "id"; the folder on this computer and its files stay
	kCloudRemoveAccount		= 'CSra',
	// "id" and any of "name", "folder", "mode" (int32), "paused" (bool)
	kCloudSetAccount		= 'CSsa',
	// "id", "excluded" (strings: folders of the account that do not sync,
	// "/Pictures/Raw"); ends the account's setup and starts its first sync
	kCloudSetFolders		= 'CSsf',
	// "id" (all accounts without it)
	kCloudSyncNow			= 'CSsn',
	// "id", "path" ("" is the top): the reply, which comes when the service
	// has answered, is a kCloudListFolders too, with "id", "path" and the
	// names of the folders in that folder of the account as "folder" strings
	kCloudListFolders		= 'CSlf',
	// any of the "settings" fields
	kCloudSetSettings		= 'CSss',
	// "id" (all accounts without it), "after" (int64, entries newer than
	// this serial): the reply has "entry" messages
	kCloudGetActivity		= 'CSga',
	// "id": lets the next sync delete more files than the safety limit
	kCloudAllowDeletes		= 'CSad',

	// Settings sync (docs/airos/SETTINGS-SYNC.md): the accounts and settings
	// of applications, the same on every computer that uses one account
	// for it. Any of: "enabled" (bool; to turn it on also "account" (an
	// account's id), "passphrase" and "prefer" (cloud_settings_prefer)),
	// "device_name", "item" (an item's id) with "item_enabled" (bool). The
	// reply to turning it on comes when the cloud has answered; a wrong
	// passphrase is B_PERMISSION_DENIED.
	kCloudSetSettingsSync	= 'CSys',
	// syncs the settings now
	kCloudSettingsSyncNow	= 'CSyn',
	// "item": quits the applications that keep settings that came from
	// another computer from being put in place, puts them in place and
	// starts the applications again
	kCloudSettingsSyncApply	= 'CSya',
	// "account": whether it has settings of other computers. The reply,
	// which comes when the cloud has answered, has "account" and "exists"
	// (bool).
	kCloudSettingsSyncProbe	= 'CSyp'
};

// Notifications to subscribers: the state, as kCloudGetState's reply. Once
// after a sign-in failed it also has "failed_id" and "failed_error" (a new
// account that could not sign in is gone by then).
enum {
	kCloudStateChanged		= 'CSsc'
};


// "settings" fields
//	"interval"		int32	minutes between checks of the cloud; 0: only by hand
//	"watch"			bool	sync soon after files in a folder change
//	"notify"		bool	notifications for problems and conflicts
//	"autostart"		bool	start syncing at login
//	"upload_limit"	int32	KiB/s, 0: no limit
//	"download_limit" int32	KiB/s, 0: no limit

// "engine" (int32): what the server has to work with
enum {
	kCloudEngineReady		= 0,
	kCloudEngineStarting	= 1,
	// rclone is not installed ("engine_message" says where it looked)
	kCloudEngineMissing		= 2,
	// rclone does not start or keeps dying ("engine_message")
	kCloudEngineFailed		= 3
};

// "settings_sync" (a message of the state)
//	"enabled"		bool
//	"account"		string	the account the settings are kept in
//	"state"			int32	cloud_settings_state
//	"error"			string
//	"last_sync"		int64	time_t
//	"device_id", "device_name"	string	this computer
//	"prefer"		int32	cloud_settings_prefer
//	"item"			messages, one per application:
//		"id", "name", "description", "signature" (strings), "enabled",
//		"seed" (bools: settings that only go to computers that have none),
//		"state" (int32, cloud_settings_item_state), "error", "last_sync"
//		(int64), "direction" (int32: 0, 1 uploaded, 2 downloaded), "source"
//		(string: the computer they came from), "waiting_for" (string: the
//		application that has to quit)
//	"device"		messages: "id", "name", "this" (bool)
//	"probed"		messages: "account", "exists" (bool)

enum cloud_settings_state {
	kCloudSettingsOff		= 0,
	kCloudSettingsIdle		= 1,
	kCloudSettingsWorking	= 2,
	kCloudSettingsError		= 3,
	kCloudSettingsStarting	= 4
};

enum cloud_settings_item_state {
	kCloudItemIdle			= 0,
	// settings from another computer wait for an application to quit
	kCloudItemWaiting		= 1,
	kCloudItemError			= 2,
	kCloudItemOff			= 3,
	kCloudItemSyncing		= 4,
	// the application is not installed (and has to be, to take them)
	kCloudItemNotInstalled	= 5
};

// What happens when settings sync is turned on and both this computer and
// the cloud have settings of an application.
enum cloud_settings_prefer {
	kCloudPreferCloud		= 0,
	kCloudPreferLocal		= 1
};

// "account" fields
//	"id"			string	never changes; the name of its rclone remote
//	"provider"		string	the provider's id (Providers.h)
//	"name"			string	the user's name for it
//	"folder"		string	the folder on this computer
//	"mode"			int32	cloud_sync_mode
//	"paused"		bool
//	"state"			int32	cloud_account_state
//	"error"			string	what went wrong, when something did
//	"last_sync"		int64	time_t of the last successful sync, 0: never
//	"first_sync"	bool	the next two-way sync merges the two sides
//	"empty_side"	int32	cloud_side, with kCloudStateNeedsConfirmation
//	"has_usage"		bool	"used" and "total" (int64, bytes) are known
//	"excluded"		strings	folders that do not sync
//	while syncing:
//	"bytes", "total_bytes" (int64), "files", "total_files" (int32),
//	"speed" (double, bytes/s), "current" (strings: files in transfer)
//	while signing in:
//	"new"			bool	the account's first sign-in
//	"auth_url"		string	the page the browser was sent to
//	"question"		message	what rclone asks: "name", "help", "default"
//							(strings), "password", "exclusive", "required",
//							"confirm" (bools: "confirm" is a yes or no
//							question, answered "true" or "false"), "choice"
//							and "choice_help" (strings), "error" (string:
//							what was wrong with the last answer)

enum cloud_sync_mode {
	// changes on either side go to the other
	kCloudSyncTwoWay		= 0,
	// new and changed files come from the cloud; nothing is uploaded or deleted
	kCloudSyncDownload		= 1,
	// new and changed files go to the cloud; nothing is downloaded or deleted
	kCloudSyncUpload		= 2
};

// The side of a two-way sync that has no files any more, while the other one
// still has them: nothing syncs until kCloudAllowDeletes says that this is
// meant, and the other side is then emptied as well.
enum cloud_side {
	kCloudSideNone			= 0,
	kCloudSideLocal			= 1,	// the folder on this computer
	kCloudSideCloud			= 2
};

enum cloud_account_state {
	// signing in: waiting for the browser or for an answer
	kCloudStateSigningIn	= 0,
	// signed in; waiting for the user to choose folders and start
	kCloudStateSetup		= 1,
	kCloudStateIdle			= 2,
	kCloudStateSyncing		= 3,
	kCloudStatePaused		= 4,
	// the last sync failed; the next one is tried as usual
	kCloudStateError		= 5,
	// the account does not let us in any more: sign in again
	kCloudStateNeedsSignIn	= 6,
	// a sync would delete more than the safety limit, or one side has lost
	// all its files ("empty_side"): kCloudAllowDeletes
	kCloudStateNeedsConfirmation = 7,
	// waiting its turn
	kCloudStateWaiting		= 8,
	// the folder on this computer is gone or cannot be used
	kCloudStateNoFolder		= 9
};

// "entry" fields (kCloudGetActivity)
//	"serial"	int64	ever growing
//	"when"		int64	time_t
//	"id"		string	the account
//	"kind"		int32	cloud_activity_kind
//	"path"		string	the file, relative to the account's folder
//	"text"		string	details (an error's text)

enum cloud_activity_kind {
	kCloudActivityDownloaded	= 0,
	kCloudActivityUploaded		= 1,
	kCloudActivityDeletedHere	= 2,
	kCloudActivityDeletedThere	= 3,
	kCloudActivityConflict		= 4,
	kCloudActivityError			= 5,
	kCloudActivitySynced		= 6
};


#endif	// _CLOUD_STORAGE_H
