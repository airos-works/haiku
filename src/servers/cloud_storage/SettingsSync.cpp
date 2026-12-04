/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "SettingsSync.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <Application.h>
#include <Autolock.h>
#include <Catalog.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <Notification.h>
#include <Roster.h>

#include <CloudStorage.h>

#include "Json.h"
#include "Rclone.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "SettingsSync"


static const char* const kFolderName = ".airos-settings-sync";
static const char* const kCryptRemote = "airos-settings-sync";
static const char* const kCryptFs = "airos-settings-sync:";
static const uint32 kCheckWhat = 'SSck';
static const char* const kCheckMagic = "air/OS settings sync";

// How often the files of the items are looked at
static const bigtime_t kLocalInterval = 60000000;
// An application that exports its settings itself is not asked more often
// than this while it runs (Mail's database changes with every message).
static const bigtime_t kExportInterval = 10 * 60000000LL;
// Each computer says that it is there this often
static const time_t kDeviceInterval = 24 * 60 * 60;
// Old versions of the local settings kept before others replace them
static const int32 kBackups = 3;


struct SettingsSync::ItemState {
	ItemState()
		:
		enabled(true),
		localPresent(false),
		changedAt(0),
		lastExport(0),
		lastSync(0),
		direction(0),
		state(kCloudItemIdle),
		keysRefused(false)
	{
	}

	BString		id;
	bool		enabled;
	// the hash of the cloud's settings when this computer last had them,
	// and of the local ones after they were put in place
	BString		base;
	BString		baseLocal;
	// the local settings: when they were looked at, what they were
	BString		fingerprint;
	BString		localHash;
	bool		localPresent;
	time_t		changedAt;
	bigtime_t	lastExport;
	time_t		lastSync;
	int32		direction;
	BString		source;
	int32		state;
	BString		error;
	BString		waitingFor;
	// settings that came while the application ran
	BString		pendingHash;
	BString		pendingSource;
	// the settings here when they came: an application that writes its
	// settings as it quits writes these again, which is no change
	BString		pendingLocal;
	bool		keysRefused;
};


struct RemoteEntry {
	BString		name;
	BString		hash;
	BString		device;
	time_t		time;
};


static bool
parse_entry(const char* name, RemoteEntry& _entry)
{
	// <hash>_<device>_<time>.bundle
	BString string(name);
	if (!string.EndsWith(".bundle"))
		return false;
	string.Truncate(string.Length() - 7);
	int32 first = string.FindFirst('_');
	int32 last = string.FindLast('_');
	if (first <= 0 || last <= first)
		return false;
	_entry.name = name;
	string.CopyInto(_entry.hash, 0, first);
	string.CopyInto(_entry.device, first + 1, last - first - 1);
	_entry.time = strtoll(string.String() + last + 1, NULL, 10);
	return _entry.hash.Length() == 32;
}


static bool sDebug = getenv("SETTINGS_SYNC_DEBUG") != NULL;
#define TRACE(...) do { if (sDebug) { fprintf(stderr, "settings sync: " \
	__VA_ARGS__); fflush(stderr); } } while (false)


static BString
random_hex(int bytes)
{
	BString result;
	FILE* random = fopen("/dev/urandom", "rb");
	for (int i = 0; i < bytes; i++) {
		unsigned char byte = random != NULL ? fgetc(random) : rand();
		char text[3];
		snprintf(text, sizeof(text), "%02x", byte);
		result << text;
	}
	if (random != NULL)
		fclose(random);
	return result;
}


static BString
default_device_name()
{
	char name[256];
	if (gethostname(name, sizeof(name)) == 0 && name[0] != '\0'
		&& strcmp(name, "shredder") != 0 && strcmp(name, "localhost") != 0) {
		return name;
	}
	return B_TRANSLATE("air/OS computer");
}


static BString
short_text(const BString& error)
{
	BString text(error);
	text.Trim();
	int32 newline = text.FindFirst('\n');
	if (newline > 0)
		text.Truncate(newline);
	if (text.Length() > 300) {
		text.Truncate(300);
		text << B_UTF8_ELLIPSIS;
	}
	return text;
}


// #pragma mark - SettingsSync


SettingsSync::SettingsSync(const Rclone& rclone, const BPath& settings)
	:
	BHandler("settings sync"),
	fRclone(rclone),
	fSettingsPath(settings),
	fLock("settings sync"),
	fWorker(-1),
	fWake(-1),
	fQuitting(false),
	fCommands(4),
	fEngineReady(false),
	fInterval(15),
	fItems(8),
	fStates(8),
	fEnabled(false),
	fPrefer(kCloudPreferCloud),
	fState(kCloudSettingsOff),
	fLastSync(0),
	fDeviceWritten(0),
	fNextRemote(0),
	fRemoteFailures(0),
	fCloudHold(0),
	fAccountSignedOut(false),
	fNextLocal(0),
	fVerified(false),
	fPassAgain(false)
{
	fDirectory = settings;
	fDirectory.Append("settings-sync");
}


SettingsSync::~SettingsSync()
{
	Stop();
}


const char*
SettingsSync::FolderName()
{
	return kFolderName;
}


void
SettingsSync::Start()
{
	create_directory(fDirectory.Path(), 0700);
	chmod(fDirectory.Path(), 0700);
	{
		BAutolock _(fLock);
		LoadSyncItems(fItems);
		_LoadSettings();
	}
	be_roster->StartWatching(BMessenger(this), B_REQUEST_QUIT);

	fWake = create_sem(0, "settings sync wake");
	fWorker = spawn_thread(_WorkerEntry, "settings sync", B_LOW_PRIORITY,
		this);
	resume_thread(fWorker);
}


void
SettingsSync::Stop()
{
	if (fWorker < 0)
		return;
	be_roster->StopWatching(BMessenger(this));
	fQuitting = true;
	release_sem(fWake);
	status_t result;
	wait_for_thread(fWorker, &result);
	fWorker = -1;
	delete_sem(fWake);
	fWake = -1;
	BAutolock _(fLock);
	_SaveSettings();
}


void
SettingsSync::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case B_SOME_APP_QUIT:
		{
			// settings that waited for it can be put in place now; and what
			// it saved on quitting goes to the others
			const char* signature = message->GetString("be:signature", "");
			BAutolock _(fLock);
			for (int32 i = 0; i < fItems.CountItems(); i++) {
				const SyncItemDefinition* item = fItems.ItemAt(i);
				if (!item->running.HasString(signature))
					continue;
				BMessage* command = new BMessage('ssqt');
				command->AddString("item", item->id);
				fCommands.AddItem(command);
				release_sem(fWake);
			}
			break;
		}

		default:
			BHandler::MessageReceived(message);
	}
}


void
SettingsSync::SetEngineReady(bool ready)
{
	BAutolock _(fLock);
	bool wasReady = fEngineReady;
	fEngineReady = ready;
	if (ready && !wasReady && fWake >= 0) {
		fNextRemote = 0;
		release_sem(fWake);
	}
}


void
SettingsSync::SetAccounts(const BMessage& accounts)
{
	BAutolock _(fLock);
	fAccounts = accounts;
	if (!fEnabled)
		return;
	BMessage account;
	for (int32 i = 0; fAccounts.FindMessage("account", i, &account) == B_OK;
			i++) {
		if (fAccount != account.GetString("id", ""))
			continue;
		// Signed out, the account is left alone: each try would be a
		// sign-in that fails, and providers limit those. Signed in again,
		// the cloud gets a look at once.
		bool signedOut = account.GetBool("needs_sign_in", false);
		if (fAccountSignedOut && !signedOut) {
			fNextRemote = 0;
			fCloudHold = 0;
			fRemoteFailures = 0;
			if (fWake >= 0)
				release_sem(fWake);
		}
		fAccountSignedOut = signedOut;
		return;
	}
	// the account is gone, and settings sync with it
	BMessage* command = new BMessage('ssof');
	command->AddString("reason", B_TRANSLATE("The account that kept the "
		"settings was removed."));
	fCommands.AddItem(command);
	if (fWake >= 0)
		release_sem(fWake);
}


void
SettingsSync::SetInterval(int32 minutes)
{
	BAutolock _(fLock);
	fInterval = minutes;
}


bool
SettingsSync::IsEnabled() const
{
	BAutolock _(fLock);
	return fEnabled;
}


void
SettingsSync::HandleRequest(BMessage* message)
{
	BAutolock _(fLock);
	BMessage reply(message->what);
	switch (message->what) {
		case kCloudSetSettingsSync:
			// what needs no cloud is done at once
			_ConfigureLocal(message);
			if (!message->HasBool("enabled")) {
				reply.AddInt32("error", B_OK);
				message->SendReply(&reply);
				delete message;
				_Changed();
				// a sync soon for an item turned on, or the new name
				if (fNextRemote == 0)
					release_sem(fWake);
				return;
			}
			break;

		case kCloudSettingsSyncNow:
		case kCloudSettingsSyncApply:
			// the work follows when the worker is free
			reply.AddInt32("error", B_OK);
			message->SendReply(&reply);
			break;
	}
	// The worker answers the others: they need the cloud.
	fCommands.AddItem(message);
	release_sem(fWake);
}


void
SettingsSync::FillState(BMessage& state) const
{
	BAutolock _(fLock);
	BMessage sync;
	sync.AddBool("enabled", fEnabled);
	sync.AddString("account", fAccount);
	sync.AddInt32("state", fState);
	sync.AddString("error", fError);
	sync.AddInt64("last_sync", fLastSync);
	sync.AddString("device_id", fDeviceID);
	sync.AddString("device_name", fDeviceName);
	sync.AddInt32("prefer", fPrefer);
	for (int32 i = 0; i < fItems.CountItems(); i++) {
		const SyncItemDefinition* item = fItems.ItemAt(i);
		ItemState* itemState = _StateFor(item->id);
		BMessage message;
		message.AddString("id", item->id);
		message.AddString("name", item->name);
		message.AddString("description", item->description);
		message.AddString("signature", item->signature);
		message.AddBool("seed", item->policy == kSyncPolicySeed);
		bool enabled = itemState == NULL || itemState->enabled;
		message.AddBool("enabled", enabled);
		if (itemState != NULL) {
			message.AddInt32("state", enabled ? itemState->state
				: (int32)kCloudItemOff);
			message.AddString("error", itemState->error);
			message.AddInt64("last_sync", itemState->lastSync);
			message.AddInt32("direction", itemState->direction);
			message.AddString("source", itemState->source);
			message.AddString("waiting_for", itemState->waitingFor);
		} else {
			message.AddInt32("state", enabled ? (int32)kCloudItemIdle
				: (int32)kCloudItemOff);
		}
		sync.AddMessage("item", &message);
	}
	BMessage device;
	for (int32 i = 0; fDevices.FindMessage("device", i, &device) == B_OK;
			i++) {
		BMessage shown;
		shown.AddString("id", device.GetString("id", ""));
		shown.AddString("name", device.GetString("name", ""));
		shown.AddBool("this", fDeviceID == device.GetString("id", ""));
		sync.AddMessage("device", &shown);
	}
	BMessage probed;
	for (int32 i = 0; fProbed.FindMessage("probed", i, &probed) == B_OK; i++)
		sync.AddMessage("probed", &probed);
	state.AddMessage("settings_sync", &sync);
}


SettingsSync::ItemState*
SettingsSync::_StateFor(const char* id) const
{
	for (int32 i = 0; i < fStates.CountItems(); i++) {
		if (fStates.ItemAt(i)->id == id)
			return fStates.ItemAt(i);
	}
	return NULL;
}


void
SettingsSync::_Changed()
{
	be_app->PostMessage(kMsgSettingsSyncChanged);
}


// #pragma mark - settings


void
SettingsSync::_LoadSettings()
{
	BPath path(fDirectory);
	path.Append("settings");
	BFile file(path.Path(), B_READ_ONLY);
	BMessage settings;
	if (file.InitCheck() == B_OK)
		settings.Unflatten(&file);

	fEnabled = settings.GetBool("enabled", false);
	fAccount = settings.GetString("account", "");
	fDeviceID = settings.GetString("device_id", "");
	fDeviceName = settings.GetString("device_name", "");
	fPrefer = settings.GetInt32("prefer", kCloudPreferCloud);
	fLastSync = settings.GetInt64("last_sync", 0);
	fDeviceWritten = settings.GetInt64("device_written", 0);
	settings.FindMessage("devices", &fDevices);
	if (fDeviceID.IsEmpty())
		fDeviceID = random_hex(6);
	if (fDeviceName.IsEmpty())
		fDeviceName = default_device_name();
	fState = fEnabled ? kCloudSettingsIdle : kCloudSettingsOff;

	BMessage stored;
	for (int32 i = 0; settings.FindMessage("item", i, &stored) == B_OK; i++) {
		ItemState* state = new ItemState;
		state->id = stored.GetString("id", "");
		state->enabled = stored.GetBool("enabled", true);
		state->base = stored.GetString("base", "");
		state->baseLocal = stored.GetString("base_local", "");
		state->fingerprint = stored.GetString("fingerprint", "");
		state->localHash = stored.GetString("local_hash", "");
		state->localPresent = stored.GetBool("local_present", false);
		state->changedAt = stored.GetInt64("changed_at", 0);
		state->lastSync = stored.GetInt64("last_sync", 0);
		state->direction = stored.GetInt32("direction", 0);
		state->source = stored.GetString("source", "");
		state->pendingHash = stored.GetString("pending_hash", "");
		state->pendingSource = stored.GetString("pending_source", "");
		state->pendingLocal = stored.GetString("pending_local", "");
		if (state->id.IsEmpty())
			delete state;
		else
			fStates.AddItem(state);
	}
}


void
SettingsSync::_SaveSettings()
{
	BMessage settings('SSst');
	settings.AddBool("enabled", fEnabled);
	settings.AddString("account", fAccount);
	settings.AddString("device_id", fDeviceID);
	settings.AddString("device_name", fDeviceName);
	settings.AddInt32("prefer", fPrefer);
	settings.AddInt64("last_sync", fLastSync);
	settings.AddInt64("device_written", fDeviceWritten);
	settings.AddMessage("devices", &fDevices);
	for (int32 i = 0; i < fStates.CountItems(); i++) {
		const ItemState* state = fStates.ItemAt(i);
		BMessage stored;
		stored.AddString("id", state->id);
		stored.AddBool("enabled", state->enabled);
		stored.AddString("base", state->base);
		stored.AddString("base_local", state->baseLocal);
		stored.AddString("fingerprint", state->fingerprint);
		stored.AddString("local_hash", state->localHash);
		stored.AddBool("local_present", state->localPresent);
		stored.AddInt64("changed_at", state->changedAt);
		stored.AddInt64("last_sync", state->lastSync);
		stored.AddInt32("direction", state->direction);
		stored.AddString("source", state->source);
		stored.AddString("pending_hash", state->pendingHash);
		stored.AddString("pending_source", state->pendingSource);
		stored.AddString("pending_local", state->pendingLocal);
		settings.AddMessage("item", &stored);
	}

	BPath path(fDirectory);
	path.Append("settings.new");
	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() != B_OK || settings.Flatten(&file) != B_OK)
		return;
	file.Sync();
	file.Unset();
	chmod(path.Path(), 0600);
	BEntry entry(path.Path());
	entry.Rename("settings", true);
}


// #pragma mark - the worker


status_t
SettingsSync::_WorkerEntry(void* data)
{
	((SettingsSync*)data)->_Worker();
	return B_OK;
}


void
SettingsSync::_Worker()
{
	while (!fQuitting) {
		bigtime_t now = system_time();
		bigtime_t wake;
		{
			BAutolock _(fLock);
			wake = fNextLocal;
			if (fEnabled && fEngineReady && fNextRemote < wake)
				wake = fNextRemote;
		}
		bigtime_t timeout = wake > now ? wake - now : 0;
		TRACE("worker waits %" B_PRIdBIGTIME " ms\n", timeout / 1000);
		if (timeout > 0) {
			acquire_sem_etc(fWake, 1, B_RELATIVE_TIMEOUT, timeout);
			// all wake-ups at once
			int32 count;
			if (get_sem_count(fWake, &count) == B_OK && count > 0)
				acquire_sem_etc(fWake, count, B_RELATIVE_TIMEOUT, 0);
		}
		if (fQuitting)
			break;

		while (true) {
			BMessage* command;
			{
				BAutolock _(fLock);
				command = fCommands.RemoveItemAt(0);
			}
			if (command == NULL)
				break;
			TRACE("command %.4s\n", (const char*)&command->what);
			_Process(command);
			TRACE("command done\n");
			delete command;
			if (fQuitting)
				return;
		}

		bool enabled;
		bool ready;
		bool remoteDue;
		bool localDue;
		{
			BAutolock _(fLock);
			enabled = fEnabled;
			ready = fEngineReady;
			now = system_time();
			remoteDue = fNextRemote == 0 || now >= fNextRemote;
			localDue = now >= fNextLocal;
		}
		if (!enabled || !ready) {
			BAutolock _(fLock);
			fNextLocal = system_time() + kLocalInterval;
			continue;
		}
		if (remoteDue || localDue)
			_Pass(remoteDue, NULL);
	}
}


void
SettingsSync::_Process(BMessage* command)
{
	switch (command->what) {
		case kCloudSetSettingsSync:
			_Configure(command);
			break;

		case kCloudSettingsSyncProbe:
			_Probe(command);
			break;

		case kCloudSettingsSyncNow:
		{
			{
				BAutolock _(fLock);
				// asked for: the key store asks again, and running
				// applications export now
				for (int32 i = 0; i < fStates.CountItems(); i++) {
					fStates.ItemAt(i)->keysRefused = false;
					fStates.ItemAt(i)->lastExport = 0;
					// never a fingerprint: read again
					fStates.ItemAt(i)->fingerprint = "-";
				}
			}
			_Pass(true, NULL);
			break;
		}

		case kCloudSettingsSyncApply:
		{
			BString id = command->GetString("item", "");
			// a copy: _Pass() reads the definitions again
			SyncItemDefinition definition;
			const SyncItemDefinition* item = NULL;
			{
				BAutolock _(fLock);
				for (int32 i = 0; i < fItems.CountItems(); i++) {
					if (fItems.ItemAt(i)->id == id) {
						definition = *fItems.ItemAt(i);
						item = &definition;
					}
				}
			}
			if (item == NULL)
				break;

			// Quit what runs, wait for it, put the settings in place, and
			// start the application again.
			BStringList relaunch;
			for (int32 i = 0; i < item->running.CountStrings(); i++) {
				const char* signature = item->running.StringAt(i);
				if (!be_roster->IsRunning(signature))
					continue;
				BMessenger(signature).SendMessage(B_QUIT_REQUESTED);
				relaunch.Add(signature);
			}
			for (int32 wait = 0; wait < 100 && _IsRunning(*item); wait++)
				snooze(100000);
			// The user asked for the settings that came: what the
			// application wrote as it quit does not keep them out.
			fApplying = id;
			_Pass(true, id);
			fApplying = "";
			for (int32 i = 0; i < relaunch.CountStrings(); i++) {
				if (relaunch.StringAt(i) == item->signature)
					be_roster->Launch(item->signature.String());
			}
			break;
		}

		case 'ssqt':
		{
			// an application of an item quit
			BString id = command->GetString("item", "");
			bool pending;
			{
				BAutolock _(fLock);
				ItemState* state = _StateFor(id);
				pending = state != NULL && !state->pendingHash.IsEmpty();
				if (state != NULL)
					state->lastExport = 0;
			}
			if (pending || fEnabled)
				_Pass(pending, id);
			break;
		}

		case 'ssof':
			_TurnOff(command->GetString("reason", NULL));
			break;
	}
}


void
SettingsSync::_TurnOff(const char* reason)
{
	BMessage reply;
	JsonObject params;
	params.Add("name", kCryptRemote);
	_Call("config/delete", params.ToString(), reply, NULL);

	BAutolock _(fLock);
	fEnabled = false;
	fVerified = false;
	fAccount = "";
	fState = kCloudSettingsOff;
	fError = reason != NULL ? reason : "";
	fDevices.MakeEmpty();
	// What was in sync with that account says nothing about another one.
	for (int32 i = 0; i < fStates.CountItems(); i++) {
		ItemState* state = fStates.ItemAt(i);
		state->base = "";
		state->baseLocal = "";
		state->pendingHash = "";
		state->waitingFor = "";
		state->state = kCloudItemIdle;
		state->error = "";
	}
	BPath pending(fDirectory);
	pending.Append("pending");
	RemoveTree(pending.Path());
	_SaveSettings();
	_Changed();
}


/*!	What changes without the cloud: this computer's name, the items it
	syncs. Called with the lock held.
*/
void
SettingsSync::_ConfigureLocal(BMessage* command)
{
	const char* name;
	if (command->FindString("device_name", &name) == B_OK) {
		BString trimmed(name);
		trimmed.Trim();
		if (!trimmed.IsEmpty() && trimmed != fDeviceName) {
			fDeviceName = trimmed;
			// the others learn the new name with the next sync
			fDeviceWritten = 0;
			fNextRemote = 0;
		}
	}
	const char* id;
	bool itemEnabled;
	for (int32 i = 0; command->FindString("item", i, &id) == B_OK
			&& command->FindBool("item_enabled", i, &itemEnabled) == B_OK;
			i++) {
		ItemState* state = _StateFor(id);
		if (state == NULL) {
			state = new ItemState;
			state->id = id;
			fStates.AddItem(state);
		}
		if (state->enabled != itemEnabled) {
			state->enabled = itemEnabled;
			state->state = itemEnabled ? kCloudItemIdle : kCloudItemOff;
			if (itemEnabled) {
				// Turned on again: as on a new computer, so settings
				// removed here while it was synced come back.
				state->base = "";
				state->baseLocal = "";
			}
			fNextRemote = 0;
		}
	}
	_SaveSettings();
}


/*!	Turns settings sync on or off. */
void
SettingsSync::_Configure(BMessage* command)
{
	BMessage reply(command->what);
	bool enable;
	if (command->FindBool("enabled", &enable) != B_OK)
		return;
	if (!enable) {
		_TurnOff(NULL);
		reply.AddInt32("error", B_OK);
		command->SendReply(&reply);
		return;
	}

	BString account = command->GetString("account", "");
	BString passphrase = command->GetString("passphrase", "");
	int32 prefer = command->GetInt32("prefer", kCloudPreferCloud);
	bool known = false;
	bool ready;
	{
		BAutolock _(fLock);
		ready = fEngineReady;
		BMessage stored;
		for (int32 i = 0; fAccounts.FindMessage("account", i, &stored)
				== B_OK; i++) {
			known |= account == stored.GetString("id", "");
		}
	}
	BString error;
	status_t status = B_OK;
	if (!ready) {
		status = B_NOT_INITIALIZED;
		error = B_TRANSLATE("Cloud Storage is not ready yet.");
	} else if (!known) {
		status = B_BAD_VALUE;
		error = B_TRANSLATE("There is no such account.");
	} else if (passphrase.Length() < 8) {
		status = B_BAD_VALUE;
		error = B_TRANSLATE("The passphrase needs at least 8 characters.");
	}
	if (status != B_OK) {
		reply.AddInt32("error", status);
		reply.AddString("message", error);
		command->SendReply(&reply);
		return;
	}

	{
		BAutolock _(fLock);
		fState = kCloudSettingsStarting;
		fError = "";
		_Changed();
	}

	// What is there already: settings of other computers, made with a
	// passphrase that has to be this one.
	BString base(account);
	base << ":";
	BMessage list;
	bool exists = false;
	BString listError;
	status = _List(base.String(), kFolderName, false, list, &listError);
	if (status == B_OK)
		exists = JsonCountItems(list, "list") > 0;
	else if (listError.IFindFirst("not found") < 0
		&& listError.IFindFirst("doesn't exist") < 0
		&& listError.IFindFirst("not exist") < 0) {
		error = short_text(listError);
	} else
		status = B_OK;

	if (status == B_OK)
		status = _MakeCrypt(account, passphrase, error);

	if (status == B_OK && exists) {
		BMessage check;
		status = _Download("check", check, error);
		if (status != B_OK || check.what != kCheckWhat
			|| strcmp(check.GetString("magic", ""), kCheckMagic) != 0) {
			// With another passphrase the names do not decrypt, and rclone
			// sees no "check".
			status = B_PERMISSION_DENIED;
			error = B_TRANSLATE("This is not the passphrase the settings "
				"in this account were saved with. Use the one you chose on "
				"your other computer.");
		}
	} else if (status == B_OK) {
		BMessage check(kCheckWhat);
		check.AddString("magic", kCheckMagic);
		check.AddInt32("format", 1);
		check.AddInt64("created", (int64)time(NULL));
		status = _Upload(check, "check", error);
	}

	if (status != B_OK) {
		BMessage ignored;
		JsonObject params;
		params.Add("name", kCryptRemote);
		_Call("config/delete", params.ToString(), ignored, NULL);
		BAutolock _(fLock);
		fState = kCloudSettingsOff;
		fError = "";
		_Changed();
		reply.AddInt32("error", status);
		reply.AddString("message", error.IsEmpty()
			? BString(strerror(status)) : error);
		command->SendReply(&reply);
		return;
	}

	{
		BAutolock _(fLock);
		fEnabled = true;
		fVerified = true;
		fAccount = account;
		fPrefer = prefer;
		fState = kCloudSettingsIdle;
		fError = "";
		fDeviceWritten = 0;
		fNextRemote = 0;
		for (int32 i = 0; i < fStates.CountItems(); i++) {
			fStates.ItemAt(i)->base = "";
			fStates.ItemAt(i)->baseLocal = "";
		}
		_SaveSettings();
	}
	reply.AddInt32("error", B_OK);
	reply.AddBool("existed", exists);
	command->SendReply(&reply);
	_Changed();
	_Pass(true, NULL);
}


void
SettingsSync::_Probe(BMessage* command)
{
	BString account = command->GetString("account", "");
	BString base(account);
	base << ":";
	BMessage list;
	BString error;
	BMessage reply(command->what);
	status_t status = _List(base.String(), "", false, list, &error);
	bool exists = false;
	if (status == B_OK) {
		int32 count = JsonCountItems(list, "list");
		for (int32 i = 0; i < count; i++) {
			BMessage entry;
			if (JsonItemAt(list, "list", i, entry)
				&& JsonString(entry, "Name") == kFolderName) {
				exists = true;
			}
		}
		BAutolock _(fLock);
		BMessage probed;
		for (int32 i = 0; fProbed.FindMessage("probed", i, &probed) == B_OK;
				i++) {
			if (account == probed.GetString("account", "")) {
				fProbed.RemoveData("probed", i);
				break;
			}
		}
		probed.MakeEmpty();
		probed.AddString("account", account);
		probed.AddBool("exists", exists);
		fProbed.AddMessage("probed", &probed);
		_Changed();
	}
	reply.AddInt32("error", status);
	reply.AddString("account", account);
	reply.AddBool("exists", exists);
	if (status != B_OK)
		reply.AddString("message", short_text(error));
	command->SendReply(&reply);
}


/*!	A look at everything: the cloud (when \a remoteToo), and the settings
	of the items here. With \a onlyItem, only that item.
*/
void
SettingsSync::_Pass(bool remoteToo, const char* onlyItem)
{
	{
		BAutolock _(fLock);
		if (!fEnabled || !fEngineReady)
			return;
		// applications installed since bring their definitions
		LoadSyncItems(fItems);
		fNextLocal = system_time() + kLocalInterval;
		if (fAccountSignedOut) {
			BString error = B_TRANSLATE("Sign in to the account again in "
				"Cloud Storage.");
			if (fState != kCloudSettingsError || fError != error) {
				fState = kCloudSettingsError;
				fError = error;
				_Changed();
			}
			return;
		}
		// the cloud failed: changes here wait for the retry of the cloud
		if (!remoteToo && fCloudHold != 0 && system_time() < fCloudHold)
			return;
		fCloudHold = 0;
	}

	// Without the cloud, only an item whose settings changed here needs a
	// look at it.
	if (!remoteToo) {
		bool changed = false;
		for (int32 i = 0; i < fItems.CountItems() && !changed; i++) {
			const SyncItemDefinition* item = fItems.ItemAt(i);
			if (onlyItem != NULL && item->id != onlyItem)
				continue;
			ItemState* state;
			{
				BAutolock _(fLock);
				state = _StateFor(item->id);
			}
			if (state == NULL || state->localHash.IsEmpty()) {
				changed = true;
				continue;
			}
			if (!state->enabled || state->keysRefused)
				continue;
			if (!item->handler.IsEmpty()) {
				BMessage bundle;
				bool present;
				BString error;
				changed = BuildHandlerBundle(*item, bundle, present, error)
						== B_OK
					&& BundleHash(bundle) != state->localHash;
			} else if (SyncFingerprint(*item) != state->fingerprint) {
				// an application that exports its settings itself is asked
				// now and then while it runs, not at every change
				changed = !item->exporter || !_IsRunning(*item)
					|| system_time() - state->lastExport > kExportInterval;
			}
		}
		if (!changed)
			return;
	}

	{
		BAutolock _(fLock);
		fState = kCloudSettingsWorking;
		_Changed();
	}

	BString error;
	BMessage entries;
	status_t status = B_OK;
	if (!fVerified) {
		BMessage check;
		status = _Download("check", check, error);
		if (status == B_OK && (check.what != kCheckWhat
				|| strcmp(check.GetString("magic", ""), kCheckMagic) != 0)) {
			status = B_BAD_DATA;
		}
		if (status != B_OK) {
			BAutolock _(fLock);
			fState = kCloudSettingsError;
			fError = B_TRANSLATE("The settings in the cloud cannot be read "
				"with this passphrase (were they started again on another "
				"computer?), or the account cannot be reached.");
			if (!error.IsEmpty())
				fError << "\n" << short_text(error);
			fNextRemote = system_time() + _RetryDelay();
			_Changed();
			return;
		}
		fVerified = true;
	}

	_UpdateDevices();

	BMessage list;
	status = _List(kCryptFs, "items", true, list, &error);
	if (status != B_OK && error.IFindFirst("not found") < 0
		&& error.IFindFirst("not exist") < 0) {
		BAutolock _(fLock);
		fState = kCloudSettingsError;
		fError = short_text(error);
		fNextRemote = system_time() + _RetryDelay();
		_Changed();
		return;
	}
	int32 count = JsonCountItems(list, "list");
	for (int32 i = 0; i < count; i++) {
		BMessage entry;
		if (!JsonItemAt(list, "list", i, entry) || JsonBool(entry, "IsDir"))
			continue;
		// "items/mail/<hash>_<device>_<time>.bundle" (from the top, as
		// rclone gives it; "mail/..." if it ever gives it from "items")
		BString path = JsonString(entry, "Path");
		if (path.StartsWith("items/"))
			path.Remove(0, 6);
		int32 slash = path.FindFirst('/');
		if (slash <= 0)
			continue;
		BString itemID;
		path.CopyInto(itemID, 0, slash);
		RemoteEntry parsed;
		if (!parse_entry(path.String() + slash + 1, parsed))
			continue;
		BMessage message;
		message.AddString("item", itemID);
		message.AddString("name", parsed.name);
		message.AddString("hash", parsed.hash);
		message.AddString("device", parsed.device);
		message.AddInt64("time", parsed.time);
		entries.AddMessage("entry", &message);
	}

	for (int32 i = 0; i < fItems.CountItems() && !fQuitting; i++) {
		const SyncItemDefinition* item = fItems.ItemAt(i);
		if (onlyItem != NULL && item->id != onlyItem)
			continue;
		BMessage itemEntries;
		BMessage entry;
		for (int32 j = 0; entries.FindMessage("entry", j, &entry) == B_OK;
				j++) {
			if (item->id == entry.GetString("item", ""))
				itemEntries.AddMessage("entry", &entry);
		}
		_SyncItem(*item, itemEntries, true);
	}

	BAutolock _(fLock);
	bool failed = false;
	for (int32 i = 0; i < fStates.CountItems(); i++)
		failed |= fStates.ItemAt(i)->state == kCloudItemError;
	fState = kCloudSettingsIdle;
	fError = failed ? B_TRANSLATE("Some settings could not be synced.") : "";
	fLastSync = time(NULL);
	bigtime_t interval = fInterval > 0 ? fInterval * 60000000LL
		: 60 * 60000000LL;
	fNextRemote = system_time() + interval;
	if (fCloudHold != 0) {
		// an upload failed: tried again when the hold ends
		if (fCloudHold < fNextRemote)
			fNextRemote = fCloudHold;
		fPassAgain = false;
	} else
		fRemoteFailures = 0;
	if (fPassAgain) {
		// what an application merged goes out soon
		fPassAgain = false;
		fNextRemote = system_time() + 5000000;
	}
	_SaveSettings();
	_Changed();
}


void
SettingsSync::_SyncItem(const SyncItemDefinition& item,
	const BMessage& remoteEntries, bool remoteKnown)
{
	ItemState* state;
	{
		BAutolock _(fLock);
		state = _StateFor(item.id);
		if (state == NULL) {
			state = new ItemState;
			state->id = item.id;
			fStates.AddItem(state);
		}
		if (!state->enabled) {
			state->state = kCloudItemOff;
			return;
		}
		if (state->keysRefused)
			return;
	}

	BString error;
	entry_ref ref;
	if (item.exporter && be_roster->FindApp(item.signature.String(), &ref)
			!= B_OK) {
		BAutolock _(fLock);
		state->state = kCloudItemNotInstalled;
		state->error = "";
		return;
	}

	// the newest settings in the cloud; older ones are left-overs
	RemoteEntry remote;
	bool haveRemote = false;
	BStringList stale;
	BMessage entry;
	for (int32 i = 0; remoteEntries.FindMessage("entry", i, &entry) == B_OK;
			i++) {
		RemoteEntry candidate;
		candidate.name = entry.GetString("name", "");
		candidate.hash = entry.GetString("hash", "");
		candidate.device = entry.GetString("device", "");
		candidate.time = entry.GetInt64("time", 0);
		if (!haveRemote || candidate.time > remote.time
			|| (candidate.time == remote.time
				&& candidate.name > remote.name)) {
			if (haveRemote)
				stale.Add(remote.name);
			remote = candidate;
			haveRemote = true;
		} else
			stale.Add(candidate.name);
	}

	BMessage bundle;
	BString local;
	bool present;
	status_t status = _Snapshot(item, state, false, bundle, local, present,
		error);
	if (status != B_OK) {
		BAutolock _(fLock);
		if (status == B_NOT_ALLOWED || status == B_PERMISSION_DENIED) {
			state->keysRefused = true;
			error = B_TRANSLATE("Access to the key store was refused. "
				"\"Sync now\" asks again.");
		}
		state->state = kCloudItemError;
		state->error = short_text(error);
		return;
	}

	enum { kNothing, kUpload, kDownload } action = kNothing;
	bool unchanged = local == state->base || local == state->baseLocal;
	if (item.policy == kSyncPolicySeed) {
		if (!haveRemote)
			action = present ? kUpload : kNothing;
		else if (!present)
			action = local == remote.hash ? kNothing : kDownload;
		else if (remote.device == fDeviceID && local != remote.hash
			&& !unchanged) {
			// this computer's sign-in is the one the others get
			action = kUpload;
		}
	} else if (!present && item.handler.IsEmpty()
		&& !state->base.IsEmpty()) {
		// The application is not set up here any more (signed out, its
		// settings deleted): that is this computer's business, the others
		// keep theirs. It gets them again when they change.
		if (haveRemote && remote.hash != state->base && local != remote.hash)
			action = kDownload;
	} else if (!haveRemote) {
		if (present || !state->base.IsEmpty())
			action = kUpload;
	} else if (local == remote.hash) {
		action = kNothing;
	} else if (state->base.IsEmpty()) {
		// the first sync of this item on this computer
		if (!present)
			action = kDownload;
		else
			action = fPrefer == kCloudPreferLocal ? kUpload : kDownload;
	} else if (state->pendingHash == remote.hash
		&& (local == state->pendingLocal || fApplying == item.id)) {
		// they came while the application ran, and it has quit now
		action = kDownload;
	} else if (remote.hash == state->base) {
		action = unchanged ? kNothing : kUpload;
	} else if (unchanged) {
		action = kDownload;
	} else {
		// changed here and on another computer: the newer one wins (the
		// other one is kept as a backup when it is this computer's)
		action = state->changedAt > remote.time ? kUpload : kDownload;
	}

	TRACE("%s: action %d local %.8s base %.8s/%.8s remote %.8s pending %.8s/"
		"%.8s present %d\n", item.id.String(), (int)action, local.String(),
		state->base.String(), state->baseLocal.String(),
		haveRemote ? remote.hash.String() : "-", state->pendingHash.String(),
		state->pendingLocal.String(), present);

	if (action == kNothing) {
		BAutolock _(fLock);
		if (haveRemote && local == remote.hash) {
			state->base = remote.hash;
			state->baseLocal = local;
		}
		if (state->pendingHash.IsEmpty()
			|| (haveRemote && state->pendingHash != remote.hash)) {
			state->pendingHash = "";
			state->waitingFor = "";
			state->state = kCloudItemIdle;
			state->error = "";
		}
		return;
	}

	{
		BAutolock _(fLock);
		state->state = kCloudItemSyncing;
		_Changed();
	}

	if (action == kUpload) {
		if (bundle.IsEmpty()) {
			status = _Snapshot(item, state, true, bundle, local, present,
				error);
		}
		// named by when the settings changed, which is what decides
		// between two computers that both changed them; after what it
		// replaces in any case
		int64 changed;
		{
			BAutolock _(fLock);
			changed = state->changedAt != 0 ? state->changedAt : time(NULL);
		}
		if (haveRemote && changed <= remote.time)
			changed = remote.time + 1;
		BString name;
		name << "items/" << item.id << "/" << local << "_" << fDeviceID
			<< "_" << changed << ".bundle";
		bool uploaded = false;
		if (status == B_OK) {
			status = _Upload(bundle, name.String(), error);
			uploaded = status == B_OK;
		}
		BAutolock _(fLock);
		if (status != B_OK) {
			state->state = kCloudItemError;
			state->error = short_text(error);
			if (!uploaded && !error.IsEmpty() && fCloudHold == 0) {
				// The cloud did not take it: nothing goes to it again
				// before the next try of the whole pass, not every minute.
				fNextRemote = system_time() + _RetryDelay();
				fCloudHold = fNextRemote;
			}
			return;
		}
		// what is in the cloud from before goes
		if (haveRemote)
			stale.Add(remote.name);
		state->base = local;
		state->baseLocal = local;
		state->lastSync = time(NULL);
		state->direction = 1;
		state->source = fDeviceName;
		state->state = kCloudItemIdle;
		state->error = "";
		state->pendingHash = "";
		state->waitingFor = "";
		fLock.Unlock();
		for (int32 i = 0; i < stale.CountStrings(); i++) {
			BString path;
			path << "items/" << item.id << "/" << stale.StringAt(i);
			_Delete(path.String());
		}
		fLock.Lock();
		return;
	}

	// kDownload: the cloud's settings, unless they came already
	BPath pendingDirectory(fDirectory);
	pendingDirectory.Append("pending");
	create_directory(pendingDirectory.Path(), 0700);
	BPath pendingPath(pendingDirectory);
	pendingPath.Append(item.id);

	BString sourceName;
	{
		BAutolock _(fLock);
		BMessage device;
		for (int32 i = 0; fDevices.FindMessage("device", i, &device) == B_OK;
				i++) {
			if (remote.device == device.GetString("id", ""))
				sourceName = device.GetString("name", "");
		}
		if (sourceName.IsEmpty())
			sourceName = B_TRANSLATE("another computer");
	}

	BMessage incoming;
	if (state->pendingHash != remote.hash
		|| ReadBundle(pendingPath.Path(), incoming) != B_OK) {
		BString remotePath;
		remotePath << "items/" << item.id << "/" << remote.name;
		status = _Download(remotePath.String(), incoming, error);
		if (status == B_OK && BundleHash(incoming) != remote.hash) {
			status = B_BAD_DATA;
			error = B_TRANSLATE("The settings in the cloud are damaged.");
		}
		if (status != B_OK) {
			BAutolock _(fLock);
			state->state = kCloudItemError;
			state->error = short_text(error);
			return;
		}
	}

	BString runningName;
	bool running = _IsRunning(item, &runningName);
	TRACE("%s: running %d (%s)\n", item.id.String(), running,
		runningName.String());
	if (running) {
		WriteBundle(pendingPath.Path(), incoming);
		BAutolock _(fLock);
		if (state->pendingHash != remote.hash)
			state->pendingLocal = local;
		state->pendingHash = remote.hash;
		state->pendingSource = sourceName;
		state->waitingFor = runningName;
		state->state = kCloudItemWaiting;
		state->error = "";
		return;
	}

	if (present) {
		if (bundle.IsEmpty())
			_Snapshot(item, state, true, bundle, local, present, error);
		_Backup(item, bundle);
	}
	status = _Apply(item, state, incoming, error);
	unlink(pendingPath.Path());
	if (status != B_OK) {
		BAutolock _(fLock);
		state->pendingHash = "";
		state->waitingFor = "";
		state->state = kCloudItemError;
		state->error = short_text(error);
		return;
	}

	// what the settings look like here now that they are in place
	BMessage after;
	BString afterHash;
	bool afterPresent;
	state->fingerprint = "";
	state->lastExport = 0;
	_Snapshot(item, state, true, after, afterHash, afterPresent, error);

	BAutolock _(fLock);
	state->base = remote.hash;
	state->baseLocal = afterHash;
	if (item.exporter && afterHash != remote.hash) {
		// The application merged them with what it has here (an account
		// added here): the merge goes out with the next pass.
		state->baseLocal = "";
		fPassAgain = true;
	}
	state->lastSync = time(NULL);
	state->direction = 2;
	state->source = sourceName;
	state->state = kCloudItemIdle;
	state->error = "";
	state->pendingHash = "";
	state->waitingFor = "";

	BString text;
	text.SetToFormat(B_TRANSLATE("%s settings came from %s."),
		item.name.String(), sourceName.String());
	BNotification notification(B_INFORMATION_NOTIFICATION);
	notification.SetGroup(B_TRANSLATE("Cloud Storage"));
	notification.SetTitle(B_TRANSLATE("Settings sync"));
	notification.SetContent(text);
	BString messageID("settings-sync-");
	messageID << item.id;
	notification.SetMessageID(messageID);
	notification.SetOnClickApp(kCloudStoragePreferencesSignature);
	notification.Send();
	(void)remoteKnown;
}


// #pragma mark - local settings


/*!	The item's settings here: their hash, and whether the item is set up
	here at all. The bundle is made only when the files changed, or with
	\a force; otherwise it stays empty and the hash is the one from before.
*/
status_t
SettingsSync::_Snapshot(const SyncItemDefinition& item, ItemState* state,
	bool force, BMessage& _bundle, BString& _hash, bool& _present,
	BString& _error)
{
	_bundle.MakeEmpty();
	status_t status;
	if (!item.handler.IsEmpty()) {
		status = BuildHandlerBundle(item, _bundle, _present, _error);
		if (status != B_OK)
			return status;
	} else {
		BString fingerprint = SyncFingerprint(item);
		// A running application changes its files all along (Summit's
		// history): they are read again every few minutes, and as it quits.
		bool exportDue = system_time() - state->lastExport > kExportInterval
			|| !_IsRunning(item);
		if (!force && !state->localHash.IsEmpty()
			&& (fingerprint == state->fingerprint || !exportDue)) {
			_hash = state->localHash;
			_present = state->localPresent;
			return B_OK;
		}
		if (item.exporter && fingerprint.IsEmpty()) {
			// None of its files: the application is not used here, and is
			// not started for nothing.
			_present = false;
			status = B_OK;
		} else if (item.exporter) {
			BPath directory(fDirectory);
			directory.Append("exchange");
			create_directory(directory.Path(), 0700);
			directory.Append(item.id);
			RemoveTree(directory.Path());
			create_directory(directory.Path(), 0700);
			status = RunExporter(item, false, directory, 120000000, _error);
			if (status == B_OK)
				status = BuildDirectoryBundle(directory, _bundle, _error);
			RemoveTree(directory.Path());
			state->lastExport = system_time();
			_present = BundleFileCount(_bundle) > 0;
		} else {
			status = BuildFileBundle(item, _bundle, _present, _error);
			state->lastExport = system_time();
		}
		if (status != B_OK)
			return status;
		BAutolock _(fLock);
		state->fingerprint = fingerprint;
	}

	_hash = BundleHash(_bundle);
	time_t changed = 0;
	if (_hash != state->localHash) {
		// when the user (or the application) changed them, not when this
		// noticed: what decides between two computers that both changed
		changed = item.exporter || !item.handler.IsEmpty()
			? 0 : SyncNewestChange(item);
		if (changed == 0)
			changed = time(NULL);
	}
	BAutolock _(fLock);
	if (_hash != state->localHash)
		state->changedAt = changed;
	state->localHash = _hash;
	state->localPresent = _present;
	return B_OK;
}


status_t
SettingsSync::_Apply(const SyncItemDefinition& item, ItemState* state,
	const BMessage& bundle, BString& _error)
{
	if (!item.handler.IsEmpty())
		return ApplyHandlerBundle(item, bundle, _error);
	if (!item.exporter)
		return ApplyFileBundle(item, bundle, _error);

	BPath directory(fDirectory);
	directory.Append("exchange");
	create_directory(directory.Path(), 0700);
	directory.Append(item.id);
	status_t status = WriteDirectoryBundle(bundle, directory, _error);
	if (status == B_OK)
		status = RunExporter(item, true, directory, 120000000, _error);
	RemoveTree(directory.Path());
	(void)state;
	return status;
}


bool
SettingsSync::_IsRunning(const SyncItemDefinition& item, BString* _name) const
{
	for (int32 i = 0; i < item.running.CountStrings(); i++) {
		if (be_roster->IsRunning(item.running.StringAt(i))) {
			if (_name != NULL) {
				*_name = item.name;
				app_info info;
				if (be_roster->GetAppInfo(item.running.StringAt(i), &info)
						== B_OK) {
					*_name = info.ref.name;
				}
			}
			return true;
		}
	}
	return false;
}


/*!	Keeps the settings here before others replace them: the last few of
	each item, in settings-sync/backups/<item>/<time>.
*/
void
SettingsSync::_Backup(const SyncItemDefinition& item, const BMessage& bundle)
{
	BPath directory(fDirectory);
	directory.Append("backups");
	directory.Append(item.id);
	create_directory(directory.Path(), 0700);
	BPath path(directory);
	BString name;
	name << (int64)time(NULL);
	path.Append(name);
	WriteBundle(path.Path(), bundle);

	BStringList names;
	BDirectory dir(directory.Path());
	BEntry entry;
	while (dir.GetNextEntry(&entry) == B_OK) {
		char leaf[B_FILE_NAME_LENGTH];
		if (entry.GetName(leaf) == B_OK)
			names.Add(leaf);
	}
	names.Sort();
	for (int32 i = 0; i < names.CountStrings() - kBackups; i++) {
		BPath old(directory);
		old.Append(names.StringAt(i));
		unlink(old.Path());
	}
}


// #pragma mark - the cloud


status_t
SettingsSync::_Call(const char* method, const BString& json,
	BMessage& _reply, BString* _error, bigtime_t timeout)
{
	_reply.MakeEmpty();
	bigtime_t start = system_time();
	status_t status = fRclone.Call(method, json, _reply, timeout);
	TRACE("%s: %s in %" B_PRIdBIGTIME " ms\n", method, strerror(status),
		(system_time() - start) / 1000);
	if (status != B_OK && _error != NULL) {
		*_error = JsonString(_reply, "error");
		if (_error->IsEmpty())
			*_error = strerror(status);
	}
	return status;
}


/*!	A call that reaches the network, as an rclone job: it may take long, and
	rclone's own HTTP timeout should not be what ends it.
*/
status_t
SettingsSync::_CallJob(const char* method, JsonObject& params,
	BMessage& _output, BString* _error, bigtime_t timeout)
{
	params.Add("_async", true);
	BMessage reply;
	status_t status = _Call(method, params.ToString(), reply, _error);
	if (status != B_OK)
		return status;
	int64 job = JsonInt(reply, "jobid", -1);
	bigtime_t until = system_time() + timeout;
	while (system_time() < until && !fQuitting) {
		snooze(250000);
		JsonObject query;
		query.Add("jobid", job);
		BMessage jobStatus;
		status = _Call("job/status", query.ToString(), jobStatus, _error,
			10000000);
		if (status != B_OK)
			return status;
		if (!JsonBool(jobStatus, "finished"))
			continue;
		jobStatus.FindMessage("output", &_output);
		if (JsonBool(jobStatus, "success"))
			return B_OK;
		if (_error != NULL)
			*_error = JsonString(jobStatus, "error");
		return B_ERROR;
	}
	JsonObject stop;
	stop.Add("jobid", job);
	BMessage ignored;
	_Call("job/stop", stop.ToString(), ignored, NULL);
	if (_error != NULL)
		*_error = B_TRANSLATE("The cloud did not answer in time.");
	return B_TIMED_OUT;
}


/*!	The cloud could not be reached: tried again in 5 minutes, then waiting
	longer each time up to an hour, as a provider that limits requests
	(Proton answers 429 for an hour) only counts each try against it.
	Called with the lock held.
*/
bigtime_t
SettingsSync::_RetryDelay()
{
	if (fRemoteFailures < 4)
		fRemoteFailures++;
	static const bigtime_t kDelays[] = { 5, 15, 30, 60 };
	return kDelays[fRemoteFailures - 1] * 60000000LL;
}


status_t
SettingsSync::_List(const char* fs, const char* remote, bool recurse,
	BMessage& _list, BString* _error)
{
	JsonObject options;
	options.Add("recurse", recurse);
	options.Add("noModTime", true);
	options.Add("noMimeType", true);
	JsonObject params;
	params.Add("fs", fs);
	params.Add("remote", remote);
	params.AddObject("opt", options);
	return _CallJob("operations/list", params, _list, _error, 120000000);
}


status_t
SettingsSync::_MakeCrypt(const char* account, const char* passphrase,
	BString& _error)
{
	BMessage reply;
	JsonObject remove;
	remove.Add("name", kCryptRemote);
	_Call("config/delete", remove.ToString(), reply, NULL);

	BString remote(account);
	remote << ":" << kFolderName;
	JsonObject parameters;
	parameters.Add("remote", remote);
	parameters.Add("password", passphrase);
	parameters.Add("filename_encryption", "standard");
	parameters.Add("directory_name_encryption", "true");
	JsonObject options;
	options.Add("nonInteractive", true);
	options.Add("obscure", true);
	JsonObject params;
	params.Add("name", kCryptRemote);
	params.Add("type", "crypt");
	params.AddObject("parameters", parameters);
	params.AddObject("opt", options);
	status_t status = _Call("config/create", params.ToString(), reply,
		&_error);
	if (status == B_OK && !JsonString(reply, "State").IsEmpty()) {
		_error = B_TRANSLATE("rclone asked something about the encryption "
			"that this does not know the answer to.");
		return B_ERROR;
	}
	return status;
}


status_t
SettingsSync::_Upload(const BMessage& data, const char* remote,
	BString& _error)
{
	BPath directory(fDirectory);
	directory.Append("transfer");
	create_directory(directory.Path(), 0700);
	BString leaf;
	leaf << "up-" << find_thread(NULL);
	BPath path(directory);
	path.Append(leaf);
	status_t status = WriteBundle(path.Path(), data);
	if (status != B_OK) {
		_error = strerror(status);
		return status;
	}
	JsonObject params;
	params.Add("srcFs", directory.Path());
	params.Add("srcRemote", leaf);
	params.Add("dstFs", kCryptFs);
	params.Add("dstRemote", remote);
	BMessage output;
	status = _CallJob("operations/copyfile", params, output, &_error);
	unlink(path.Path());
	return status;
}


status_t
SettingsSync::_Download(const char* remote, BMessage& _data, BString& _error)
{
	BPath directory(fDirectory);
	directory.Append("transfer");
	create_directory(directory.Path(), 0700);
	BString leaf;
	leaf << "down-" << find_thread(NULL);
	BPath path(directory);
	path.Append(leaf);
	unlink(path.Path());

	JsonObject params;
	params.Add("srcFs", kCryptFs);
	params.Add("srcRemote", remote);
	params.Add("dstFs", directory.Path());
	params.Add("dstRemote", leaf);
	BMessage output;
	status_t status = _CallJob("operations/copyfile", params, output, &_error);
	if (status == B_OK) {
		BFile file(path.Path(), B_READ_ONLY);
		status = file.InitCheck();
		if (status == B_OK)
			status = _data.Unflatten(&file);
		if (status != B_OK)
			_error = B_TRANSLATE("What came from the cloud is not readable.");
	}
	unlink(path.Path());
	return status;
}


status_t
SettingsSync::_Delete(const char* remote)
{
	JsonObject params;
	params.Add("fs", kCryptFs);
	params.Add("remote", remote);
	BMessage output;
	return _CallJob("operations/deletefile", params, output, NULL);
}


/*!	This computer's name in the cloud, and the names of the others. */
void
SettingsSync::_UpdateDevices()
{
	bool write;
	BString name;
	{
		BAutolock _(fLock);
		write = time(NULL) - fDeviceWritten > kDeviceInterval;
		name = fDeviceName;
	}
	BString error;
	if (write) {
		BMessage device('SSdv');
		device.AddString("name", name);
		device.AddInt64("seen", (int64)time(NULL));
		BString remote("devices/");
		remote << fDeviceID;
		if (_Upload(device, remote.String(), error) == B_OK) {
			BAutolock _(fLock);
			fDeviceWritten = time(NULL);
		}
	}

	BMessage list;
	if (_List(kCryptFs, "devices", false, list, &error) != B_OK)
		return;
	BMessage devices;
	int32 count = JsonCountItems(list, "list");
	for (int32 i = 0; i < count; i++) {
		BMessage entry;
		if (!JsonItemAt(list, "list", i, entry) || JsonBool(entry, "IsDir"))
			continue;
		BString id = JsonString(entry, "Name");
		BString deviceName;
		if (id == fDeviceID)
			deviceName = name;
		else {
			// known from before
			BAutolock _(fLock);
			BMessage known;
			for (int32 j = 0; fDevices.FindMessage("device", j, &known)
					== B_OK; j++) {
				if (id == known.GetString("id", ""))
					deviceName = known.GetString("name", "");
			}
		}
		// names change rarely: read again once a day at most
		if (deviceName.IsEmpty() || write) {
			BMessage device;
			BString remote("devices/");
			remote << id;
			if (id != fDeviceID && _Download(remote.String(), device, error)
					== B_OK) {
				deviceName = device.GetString("name", "");
			}
		}
		if (deviceName.IsEmpty())
			continue;
		BMessage message;
		message.AddString("id", id);
		message.AddString("name", deviceName);
		devices.AddMessage("device", &message);
	}
	BAutolock _(fLock);
	fDevices = devices;
}
