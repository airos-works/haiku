/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "CloudStorageServer.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <Catalog.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <Notification.h>
#include <Path.h>
#include <PathMonitor.h>
#include <Roster.h>
#include <Url.h>
#include <Volume.h>

#include "Json.h"
#include "Providers.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "CloudStorageServer"


using BPrivate::BPathMonitor;


static const uint32 kMsgTick = 'tick';
static const uint32 kMsgEngineStarted = 'engs';
static const uint32 kMsgEngineExited = 'enge';

static const bigtime_t kTickInterval = 500000;
// Files that change settle this long before their folder syncs.
static const bigtime_t kSettleTime = 5000000;
// A sync's own writes are not the user's changes.
static const bigtime_t kQuietTime = 3000000;
// Nobody to work for: the server and its rclone go away.
static const bigtime_t kIdleTime = 60000000;
static const int32 kMaxActivity = 500;
static const int32 kMaxActivityPerSync = 200;

// What stays out of every sync: other systems' droppings, half-written
// office documents and rclone's own unfinished downloads.
static const char* const kAlwaysExcluded[] = {
	".DS_Store", "._*", "Thumbs.db", "desktop.ini", "~$*", ".~lock.*",
	"*.partial", NULL
};


static bool
contains_any(const BString& text, const char* const* needles)
{
	for (int i = 0; needles[i] != NULL; i++) {
		if (text.IFindFirst(needles[i]) >= 0)
			return true;
	}
	return false;
}


/*!	The account does not let rclone in any more: its token was revoked or
	ran out, or the password changed.
*/
static bool
is_sign_in_error(const BString& error)
{
	static const char* const kSigns[] = {
		"invalid_grant", "expired_access_token", "invalid_access_token",
		"config reconnect", "token expired", "token has been revoked",
		"unauthorized", "401 ", "please reauth", "sign in failed",
		"couldn't login", "failed to login", "authentication failed",
		"empty token found", "trust token", NULL
	};
	return contains_any(error, kSigns);
}


static bool
is_resync_error(const BString& error)
{
	static const char* const kSigns[] = {
		"must run --resync", "--resync to recover", "cannot find prior",
		"filters file has changed", "filters file md5", NULL
	};
	return contains_any(error, kSigns);
}


static bool
is_delete_limit_error(const BString& error)
{
	static const char* const kSigns[] = {
		"too many deletes", "max-delete", "all files were changed", NULL
	};
	return contains_any(error, kSigns);
}


static bool
is_lock_error(const BString& error)
{
	static const char* const kSigns[] = { "prior lock file found", NULL };
	return contains_any(error, kSigns);
}


/*!	rclone's errors are several messages joined with ": " and can run to
	many lines; the last line that says something is the one to show.
*/
static BString
short_error(const BString& error)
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


/*!	Why a sync failed. The job only says "bisync aborted"; what happened is
	in what bisync logged, which comes back as the job's output:
		... ERROR : Bisync critical error: couldn't list files: ...
		... ERROR : Safety abort: too many deletes (>50%, 15 of 19) on Path1 ...
*/
static BString
sync_error(const BString& error, const BString& output)
{
	BString best;
	int32 start = 0;
	while (start < output.Length()) {
		int32 end = output.FindFirst('\n', start);
		if (end < 0)
			end = output.Length();
		BString line;
		output.CopyInto(line, start, end - start);
		start = end + 1;

		int32 mark = line.FindFirst("ERROR : ");
		if (mark < 0)
			continue;
		line.Remove(0, mark + 8);
		line.Trim();
		if (line.StartsWith("Bisync aborted")
			|| line.StartsWith("There were errors while")) {
			continue;
		}
		if (line.StartsWith("Bisync critical error: ")) {
			line.Remove(0, 23);
			return short_error(line);
		}
		if (line.StartsWith("Safety abort: ")) {
			line.Remove(0, 14);
			int32 path = line.FindFirst(" on Path");
			if (path > 0)
				line.Truncate(path);
			return short_error(line);
		}
		if (best.IsEmpty())
			best = line;
	}
	return short_error(best.IsEmpty() ? error : best);
}


/*!	A folder as a filter rule: rclone's rules are globs. */
static BString
filter_escape(const char* path)
{
	BString result;
	for (const char* c = path; *c != '\0'; c++) {
		if (strchr("*?[]{}\\", *c) != NULL)
			result << '\\';
		result.Append(*c, 1);
	}
	return result;
}


/*!	Removes the entries of \a directory whose names contain \a part (or
	end with it, with \a atEnd). The names are collected first: a directory
	that changes while it is read skips entries.
*/
static void
remove_entries(const char* directory, const char* part, bool atEnd)
{
	BStringList names;
	BDirectory dir(directory);
	BEntry entry;
	while (dir.GetNextEntry(&entry) == B_OK) {
		char name[B_FILE_NAME_LENGTH];
		if (entry.GetName(name) != B_OK)
			continue;
		BString string(name);
		if (atEnd ? string.EndsWith(part) : string.FindFirst(part) >= 0)
			names.Add(string);
	}
	for (int32 i = 0; i < names.CountStrings(); i++) {
		BString path(directory);
		path << "/" << names.StringAt(i);
		unlink(path.String());
	}
}


static bool
is_inside(const BString& path, const BString& directory)
{
	if (path == directory)
		return true;
	BString prefix(directory);
	if (!prefix.EndsWith("/"))
		prefix << "/";
	return path.StartsWith(prefix);
}


// #pragma mark - Account


Account::Account()
	:
	mode(kCloudSyncTwoWay),
	paused(false),
	setupDone(false),
	needsResync(true),
	needsSignIn(false),
	lastSync(0),
	state(kCloudStateIdle),
	hasUsage(false),
	used(0),
	total(0),
	syncRequested(false),
	allowDeletes(false),
	retried(false),
	dirty(false),
	lastChange(0),
	lastAttempt(0),
	lastEnd(0),
	failures(0),
	watching(false),
	bytes(0),
	totalBytes(0),
	files(0),
	totalFiles(0),
	speed(0),
	isNew(false),
	browserOpened(false),
	hasQuestion(false)
{
	folderNode.device = -1;
	folderNode.node = -1;
}


// #pragma mark - CloudStorageServer


CloudStorageServer::CloudStorageServer()
	:
	BApplication(kCloudStorageServerSignature),
	fEngine(kCloudEngineStarting),
	fEngineStarting(false),
	fEngineExits(0),
	fFirstExit(0),
	fAccounts(4),
	fJobs(4),
	fSubscribers(2),
	fActivity(32),
	fSerial(0),
	fSavedSerial(0),
	fInterval(15),
	fWatch(true),
	fNotify(true),
	fAutostart(true),
	fUploadLimit(0),
	fDownloadLimit(0),
	fTicker(NULL),
	fChanged(false),
	fCleanupTime(0)
{
}


CloudStorageServer::~CloudStorageServer()
{
	delete fTicker;
}


void
CloudStorageServer::ReadyToRun()
{
	BPath settings;
	find_directory(B_USER_SETTINGS_DIRECTORY, &settings);
	settings.Append(kCloudStorageSettingsDirectory);
	create_directory(settings.Path(), 0700);
	chmod(settings.Path(), 0700);
	fSettingsPath = settings;

	BPath cache;
	find_directory(B_USER_CACHE_DIRECTORY, &cache);
	cache.Append(kCloudStorageSettingsDirectory);
	fRclone.SetTo(settings, cache);

	_LoadSettings();
	_LoadActivity();
	fSavedSerial = fSerial;

	BString binary;
	if (!Rclone::FindBinary(binary)) {
		fEngine = kCloudEngineMissing;
		fEngineMessage = B_TRANSLATE("rclone is not installed.");
	} else
		_EnsureEngine();

	BMessage tick(kMsgTick);
	fTicker = new BMessageRunner(be_app_messenger, &tick, kTickInterval);
}


bool
CloudStorageServer::QuitRequested()
{
	for (int32 i = 0; i < fAccounts.CountItems(); i++)
		_Unwatch(fAccounts.ItemAt(i));
	// Sign-ins that never finished leave nothing behind.
	for (int32 i = fAccounts.CountItems() - 1; i >= 0; i--) {
		Account* account = fAccounts.ItemAt(i);
		if (account->isNew && account->state == kCloudStateSigningIn)
			_RemoveAccount(account, true);
	}
	_SaveSettings();
	_SaveActivity();
	fRclone.Stop();
	// what the syncs of removed accounts wrote as they were stopped
	for (int32 i = 0; i < fCleanup.CountStrings(); i++) {
		if (_FindAccount(fCleanup.StringAt(i)) == NULL)
			_RemoveRecords(fCleanup.StringAt(i));
	}
	return true;
}


void
CloudStorageServer::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgTick:
			_Tick();
			break;

		case kMsgEngineStarted:
			_EngineStarted(message);
			break;

		case kMsgEngineExited:
			_EngineExited(message);
			break;

		case B_PATH_MONITOR:
			_PathChanged(message);
			break;

		case kCloudGetState:
		{
			if (fEngine == kCloudEngineMissing
				|| fEngine == kCloudEngineFailed) {
				// It may have been installed since.
				BString binary;
				if (Rclone::FindBinary(binary)) {
					fEngineExits = 0;
					_EnsureEngine();
				}
			}
			BMessage reply(kCloudStateChanged);
			_FillState(reply);
			reply.AddInt32("error", B_OK);
			message->SendReply(&reply);
			break;
		}

		case kCloudSubscribe:
		{
			BMessenger target;
			if (message->FindMessenger("target", &target) == B_OK) {
				bool known = false;
				for (int32 i = 0; i < fSubscribers.CountItems(); i++)
					known |= *fSubscribers.ItemAt(i) == target;
				if (!known)
					fSubscribers.AddItem(new BMessenger(target));
			}
			BMessage reply(kCloudStateChanged);
			_FillState(reply);
			reply.AddInt32("error", B_OK);
			message->SendReply(&reply);
			break;
		}

		case kCloudUnsubscribe:
		{
			BMessenger target;
			if (message->FindMessenger("target", &target) == B_OK) {
				for (int32 i = fSubscribers.CountItems() - 1; i >= 0; i--) {
					if (*fSubscribers.ItemAt(i) == target)
						fSubscribers.RemoveItemAt(i);
				}
			}
			break;
		}

		case kCloudAddAccount:
			_AddAccount(message);
			break;

		case kCloudSignIn:
			_SignInAgain(message);
			break;

		case kCloudAnswer:
			_Answer(message);
			break;

		case kCloudCancelSignIn:
			_CancelSignIn(message);
			break;

		case kCloudRemoveAccount:
		{
			BMessage reply;
			Account* account = _AccountFor(message, reply);
			if (account == NULL)
				break;
			_RemoveAccount(account, true);
			_SaveSettings();
			reply.AddInt32("error", B_OK);
			message->SendReply(&reply);
			_Changed();
			break;
		}

		case kCloudSetAccount:
			_SetAccount(message);
			break;

		case kCloudSetFolders:
			_SetFolders(message);
			break;

		case kCloudSyncNow:
		{
			const char* id = message->GetString("id", NULL);
			for (int32 i = 0; i < fAccounts.CountItems(); i++) {
				Account* account = fAccounts.ItemAt(i);
				if (id == NULL || account->id == id) {
					account->syncRequested = true;
					account->failures = 0;
				}
			}
			BMessage reply;
			reply.AddInt32("error", B_OK);
			message->SendReply(&reply);
			_Changed();
			break;
		}

		case kCloudAllowDeletes:
		{
			BMessage reply;
			Account* account = _AccountFor(message, reply);
			if (account == NULL)
				break;
			account->allowDeletes = true;
			account->syncRequested = true;
			if (account->state == kCloudStateNeedsConfirmation)
				account->state = kCloudStateIdle;
			reply.AddInt32("error", B_OK);
			message->SendReply(&reply);
			_Changed();
			break;
		}

		case kCloudListFolders:
			_ListFolders(message);
			break;

		case kCloudSetSettings:
			_SetSettings(message);
			break;

		case kCloudGetActivity:
			_GetActivity(message);
			break;

		default:
			BApplication::MessageReceived(message);
	}
}


// #pragma mark - settings


void
CloudStorageServer::_LoadSettings()
{
	BPath path(fSettingsPath);
	path.Append("settings");
	BFile file(path.Path(), B_READ_ONLY);
	BMessage settings;
	if (file.InitCheck() != B_OK || settings.Unflatten(&file) != B_OK)
		return;

	fInterval = settings.GetInt32("interval", fInterval);
	fWatch = settings.GetBool("watch", fWatch);
	fNotify = settings.GetBool("notify", fNotify);
	fAutostart = settings.GetBool("autostart", fAutostart);
	fUploadLimit = settings.GetInt32("upload_limit", 0);
	fDownloadLimit = settings.GetInt32("download_limit", 0);

	BMessage stored;
	for (int32 i = 0; settings.FindMessage("account", i, &stored) == B_OK;
			i++) {
		Account* account = new Account;
		account->id = stored.GetString("id", "");
		account->provider = stored.GetString("provider", "");
		account->name = stored.GetString("name", "");
		account->folder = stored.GetString("folder", "");
		account->folderNode.device = stored.GetInt32("device", -1);
		account->folderNode.node = stored.GetInt64("node", -1);
		account->mode = stored.GetInt32("mode", kCloudSyncTwoWay);
		account->paused = stored.GetBool("paused", false);
		account->setupDone = stored.GetBool("setup_done", false);
		account->needsResync = stored.GetBool("needs_resync", true);
		account->needsSignIn = stored.GetBool("needs_sign_in", false);
		account->lastSync = (time_t)stored.GetInt64("last_sync", 0);
		account->used = stored.GetInt64("used", 0);
		account->total = stored.GetInt64("total", 0);
		account->hasUsage = stored.GetBool("has_usage", false);
		const char* excluded;
		for (int32 j = 0; stored.FindString("excluded", j, &excluded) == B_OK;
				j++) {
			account->excluded.Add(excluded);
		}
		if (account->id.IsEmpty()
			|| FindCloudProvider(account->provider) == NULL) {
			delete account;
			continue;
		}
		if (account->needsSignIn)
			account->state = kCloudStateNeedsSignIn;
		else if (!account->setupDone)
			account->state = kCloudStateSetup;
		else if (account->paused)
			account->state = kCloudStatePaused;
		fAccounts.AddItem(account);
	}
}


void
CloudStorageServer::_SaveSettings()
{
	BMessage settings('CSst');
	settings.AddInt32("interval", fInterval);
	settings.AddBool("watch", fWatch);
	settings.AddBool("notify", fNotify);
	settings.AddBool("autostart", fAutostart);
	settings.AddInt32("upload_limit", fUploadLimit);
	settings.AddInt32("download_limit", fDownloadLimit);

	int32 kept = 0;
	for (int32 i = 0; i < fAccounts.CountItems(); i++) {
		const Account* account = fAccounts.ItemAt(i);
		// An account exists once its first sign-in is through.
		if (account->isNew && account->state == kCloudStateSigningIn)
			continue;
		BMessage stored;
		stored.AddString("id", account->id);
		stored.AddString("provider", account->provider);
		stored.AddString("name", account->name);
		stored.AddString("folder", account->folder);
		stored.AddInt32("device", account->folderNode.device);
		stored.AddInt64("node", account->folderNode.node);
		stored.AddInt32("mode", account->mode);
		stored.AddBool("paused", account->paused);
		stored.AddBool("setup_done", account->setupDone);
		stored.AddBool("needs_resync", account->needsResync);
		stored.AddBool("needs_sign_in", account->needsSignIn);
		stored.AddInt64("last_sync", account->lastSync);
		stored.AddBool("has_usage", account->hasUsage);
		stored.AddInt64("used", account->used);
		stored.AddInt64("total", account->total);
		for (int32 j = 0; j < account->excluded.CountStrings(); j++)
			stored.AddString("excluded", account->excluded.StringAt(j));
		settings.AddMessage("account", &stored);
		kept++;
	}
	// What the launch_daemon looks at (data/launch/user): the server starts
	// at login when there is something to sync and the user wants it to.
	settings.AddBool("launch", fAutostart && kept > 0);

	// Written beside and renamed: a crash leaves the old settings.
	BPath path(fSettingsPath);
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


/*!	What the syncs did is kept over restarts, in a file of its own: it
	changes with every sync, the settings rarely.
*/
void
CloudStorageServer::_LoadActivity()
{
	BPath path(fSettingsPath);
	path.Append("activity");
	BFile file(path.Path(), B_READ_ONLY);
	BMessage stored;
	if (file.InitCheck() != B_OK || stored.Unflatten(&file) != B_OK)
		return;
	BMessage entry;
	for (int32 i = 0; stored.FindMessage("entry", i, &entry) == B_OK; i++) {
		if (_FindAccount(entry.GetString("id", "")) == NULL)
			continue;
		fActivity.AddItem(new BMessage(entry));
		fSerial = max_c(fSerial, entry.GetInt64("serial", 0));
	}
}


void
CloudStorageServer::_SaveActivity()
{
	if (fSavedSerial == fSerial)
		return;
	BMessage stored('CSac');
	for (int32 i = 0; i < fActivity.CountItems(); i++)
		stored.AddMessage("entry", fActivity.ItemAt(i));
	BPath path(fSettingsPath);
	path.Append("activity");
	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() == B_OK && stored.Flatten(&file) == B_OK)
		fSavedSerial = fSerial;
	chmod(path.Path(), 0600);
}


void
CloudStorageServer::_ApplyLimits()
{
	if (fEngine != kCloudEngineReady)
		return;
	BString rate;
	if (fUploadLimit > 0)
		rate << fUploadLimit << "Ki";
	else
		rate << "off";
	rate << ":";
	if (fDownloadLimit > 0)
		rate << fDownloadLimit << "Ki";
	else
		rate << "off";
	JsonObject params;
	params.Add("rate", rate);
	BMessage reply;
	fRclone.Call("core/bwlimit", params.ToString(), reply);
}


// #pragma mark - the engine


void
CloudStorageServer::_EnsureEngine()
{
	if (fEngineStarting || fRclone.IsRunning())
		return;
	fEngineStarting = true;
	fEngine = kCloudEngineStarting;
	thread_id thread = spawn_thread(_StartEngineThread, "start rclone",
		B_NORMAL_PRIORITY, this);
	if (thread < 0) {
		fEngineStarting = false;
		fEngine = kCloudEngineFailed;
		fEngineMessage = strerror(thread);
		return;
	}
	resume_thread(thread);
}


status_t
CloudStorageServer::_StartEngineThread(void* data)
{
	CloudStorageServer* server = (CloudStorageServer*)data;
	BString error;
	status_t status = server->fRclone.Start(be_app_messenger,
		kMsgEngineExited, error);
	BMessage message(kMsgEngineStarted);
	message.AddInt32("error", status);
	message.AddString("message", error);
	be_app_messenger.SendMessage(&message);
	return B_OK;
}


void
CloudStorageServer::_EngineStarted(BMessage* message)
{
	fEngineStarting = false;
	status_t error = message->GetInt32("error", B_ERROR);
	if (error == B_OK) {
		fEngine = kCloudEngineReady;
		fEngineMessage = "";
		_ApplyLimits();
		for (int32 i = 0; i < fAccounts.CountItems(); i++) {
			Account* account = fAccounts.ItemAt(i);
			_Watch(account);
			if (account->setupDone && !account->needsSignIn)
				_RefreshUsage(account);
		}
	} else if (error == B_ENTRY_NOT_FOUND) {
		fEngine = kCloudEngineMissing;
		fEngineMessage = B_TRANSLATE("rclone is not installed.");
	} else {
		fEngine = kCloudEngineFailed;
		fEngineMessage.SetToFormat(B_TRANSLATE("rclone does not start: %s"),
			message->GetString("message", ""));
	}
	_Changed();
}


void
CloudStorageServer::_EngineExited(BMessage* message)
{
	// An exit the server asked for (Stop) or of a daemon before this one
	if (fRclone.IsRunning() || fEngine != kCloudEngineReady)
		return;

	// Whatever ran is gone with it.
	while (!fJobs.IsEmpty()) {
		Job* job = fJobs.RemoveItemAt(0);
		_JobFinished(job, false,
			B_TRANSLATE("rclone stopped unexpectedly."), BMessage());
		delete job;
	}

	bigtime_t now = system_time();
	if (fEngineExits == 0 || now - fFirstExit > 600000000LL) {
		fEngineExits = 0;
		fFirstExit = now;
	}
	if (++fEngineExits > 3) {
		fEngine = kCloudEngineFailed;
		fEngineMessage = B_TRANSLATE("rclone keeps stopping. Its log is in "
			"~/config/settings/CloudStorage/rclone.log.");
	} else
		_EnsureEngine();
	_Changed();
}


// #pragma mark - accounts


Account*
CloudStorageServer::_FindAccount(const char* id) const
{
	if (id == NULL)
		return NULL;
	for (int32 i = 0; i < fAccounts.CountItems(); i++) {
		if (fAccounts.ItemAt(i)->id == id)
			return fAccounts.ItemAt(i);
	}
	return NULL;
}


/*!	The account a request names; without one, the request is answered with
	an error here.
*/
Account*
CloudStorageServer::_AccountFor(BMessage* message, BMessage& reply) const
{
	Account* account = _FindAccount(message->GetString("id", NULL));
	if (account == NULL) {
		_ReplyError(message, B_ENTRY_NOT_FOUND,
			B_TRANSLATE("There is no such account."));
	}
	return account;
}


/*!	"dropbox", then "dropbox-2": the name of the account's rclone remote. */
BString
CloudStorageServer::_NewAccountID(const char* provider) const
{
	BString id(provider);
	for (int32 number = 2; _FindAccount(id) != NULL; number++)
		id.SetToFormat("%s-%" B_PRId32, provider, number);
	return id;
}


/*!	Whether an account may sync to \a folder. What is refused are folders
	whose contents are not the user's documents (the home folder itself, the
	settings, a volume's top) and folders that overlap another account's.
*/
status_t
CloudStorageServer::_CheckFolder(const BString& folder, const Account* account,
	BString& _message) const
{
	if (folder.IsEmpty() || folder[0] != '/') {
		_message = B_TRANSLATE("Choose a folder on this computer.");
		return B_BAD_VALUE;
	}
	BString path(folder);
	while (path.Length() > 1 && path.EndsWith("/"))
		path.Truncate(path.Length() - 1);

	BPath home;
	find_directory(B_USER_DIRECTORY, &home);
	BPath config;
	find_directory(B_USER_CONFIG_DIRECTORY, &config);
	BString cloud(home.Path());
	cloud << "/" << kCloudStorageFolderName;

	if (path == "/" || path == home.Path() || path == cloud
		|| is_inside(path, config.Path()) || is_inside(path, "/boot/system")
		|| is_inside(path, "/system") || is_inside(path, "/dev")) {
		_message = B_TRANSLATE("This folder cannot be synced. Choose a "
			"folder of its own for the account.");
		return B_NOT_ALLOWED;
	}
	BDirectory directory(path.String());
	if (directory.InitCheck() == B_OK && directory.IsRootDirectory()) {
		_message = B_TRANSLATE("A whole volume cannot be synced. Choose a "
			"folder on it.");
		return B_NOT_ALLOWED;
	}
	for (int32 i = 0; i < fAccounts.CountItems(); i++) {
		const Account* other = fAccounts.ItemAt(i);
		if (other == account || other->folder.IsEmpty())
			continue;
		if (is_inside(path, other->folder) || is_inside(other->folder, path)) {
			_message.SetToFormat(B_TRANSLATE("This folder overlaps the "
				"folder of the account \"%s\"."), other->name.String());
			return B_NOT_ALLOWED;
		}
	}
	return B_OK;
}


/*!	Creates the account's folder and remembers which node it is. Later
	syncs want that very node: a folder that is gone, or a different one
	that turned up under its name (the volume is not mounted, a backup was
	put back), must not be taken for "the user deleted everything".
*/
status_t
CloudStorageServer::_PrepareFolder(Account* account, BString& _message)
{
	status_t error = create_directory(account->folder.String(), 0755);
	BNode node(account->folder.String());
	if (error == B_OK)
		error = node.InitCheck();
	if (error == B_OK)
		error = node.GetNodeRef(&account->folderNode);
	if (error != B_OK) {
		_message.SetToFormat(B_TRANSLATE("The folder cannot be created: %s"),
			strerror(error));
	}
	return error;
}


bool
CloudStorageServer::_FolderIsUsable(Account* account)
{
	BNode node(account->folder.String());
	node_ref ref;
	if (node.InitCheck() != B_OK || !node.IsDirectory()
		|| node.GetNodeRef(&ref) != B_OK) {
		return false;
	}
	if (account->folderNode.node == -1) {
		// settings from before the node was kept
		account->folderNode = ref;
		return true;
	}
	return ref == account->folderNode;
}


void
CloudStorageServer::_RemoveAccount(Account* account, bool deleteRemote)
{
	_Unwatch(account);
	_StopJobs(account->id);
	if (deleteRemote && fEngine == kCloudEngineReady) {
		JsonObject params;
		params.Add("name", account->id);
		BMessage reply;
		fRclone.Call("config/delete", params.ToString(), reply);
	}

	// A sync that was just stopped still writes its records when it ends:
	// they are removed now and once more when it had time to.
	_RemoveRecords(account->id);
	if (!fCleanup.HasString(account->id))
		fCleanup.Add(account->id);
	fCleanupTime = system_time() + 10000000;

	BString id(account->id);
	for (int32 i = fActivity.CountItems() - 1; i >= 0; i--) {
		if (id == fActivity.ItemAt(i)->GetString("id", "")) {
			delete fActivity.RemoveItemAt(i);
			fSavedSerial = -1;
		}
	}
	_SaveActivity();

	fAccounts.RemoveItem(account);
}


/*!	The account's filter rules, and what bisync remembers of its pair of
	folders.
*/
void
CloudStorageServer::_RemoveRecords(const char* id)
{
	BString filters(fSettingsPath.Path());
	filters << "/filters-" << id << ".txt";
	unlink(filters.String());
	filters << ".md5";
	unlink(filters.String());
	BString marker("..");
	marker << id << "_";
	remove_entries(fRclone.WorkDirectory().String(), marker, false);
}


void
CloudStorageServer::_Watch(Account* account)
{
	bool wanted = fWatch && account->setupDone && !account->folder.IsEmpty()
		&& account->mode != kCloudSyncDownload;
	if (account->watching
		&& (!wanted || account->watchedFolder != account->folder)) {
		_Unwatch(account);
	}
	if (!wanted || account->watching)
		return;
	if (BPathMonitor::StartWatching(account->folder.String(),
			B_WATCH_NAME | B_WATCH_STAT | B_WATCH_DIRECTORY | B_WATCH_RECURSIVELY,
			be_app_messenger) == B_OK) {
		account->watching = true;
		account->watchedFolder = account->folder;
	}
}


void
CloudStorageServer::_Unwatch(Account* account)
{
	if (!account->watching)
		return;
	BPathMonitor::StopWatching(account->watchedFolder.String(),
		be_app_messenger);
	account->watching = false;
}


void
CloudStorageServer::_PathChanged(BMessage* message)
{
	const char* watched = message->GetString("watched_path", NULL);
	if (watched == NULL)
		return;
	// rclone's unfinished downloads come and go under this name.
	BString name(message->GetString("name", ""));
	BString path(message->GetString("path", ""));
	if (name.EndsWith(".partial") || path.EndsWith(".partial"))
		return;

	bigtime_t now = system_time();
	for (int32 i = 0; i < fAccounts.CountItems(); i++) {
		Account* account = fAccounts.ItemAt(i);
		if (!account->watching || account->watchedFolder != watched)
			continue;
		if (account->state == kCloudStateSyncing
			|| now - account->lastEnd < kQuietTime) {
			continue;
		}
		account->dirty = true;
		account->lastChange = now;
	}
}


// #pragma mark - requests


void
CloudStorageServer::_ReplyError(BMessage* message, status_t error,
	const char* text) const
{
	BMessage reply;
	reply.AddInt32("error", error);
	reply.AddString("message", text);
	message->SendReply(&reply);
}


void
CloudStorageServer::_AddAccount(BMessage* message)
{
	const cloud_provider* provider
		= FindCloudProvider(message->GetString("provider", NULL));
	if (provider == NULL) {
		_ReplyError(message, B_BAD_VALUE,
			B_TRANSLATE("There is no such service."));
		return;
	}
	if (fEngine != kCloudEngineReady) {
		_EnsureEngine();
		_ReplyError(message, B_NOT_INITIALIZED, fEngine == kCloudEngineMissing
			? B_TRANSLATE("rclone is not installed.")
			: B_TRANSLATE("Cloud Storage is still starting. Try again in a "
				"moment."));
		return;
	}
	// rclone's sign-in listens on one port: one browser sign-in at a time
	for (int32 i = 0; i < fAccounts.CountItems(); i++) {
		if (fAccounts.ItemAt(i)->state == kCloudStateSigningIn) {
			_ReplyError(message, B_BUSY, B_TRANSLATE("Another sign-in is "
				"under way. Finish or cancel it first."));
			return;
		}
	}

	Account* account = new Account;
	account->provider = provider->id;
	account->id = _NewAccountID(provider->id);
	account->name = message->GetString("name", provider->name);
	account->name.Trim();
	if (account->name.IsEmpty())
		account->name = provider->name;
	account->folder = message->GetString("folder", "");
	while (account->folder.Length() > 1 && account->folder.EndsWith("/"))
		account->folder.Truncate(account->folder.Length() - 1);
	account->isNew = true;

	BString text;
	status_t error = _CheckFolder(account->folder, NULL, text);
	if (error == B_OK)
		error = _StartSignIn(account, *message, text);
	if (error != B_OK) {
		delete account;
		_ReplyError(message, error, text);
		return;
	}
	fAccounts.AddItem(account);

	BMessage reply;
	reply.AddInt32("error", B_OK);
	reply.AddString("id", account->id);
	message->SendReply(&reply);
	_Changed();
}


void
CloudStorageServer::_SignInAgain(BMessage* message)
{
	BMessage reply;
	Account* account = _AccountFor(message, reply);
	if (account == NULL)
		return;
	if (fEngine != kCloudEngineReady) {
		_ReplyError(message, B_NOT_INITIALIZED,
			B_TRANSLATE("Cloud Storage is still starting. Try again in a "
				"moment."));
		return;
	}
	for (int32 i = 0; i < fAccounts.CountItems(); i++) {
		if (fAccounts.ItemAt(i)->state == kCloudStateSigningIn) {
			_ReplyError(message, B_BUSY, B_TRANSLATE("Another sign-in is "
				"under way. Finish or cancel it first."));
			return;
		}
	}
	_StopJobs(account->id);
	account->isNew = false;
	BString text;
	status_t error = _StartSignIn(account, *message, text);
	if (error != B_OK) {
		_ReplyError(message, error, text);
		return;
	}
	reply.AddInt32("error", B_OK);
	reply.AddString("id", account->id);
	message->SendReply(&reply);
	_Changed();
}


void
CloudStorageServer::_Answer(BMessage* message)
{
	BMessage reply;
	Account* account = _AccountFor(message, reply);
	if (account == NULL)
		return;
	if (account->state != kCloudStateSigningIn || !account->hasQuestion) {
		_ReplyError(message, B_BAD_VALUE,
			B_TRANSLATE("The account is not asking anything."));
		return;
	}
	_ContinueSignIn(account, message->GetString("answer", ""));
	reply.AddInt32("error", B_OK);
	message->SendReply(&reply);
	_Changed();
}


void
CloudStorageServer::_CancelSignIn(BMessage* message)
{
	BMessage reply;
	Account* account = _AccountFor(message, reply);
	if (account == NULL)
		return;
	if (account->state == kCloudStateSigningIn) {
		BMessage ignored;
		fRclone.Call("config/oauthstop", "{}", ignored);
		_StopJobs(account->id);
		if (account->isNew)
			_RemoveAccount(account, true);
		else {
			account->hasQuestion = false;
			account->authURL = "";
			account->state = account->needsSignIn
				? kCloudStateNeedsSignIn : kCloudStateIdle;
		}
	}
	reply.AddInt32("error", B_OK);
	message->SendReply(&reply);
	_Changed();
}


void
CloudStorageServer::_SetAccount(BMessage* message)
{
	BMessage reply;
	Account* account = _AccountFor(message, reply);
	if (account == NULL)
		return;

	const char* folder;
	if (message->FindString("folder", &folder) == B_OK
		&& account->folder != folder) {
		BString text;
		BString path(folder);
		while (path.Length() > 1 && path.EndsWith("/"))
			path.Truncate(path.Length() - 1);
		status_t error = _CheckFolder(path, account, text);
		if (error != B_OK) {
			_ReplyError(message, error, text);
			return;
		}
		// The files stay where they are; the new folder and the cloud are
		// merged by the next sync.
		_StopJobs(account->id);
		BString previous = account->folder;
		node_ref previousNode = account->folderNode;
		account->folder = path;
		error = _PrepareFolder(account, text);
		if (error != B_OK) {
			account->folder = previous;
			account->folderNode = previousNode;
			_ReplyError(message, error, text);
			return;
		}
		account->needsResync = true;
		account->syncRequested = account->setupDone;
		if (account->state == kCloudStateNoFolder
			|| account->state == kCloudStateSyncing
			|| account->state == kCloudStateError) {
			account->state = kCloudStateIdle;
			account->error = "";
		}
		_Watch(account);
	}

	const char* name;
	if (message->FindString("name", &name) == B_OK) {
		BString trimmed(name);
		trimmed.Trim();
		if (!trimmed.IsEmpty())
			account->name = trimmed;
	}

	int32 mode;
	if (message->FindInt32("mode", &mode) == B_OK && mode != account->mode
		&& mode >= kCloudSyncTwoWay && mode <= kCloudSyncUpload) {
		_StopJobs(account->id);
		if (account->state == kCloudStateSyncing)
			account->state = kCloudStateIdle;
		account->mode = mode;
		// Two-way starts from what both sides have now.
		account->needsResync = true;
		account->syncRequested = account->setupDone;
		_Watch(account);
	}

	bool paused;
	if (message->FindBool("paused", &paused) == B_OK
		&& paused != account->paused) {
		account->paused = paused;
		if (paused) {
			_StopJobs(account->id);
			if (account->state == kCloudStateSyncing
				|| account->state == kCloudStateIdle
				|| account->state == kCloudStateWaiting
				|| account->state == kCloudStateError) {
				account->state = kCloudStatePaused;
			}
		} else {
			if (account->state == kCloudStatePaused)
				account->state = kCloudStateIdle;
			account->syncRequested = true;
			account->failures = 0;
		}
	}

	_SaveSettings();
	reply.AddInt32("error", B_OK);
	message->SendReply(&reply);
	_Changed();
}


void
CloudStorageServer::_SetFolders(BMessage* message)
{
	BMessage reply;
	Account* account = _AccountFor(message, reply);
	if (account == NULL)
		return;
	if (account->state == kCloudStateSigningIn && account->isNew) {
		_ReplyError(message, B_NOT_ALLOWED,
			B_TRANSLATE("The account is not signed in yet."));
		return;
	}

	BStringList excluded;
	const char* path;
	for (int32 i = 0; message->FindString("excluded", i, &path) == B_OK; i++) {
		BString folder(path);
		while (folder.Length() > 1 && folder.EndsWith("/"))
			folder.Truncate(folder.Length() - 1);
		if (folder.Length() > 1 && folder[0] == '/' && !excluded.HasString(folder))
			excluded.Add(folder);
	}
	excluded.Sort();

	bool changed = !account->setupDone
		|| excluded.CountStrings() != account->excluded.CountStrings();
	for (int32 i = 0; !changed && i < excluded.CountStrings(); i++)
		changed = excluded.StringAt(i) != account->excluded.StringAt(i);

	if (changed) {
		if (!account->setupDone) {
			BString text;
			status_t error = _PrepareFolder(account, text);
			if (error != B_OK) {
				_ReplyError(message, error, text);
				return;
			}
		}
		_StopJobs(account->id);
		account->excluded = excluded;
		account->setupDone = true;
		// bisync wants a new start after its rules change.
		account->needsResync = true;
		account->syncRequested = true;
		if (account->state == kCloudStateSetup
			|| account->state == kCloudStateSyncing
			|| account->state == kCloudStateError) {
			account->state = account->paused
				? kCloudStatePaused : kCloudStateIdle;
		}
		_Watch(account);
		_SaveSettings();
	}

	reply.AddInt32("error", B_OK);
	message->SendReply(&reply);
	_Changed();
}


/*!	The answer to kCloudListFolders says what it answers: it goes to a
	view that may have asked for several folders.
*/
static void
reply_folders(BMessage* request, status_t error, const char* text,
	const BStringList* folders = NULL)
{
	BMessage reply(kCloudListFolders);
	reply.AddInt32("error", error);
	reply.AddString("id", request->GetString("id", ""));
	reply.AddString("path", request->GetString("path", ""));
	if (text != NULL && text[0] != '\0')
		reply.AddString("message", text);
	for (int32 i = 0; folders != NULL && i < folders->CountStrings(); i++)
		reply.AddString("folder", folders->StringAt(i));
	request->SendReply(&reply);
}


void
CloudStorageServer::_ListFolders(BMessage* message)
{
	Account* account = _FindAccount(message->GetString("id", NULL));
	if (account == NULL) {
		reply_folders(message, B_ENTRY_NOT_FOUND,
			B_TRANSLATE("There is no such account."));
		return;
	}
	if (fEngine != kCloudEngineReady) {
		reply_folders(message, B_NOT_INITIALIZED,
			B_TRANSLATE("Cloud Storage is still starting."));
		return;
	}
	BString remote(message->GetString("path", ""));
	while (remote.StartsWith("/"))
		remote.Remove(0, 1);

	JsonObject options;
	options.Add("dirsOnly", true);
	options.Add("noModTime", true);
	options.Add("noMimeType", true);
	JsonObject params;
	BString fs(account->id);
	fs << ":";
	params.Add("fs", fs);
	params.Add("remote", remote);
	params.AddObject("opt", options);

	// The answer goes out when the listing is in.
	BMessage* request = DetachCurrentMessage();
	BString error;
	if (_StartJob(kJobList, account->id, "operations/list", params, request,
			&error) != B_OK) {
		reply_folders(request, B_ERROR, short_error(error));
		delete request;
	}
}


void
CloudStorageServer::_SetSettings(BMessage* message)
{
	int32 interval;
	if (message->FindInt32("interval", &interval) == B_OK && interval >= 0)
		fInterval = interval;
	bool flag;
	if (message->FindBool("watch", &flag) == B_OK && flag != fWatch) {
		fWatch = flag;
		for (int32 i = 0; i < fAccounts.CountItems(); i++) {
			Account* account = fAccounts.ItemAt(i);
			account->dirty = false;
			_Watch(account);
		}
	}
	if (message->FindBool("notify", &flag) == B_OK)
		fNotify = flag;
	if (message->FindBool("autostart", &flag) == B_OK)
		fAutostart = flag;
	int32 limit;
	bool limits = false;
	if (message->FindInt32("upload_limit", &limit) == B_OK && limit >= 0) {
		fUploadLimit = limit;
		limits = true;
	}
	if (message->FindInt32("download_limit", &limit) == B_OK && limit >= 0) {
		fDownloadLimit = limit;
		limits = true;
	}
	if (limits)
		_ApplyLimits();
	_SaveSettings();

	BMessage reply;
	reply.AddInt32("error", B_OK);
	message->SendReply(&reply);
	_Changed();
}


void
CloudStorageServer::_GetActivity(BMessage* message)
{
	const char* id = message->GetString("id", NULL);
	int64 after = message->GetInt64("after", 0);
	BMessage reply;
	reply.AddInt32("error", B_OK);
	for (int32 i = 0; i < fActivity.CountItems(); i++) {
		const BMessage* entry = fActivity.ItemAt(i);
		if (entry->GetInt64("serial", 0) <= after)
			continue;
		if (id != NULL && strcmp(entry->GetString("id", ""), id) != 0)
			continue;
		reply.AddMessage("entry", entry);
	}
	reply.AddInt64("serial", fSerial);
	message->SendReply(&reply);
}


// #pragma mark - sign-in


/*!	Makes the account's rclone remote (or signs it in again) with the
	fields of \a fields that its provider knows. rclone's configuration runs
	as a job and comes back with questions, see _ConfigFinished().
*/
status_t
CloudStorageServer::_StartSignIn(Account* account, const BMessage& fields,
	BString& _error)
{
	const cloud_provider* provider = FindCloudProvider(account->provider);
	if (provider == NULL)
		return B_BAD_VALUE;

	JsonObject parameters;
	for (const char* const* option = provider->options;
			option != NULL && option[0] != NULL; option += 2) {
		parameters.Add(option[0], option[1]);
	}
	for (const cloud_provider_field* field = provider->fields;
			field != NULL && field->key != NULL; field++) {
		BString value(fields.GetString(field->key, ""));
		if (field->kind != kCloudFieldPassword)
			value.Trim();
		if (value.IsEmpty()) {
			if (field->required) {
				_error = B_TRANSLATE("Fill in every field that is not "
					"optional.");
				return B_BAD_VALUE;
			}
			continue;
		}
		parameters.Add(field->key, value);
	}
	// The server opens the browser itself (_PollBrowser).
	if (provider->browser)
		parameters.Add("config_auth_no_browser", "true");

	JsonObject options;
	options.Add("nonInteractive", true);
	options.Add("obscure", true);

	JsonObject params;
	params.Add("name", account->id);
	if (account->isNew)
		params.Add("type", provider->backend);
	params.AddObject("parameters", parameters);
	params.AddObject("opt", options);

	status_t error = _StartJob(kJobConfig, account->id,
		account->isNew ? "config/create" : "config/update", params, NULL,
		&_error);
	if (error != B_OK) {
		_error = short_error(_error);
		return error;
	}
	account->state = kCloudStateSigningIn;
	account->error = "";
	account->configState = "";
	account->authURL = "";
	account->browserOpened = false;
	account->hasQuestion = false;
	return B_OK;
}


void
CloudStorageServer::_ContinueSignIn(Account* account, const char* answer)
{
	JsonObject options;
	options.Add("nonInteractive", true);
	options.Add("obscure", true);
	options.Add("continue", true);
	options.Add("state", account->configState);
	options.Add("result", answer);

	// rclone forgets "config_" parameters from one step to the next: the
	// step that would open the browser must be told again not to.
	JsonObject parameters;
	const cloud_provider* provider = FindCloudProvider(account->provider);
	if (provider != NULL && provider->browser)
		parameters.Add("config_auth_no_browser", "true");
	JsonObject params;
	params.Add("name", account->id);
	params.AddObject("parameters", parameters);
	params.AddObject("opt", options);

	account->hasQuestion = false;
	account->question.MakeEmpty();
	BString error;
	if (_StartJob(kJobConfig, account->id, "config/update", params, NULL,
			&error) != B_OK) {
		_SignInFailed(account, error);
	}
}


/*!	A step of rclone's configuration is through. It either is done (no
	state), or asks something: questions with an obvious answer are answered
	here, the others go to the user.
*/
void
CloudStorageServer::_ConfigFinished(Account* account, bool success,
	const BString& error, const BMessage& output)
{
	if (!success) {
		_SignInFailed(account, error);
		return;
	}

	BString state = JsonString(output, "State");
	BMessage option;
	bool hasOption = output.FindMessage("Option", &option) == B_OK;
	if (state.IsEmpty() || !hasOption) {
		// The configuration is complete. A browser sign-in has proven
		// itself by then; a password is only known to be right when the
		// service lets rclone look at the account.
		const cloud_provider* provider = FindCloudProvider(account->provider);
		account->hasQuestion = false;
		account->authURL = "";
		if (provider != NULL && !provider->browser) {
			JsonObject options;
			options.Add("dirsOnly", true);
			options.Add("noModTime", true);
			JsonObject params;
			BString fs(account->id);
			fs << ":";
			params.Add("fs", fs);
			params.Add("remote", "");
			params.AddObject("opt", options);
			// what rclone keeps of an earlier try is no use
			BMessage ignored;
			fRclone.Call("fscache/clear", "{}", ignored);
			BString text;
			if (_StartJob(kJobVerify, account->id, "operations/list", params,
					NULL, &text) != B_OK) {
				_SignInFailed(account, text);
			}
			return;
		}
		_SignedIn(account);
		return;
	}

	account->configState = state;
	BString name = JsonString(option, "Name");
	BString type = JsonString(option, "Type");
	bool exclusive = JsonBool(option, "Exclusive");
	BString fallback = JsonString(option, "DefaultStr");
	if (fallback.IsEmpty()) {
		bool flag;
		if (option.FindBool("Default", &flag) == B_OK)
			fallback = flag ? "true" : "false";
		else
			fallback = JsonString(option, "Default");
	}
	BString problem = JsonString(output, "Error");

	// The browser is on this computer.
	if (name == "config_is_local" || name == "config_refresh_token") {
		_ContinueSignIn(account, "true");
		return;
	}
	if (problem.IsEmpty()) {
		// OneDrive: the personal or business drive of the account
		if (name == "config_type" && account->provider == "onedrive") {
			_ContinueSignIn(account, "onedrive");
			return;
		}
		if (name == "config_drive_ok" && fallback == "true") {
			_ContinueSignIn(account, "true");
			return;
		}
		// A choice of one is none.
		BMessage only;
		if (exclusive && JsonCountItems(option, "Examples") == 1
			&& JsonItemAt(option, "Examples", 0, only)) {
			_ContinueSignIn(account, JsonString(only, "Value"));
			return;
		}
	}

	account->question.MakeEmpty();
	account->question.AddString("name", name);
	account->question.AddString("help", JsonString(option, "Help"));
	account->question.AddString("default", fallback);
	account->question.AddBool("password", JsonBool(option, "IsPassword"));
	account->question.AddBool("exclusive", exclusive);
	account->question.AddBool("required", JsonBool(option, "Required"));
	account->question.AddBool("confirm", type == "bool");
	if (!problem.IsEmpty())
		account->question.AddString("error", problem);
	int32 count = JsonCountItems(option, "Examples");
	for (int32 i = 0; i < count; i++) {
		BMessage example;
		if (!JsonItemAt(option, "Examples", i, example))
			continue;
		account->question.AddString("choice", JsonString(example, "Value"));
		account->question.AddString("choice_help",
			JsonString(example, "Help"));
	}
	account->hasQuestion = true;
}


void
CloudStorageServer::_SignedIn(Account* account)
{
	account->hasQuestion = false;
	account->authURL = "";
	account->needsSignIn = false;
	account->error = "";
	account->failures = 0;
	if (account->isNew) {
		account->isNew = false;
		account->state = kCloudStateSetup;
	} else {
		// what rclone keeps of the old session is no use any more
		BMessage ignored;
		fRclone.Call("fscache/clear", "{}", ignored);
		account->state = !account->setupDone ? kCloudStateSetup
			: account->paused ? kCloudStatePaused : kCloudStateIdle;
		account->syncRequested = account->setupDone;
	}
	_SaveSettings();
	_RefreshUsage(account);
}


void
CloudStorageServer::_SignInFailed(Account* account, const BString& error)
{
	BMessage ignored;
	fRclone.Call("config/oauthstop", "{}", ignored);
	account->hasQuestion = false;
	account->authURL = "";
	// one-time news for whoever is showing the sign-in
	fEventID = account->id;
	fEventError = short_error(error);
	if (account->isNew) {
		_RemoveAccount(account, true);
		return;
	}
	account->state = account->needsSignIn
		? kCloudStateNeedsSignIn : kCloudStateIdle;
	if (account->needsSignIn)
		account->error = fEventError;
}


/*!	While a browser sign-in runs, rclone serves a page on 127.0.0.1 that
	leads to the provider's; the browser is sent there once.
*/
void
CloudStorageServer::_PollBrowser(Account* account)
{
	BMessage reply;
	if (fRclone.Call("config/oauthstatus", "{}", reply, 3000000) != B_OK)
		return;
	BString address = JsonString(reply, "authUrl");
	if (address.IsEmpty() || JsonString(reply, "status") != "running")
		return;
	if (account->authURL != address) {
		account->authURL = address;
		account->browserOpened = false;
		_Changed();
	}
	if (!account->browserOpened) {
		account->browserOpened = true;
		BUrl url(address.String(), true);
		url.OpenWithPreferredApplication(false);
	}
}


// #pragma mark - syncing


void
CloudStorageServer::_Tick()
{
	if (fEngine == kCloudEngineReady) {
		_PollJobs();
		_Schedule();
	}
	if (fChanged)
		_Broadcast();

	if (!fCleanup.IsEmpty() && system_time() > fCleanupTime) {
		for (int32 i = 0; i < fCleanup.CountStrings(); i++) {
			// not when the name belongs to a new account by now
			if (_FindAccount(fCleanup.StringAt(i)) == NULL)
				_RemoveRecords(fCleanup.StringAt(i));
		}
		fCleanup.MakeEmpty();
	}

	// Nothing to sync and nobody looking: no reason to stay.
	static bigtime_t sIdleSince = 0;
	for (int32 i = fSubscribers.CountItems() - 1; i >= 0; i--) {
		if (!fSubscribers.ItemAt(i)->IsValid())
			fSubscribers.RemoveItemAt(i);
	}
	if (fAccounts.IsEmpty() && fSubscribers.IsEmpty() && !fEngineStarting) {
		if (sIdleSince == 0)
			sIdleSince = system_time();
		else if (system_time() - sIdleSince > kIdleTime)
			PostMessage(B_QUIT_REQUESTED);
	} else
		sIdleSince = 0;
}


void
CloudStorageServer::_PollJobs()
{
	for (int32 i = 0; i < fJobs.CountItems(); i++) {
		Job* job = fJobs.ItemAt(i);
		Account* account = _FindAccount(job->account);

		JsonObject params;
		params.Add("jobid", job->id);
		BMessage status;
		status_t error = fRclone.Call("job/status", params.ToString(), status,
			5000000);
		if (error != B_OK) {
			// The daemon forgot the job, or is going down (its exit
			// message ends the other jobs).
			if (!JsonString(status, "error").IsEmpty()) {
				// out of the list first: what follows may end other jobs
				fJobs.RemoveItemAt(i--);
				_JobFinished(job, false, JsonString(status, "error"),
					BMessage());
				delete job;
			}
			continue;
		}
		if (!JsonBool(status, "finished")) {
			if (account != NULL && job->kind == kJobSync)
				_PollSync(account, job);
			else if (account != NULL && job->kind == kJobConfig
				&& account->state == kCloudStateSigningIn) {
				_PollBrowser(account);
			}
			continue;
		}

		BMessage output;
		status.FindMessage("output", &output);
		// _JobFinished may start the next job of the account.
		Job* finished = fJobs.RemoveItemAt(i--);
		_JobFinished(finished, JsonBool(status, "success"),
			JsonString(status, "error"), output);
		delete finished;
	}
}


void
CloudStorageServer::_JobFinished(Job* job, bool success, const BString& error,
	const BMessage& output)
{
	Account* account = _FindAccount(job->account);

	switch (job->kind) {
		case kJobSync:
			if (account != NULL)
				_SyncFinished(account, job, success, error, output);
			break;

		case kJobConfig:
			if (account != NULL && account->state == kCloudStateSigningIn)
				_ConfigFinished(account, success, error, output);
			break;

		case kJobVerify:
			if (account == NULL || account->state != kCloudStateSigningIn)
				break;
			if (success)
				_SignedIn(account);
			else {
				// the password that was just stored is not the right one
				if (!account->isNew)
					account->needsSignIn = true;
				_SignInFailed(account, error);
			}
			break;

		case kJobAbout:
			if (account != NULL && success) {
				account->used = JsonInt(output, "used", -1);
				account->total = JsonInt(output, "total", -1);
				account->hasUsage = account->used >= 0;
				if (!account->hasUsage)
					account->used = 0;
				if (account->total < 0)
					account->total = 0;
			}
			break;

		case kJobList:
		{
			if (job->request == NULL)
				break;
			if (success) {
				BStringList folders;
				int32 count = JsonCountItems(output, "list");
				for (int32 i = 0; i < count; i++) {
					BMessage item;
					if (JsonItemAt(output, "list", i, item)
						&& JsonBool(item, "IsDir", true)) {
						folders.Add(JsonString(item, "Name"));
					}
				}
				reply_folders(job->request, B_OK, NULL, &folders);
			} else {
				reply_folders(job->request, B_ERROR, short_error(error));
				if (account != NULL && is_sign_in_error(error)
					&& account->state != kCloudStateSigningIn) {
					account->needsSignIn = true;
					account->state = kCloudStateNeedsSignIn;
					account->error = short_error(error);
				}
			}
			break;
		}
	}

	delete job->request;
	job->request = NULL;
	_Changed();
}


status_t
CloudStorageServer::_StartJob(job_kind kind, const char* account,
	const char* method, JsonObject& params, BMessage* request, BString* _error)
{
	params.Add("_async", true);
	BMessage reply;
	status_t error = fRclone.Call(method, params.ToString(), reply);
	if (error != B_OK) {
		if (_error != NULL) {
			*_error = JsonString(reply, "error");
			if (_error->IsEmpty())
				*_error = strerror(error);
		}
		return error;
	}
	Job* job = new Job;
	job->id = JsonInt(reply, "jobid", -1);
	job->kind = kind;
	job->account = account;
	job->request = request;
	fJobs.AddItem(job);
	return B_OK;
}


Job*
CloudStorageServer::_FindJob(job_kind kind, const char* account) const
{
	for (int32 i = 0; i < fJobs.CountItems(); i++) {
		Job* job = fJobs.ItemAt(i);
		if (job->kind == kind && job->account == account)
			return job;
	}
	return NULL;
}


/*!	Ends what runs for the account; nobody hears of how it ended. */
void
CloudStorageServer::_StopJobs(const char* account)
{
	for (int32 i = fJobs.CountItems() - 1; i >= 0; i--) {
		Job* job = fJobs.ItemAt(i);
		if (job->account != account)
			continue;
		JsonObject params;
		params.Add("jobid", job->id);
		BMessage reply;
		fRclone.Call("job/stop", params.ToString(), reply, 5000000);
		if (job->request != NULL) {
			reply_folders(job->request, B_CANCELED, NULL);
			delete job->request;
		}
		fJobs.RemoveItemAt(i);
		delete job;
	}
	Account* found = _FindAccount(account);
	if (found != NULL) {
		found->current.MakeEmpty();
		found->lastEnd = system_time();
	}
}


bool
CloudStorageServer::_IsDue(const Account* account, bigtime_t now) const
{
	if (!account->setupDone || account->paused || account->needsSignIn)
		return false;
	if (account->state != kCloudStateIdle
		&& account->state != kCloudStateError
		&& account->state != kCloudStateWaiting
		&& account->state != kCloudStateNoFolder) {
		return false;
	}
	if (account->syncRequested)
		return true;
	// A folder that is gone is looked for at the pace of a failing sync.
	if (account->lastAttempt == 0)
		return true;
	if (fWatch && account->dirty && now - account->lastChange >= kSettleTime
		&& now - account->lastEnd >= kQuietTime && account->failures == 0) {
		return true;
	}
	if (fInterval <= 0)
		return false;
	// Failures wait longer each time, up to four intervals.
	bigtime_t wait = (bigtime_t)fInterval * 60000000LL;
	if (account->failures > 0)
		wait = wait * (account->failures > 4 ? 4 : account->failures);
	bigtime_t since = account->lastEnd > account->lastAttempt
		? account->lastEnd : account->lastAttempt;
	return now - since >= wait;
}


/*!	One sync at a time: several at once only fight for the line, and their
	progress is harder to follow.
*/
void
CloudStorageServer::_Schedule()
{
	for (int32 i = 0; i < fJobs.CountItems(); i++) {
		if (fJobs.ItemAt(i)->kind == kJobSync)
			return;
	}
	bigtime_t now = system_time();
	bool started = false;
	for (int32 i = 0; i < fAccounts.CountItems(); i++) {
		Account* account = fAccounts.ItemAt(i);
		if (!_IsDue(account, now)) {
			if (account->state == kCloudStateWaiting)
				account->state = kCloudStateIdle;
			continue;
		}
		if (started) {
			if (account->state == kCloudStateIdle) {
				account->state = kCloudStateWaiting;
				_Changed();
			}
			continue;
		}
		started = true;
		_StartSync(account);
		_Changed();
	}
}


status_t
CloudStorageServer::_WriteFilters(const Account* account, BString& _path) const
{
	BString rules("# Written by cloud_storage_server for the account ");
	rules << account->id << "; changes are lost.\n";
	for (int i = 0; kAlwaysExcluded[i] != NULL; i++)
		rules << "- " << kAlwaysExcluded[i] << "\n";
	for (int32 i = 0; i < account->excluded.CountStrings(); i++) {
		rules << "- " << filter_escape(account->excluded.StringAt(i))
			<< "/**\n";
	}

	_path = fSettingsPath.Path();
	_path << "/filters-" << account->id << ".txt";

	// Left alone when nothing changed: bisync notices a file that differs.
	BFile existing(_path.String(), B_READ_ONLY);
	off_t size;
	if (existing.InitCheck() == B_OK && existing.GetSize(&size) == B_OK
		&& size == rules.Length()) {
		BString current;
		char* buffer = current.LockBuffer(size + 1);
		ssize_t bytesRead = existing.Read(buffer, size);
		current.UnlockBuffer(bytesRead > 0 ? bytesRead : 0);
		if (current == rules)
			return B_OK;
	}
	existing.Unset();

	BFile file(_path.String(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	status_t error = file.InitCheck();
	if (error != B_OK)
		return error;
	ssize_t written = file.Write(rules.String(), rules.Length());
	return written == rules.Length() ? B_OK : B_IO_ERROR;
}


status_t
CloudStorageServer::_StartSync(Account* account)
{
	bigtime_t now = system_time();
	account->lastAttempt = now;
	account->syncRequested = false;
	account->dirty = false;

	if (!_FolderIsUsable(account)) {
		if (account->state != kCloudStateNoFolder) {
			account->state = kCloudStateNoFolder;
			account->error = "";
			_Notify(account, B_TRANSLATE("The folder on this computer is "
				"missing. Nothing syncs until it is back or another folder "
				"is chosen."), true);
		}
		account->failures++;
		account->lastEnd = now;
		return B_ENTRY_NOT_FOUND;
	}

	BString filters;
	status_t error = _WriteFilters(account, filters);
	if (error != B_OK) {
		account->state = kCloudStateError;
		account->error = strerror(error);
		account->failures++;
		account->lastEnd = now;
		return error;
	}

	BString remote(account->id);
	remote << ":";
	JsonObject params;
	const char* method;
	if (account->mode == kCloudSyncTwoWay) {
		method = "sync/bisync";
		params.Add("path1", account->folder);
		params.Add("path2", remote);
		if (account->needsResync) {
			// A new start merges both sides and deletes nothing; of two
			// different files with one name the newer one is kept. (Only
			// then: "resyncMode" alone makes rclone start anew.)
			params.Add("resync", true);
			params.Add("resyncMode", "newer");
		}
		params.Add("filtersFile", filters);
		params.Add("workdir", fRclone.WorkDirectory());
		params.Add("resilient", true);
		params.Add("recover", true);
		params.Add("maxLock", "2m");
		// A file changed on both sides: the newer one keeps the name, the
		// other one stays beside it as "name.conflict1".
		params.Add("conflictResolve", "newer");
		params.Add("conflictLoser", "num");
		params.Add("createEmptySrcDirs", true);
		if (account->allowDeletes)
			params.Add("force", true);
	} else {
		method = "sync/copy";
		bool download = account->mode == kCloudSyncDownload;
		params.Add("srcFs", download ? remote : account->folder);
		params.Add("dstFs", download ? account->folder : remote);
		params.Add("createEmptySrcDirs", true);
		BStringList files;
		files.Add(filters);
		JsonObject filter;
		filter.AddArray("FilterFrom", files);
		params.AddObject("_filter", filter);
	}

	BString text;
	error = _StartJob(kJobSync, account->id, method, params, NULL, &text);
	if (error != B_OK) {
		account->state = kCloudStateError;
		account->error = short_error(text);
		account->failures++;
		account->lastEnd = now;
		return error;
	}

	account->state = kCloudStateSyncing;
	account->bytes = account->totalBytes = 0;
	account->files = account->totalFiles = 0;
	account->speed = 0;
	account->current.MakeEmpty();
	return B_OK;
}


void
CloudStorageServer::_PollSync(Account* account, const Job* job)
{
	BString group("job/");
	group << job->id;
	JsonObject params;
	params.Add("group", group);
	BMessage stats;
	if (fRclone.Call("core/stats", params.ToString(), stats, 5000000) != B_OK)
		return;

	int64 bytes = JsonInt(stats, "bytes");
	int64 totalBytes = JsonInt(stats, "totalBytes");
	int32 files = (int32)JsonInt(stats, "transfers");
	int32 totalFiles = (int32)JsonInt(stats, "totalTransfers");
	double speed = JsonDouble(stats, "speed");
	BStringList current;
	int32 count = JsonCountItems(stats, "transferring");
	for (int32 i = 0; i < count && i < 4; i++) {
		BMessage item;
		if (JsonItemAt(stats, "transferring", i, item))
			current.Add(JsonString(item, "name"));
	}

	bool changed = bytes != account->bytes || totalBytes != account->totalBytes
		|| files != account->files || totalFiles != account->totalFiles
		|| current.CountStrings() != account->current.CountStrings();
	for (int32 i = 0; !changed && i < current.CountStrings(); i++)
		changed = current.StringAt(i) != account->current.StringAt(i);
	if (!changed)
		return;
	account->bytes = bytes;
	account->totalBytes = totalBytes;
	account->files = files;
	account->totalFiles = totalFiles;
	account->speed = speed;
	account->current = current;
	_Changed();
}


void
CloudStorageServer::_SyncFinished(Account* account, const Job* job,
	bool success, const BString& error, const BMessage& output)
{
	bigtime_t now = system_time();
	account->lastEnd = now;
	account->current.MakeEmpty();

	_ReadTransfers(account, job);
	_ReadBisyncOutput(account, JsonString(output, "output"));
	BString group("job/");
	group << job->id;
	JsonObject params;
	params.Add("group", group);
	BMessage ignored;
	fRclone.Call("core/stats-delete", params.ToString(), ignored, 5000000);

	_SaveActivity();

	if (success) {
		bool first = account->lastSync == 0;
		account->state = kCloudStateIdle;
		account->error = "";
		account->needsResync = false;
		account->allowDeletes = false;
		account->retried = false;
		account->failures = 0;
		account->lastSync = time(NULL);
		_SaveSettings();
		_RefreshUsage(account);
		if (first) {
			_AddActivity(account, kCloudActivitySynced, "");
			_Notify(account, B_TRANSLATE("The first sync is complete."),
				false);
		}
		return;
	}

	// The signs of what went wrong are in the job's error or in its log.
	BString log = JsonString(output, "output");
	BString text = sync_error(error, log);
	BString all(error);
	all << "\n" << log;
	if (is_sign_in_error(all)) {
		account->needsSignIn = true;
		account->state = kCloudStateNeedsSignIn;
		account->error = text;
		_SaveSettings();
		_Notify(account, B_TRANSLATE("The account wants you to sign in "
			"again. Nothing syncs until then."), true);
		return;
	}
	if (is_delete_limit_error(all)) {
		account->state = kCloudStateNeedsConfirmation;
		account->error = text;
		_Notify(account, B_TRANSLATE("Many files were deleted. The sync "
			"waits for you to confirm that in Cloud Storage."), true);
		return;
	}
	// What a second try repairs: the lock of a sync that died, and
	// bisync's records not matching the folders any more.
	if (!account->retried && (is_resync_error(all) || is_lock_error(all))) {
		account->retried = true;
		if (is_lock_error(all))
			remove_entries(fRclone.WorkDirectory().String(), ".lck", true);
		else
			account->needsResync = true;
		account->state = kCloudStateIdle;
		account->syncRequested = true;
		_SaveSettings();
		return;
	}

	account->retried = false;
	account->state = kCloudStateError;
	account->error = text;
	_AddActivity(account, kCloudActivityError, "", text);
	if (account->failures++ == 0)
		_Notify(account, text, true);
}


/*!	What the sync moved: rclone keeps the transfers of a job's group. */
void
CloudStorageServer::_ReadTransfers(Account* account, const Job* job)
{
	BString group("job/");
	group << job->id;
	JsonObject params;
	params.Add("group", group);
	BMessage reply;
	if (fRclone.Call("core/transferred", params.ToString(), reply) != B_OK)
		return;

	BString remote(account->id);
	remote << ":";
	int32 count = JsonCountItems(reply, "transferred");
	int32 added = 0;
	for (int32 i = 0; i < count && added < kMaxActivityPerSync; i++) {
		BMessage item;
		if (!JsonItemAt(reply, "transferred", i, item))
			continue;
		BString name = JsonString(item, "name");
		BString error = JsonString(item, "error");
		if (name.IsEmpty())
			continue;
		if (!error.IsEmpty()) {
			_AddActivity(account, kCloudActivityError, name,
				short_error(error));
			added++;
			continue;
		}
		// compared and found equal: nothing moved
		if (JsonBool(item, "checked"))
			continue;
		BString what = JsonString(item, "what");
		if (!what.IsEmpty() && what != "transferring")
			continue;
		bool download = JsonString(item, "srcFs").StartsWith(remote);
		_AddActivity(account, download
			? kCloudActivityDownloaded : kCloudActivityUploaded, name);
		added++;
	}
}


/*!	bisync says what it found on each side before it acts:
		- Path1    File was deleted          - Notes/old.txt
	Path1 is this computer. Deletions and conflicts are only in there.
*/
void
CloudStorageServer::_ReadBisyncOutput(Account* account, const BString& output)
{
	int32 added = 0;
	int32 start = 0;
	while (start < output.Length() && added < kMaxActivityPerSync) {
		int32 end = output.FindFirst('\n', start);
		if (end < 0)
			end = output.Length();
		BString line;
		output.CopyInto(line, start, end - start);
		start = end + 1;

		int32 kind = -1;
		int32 mark = line.FindFirst("File was deleted");
		if (mark >= 0) {
			if (line.FindFirst("Path1") >= 0 && line.FindFirst("Path1") < mark)
				kind = kCloudActivityDeletedThere;
			else if (line.FindFirst("Path2") >= 0)
				kind = kCloudActivityDeletedHere;
		} else {
			mark = line.FindFirst("New or changed in both paths");
			if (mark >= 0)
				kind = kCloudActivityConflict;
		}
		if (kind < 0)
			continue;
		int32 dash = line.FindFirst(" - ", mark);
		if (dash < 0)
			continue;
		BString path;
		line.CopyInto(path, dash + 3, line.Length() - dash - 3);
		// colors, when rclone thinks it writes to a terminal
		int32 escape;
		while ((escape = path.FindFirst('\033')) >= 0) {
			int32 last = path.FindFirst('m', escape);
			if (last < 0)
				break;
			path.Remove(escape, last - escape + 1);
		}
		path.Trim();
		if (path.IsEmpty())
			continue;
		_AddActivity(account, kind, path);
		added++;
		if (kind == kCloudActivityConflict) {
			BString text;
			text.SetToFormat(B_TRANSLATE("\"%s\" changed here and in the "
				"cloud. Both versions were kept."), path.String());
			_Notify(account, text, false);
		}
	}
}


void
CloudStorageServer::_RefreshUsage(Account* account)
{
	if (fEngine != kCloudEngineReady
		|| _FindJob(kJobAbout, account->id) != NULL) {
		return;
	}
	BString fs(account->id);
	fs << ":";
	JsonObject params;
	params.Add("fs", fs);
	_StartJob(kJobAbout, account->id, "operations/about", params, NULL);
}


// #pragma mark - telling the world


void
CloudStorageServer::_FillAccount(const Account* account,
	BMessage& message) const
{
	message.AddString("id", account->id);
	message.AddString("provider", account->provider);
	message.AddString("name", account->name);
	message.AddString("folder", account->folder);
	message.AddInt32("mode", account->mode);
	message.AddBool("paused", account->paused);
	message.AddInt32("state", account->state);
	message.AddString("error", account->error);
	message.AddInt64("last_sync", account->lastSync);
	message.AddBool("has_usage", account->hasUsage);
	message.AddInt64("used", account->used);
	message.AddInt64("total", account->total);
	message.AddBool("first_sync", account->needsResync);
	for (int32 i = 0; i < account->excluded.CountStrings(); i++)
		message.AddString("excluded", account->excluded.StringAt(i));
	if (account->state == kCloudStateSyncing) {
		message.AddInt64("bytes", account->bytes);
		message.AddInt64("total_bytes", account->totalBytes);
		message.AddInt32("files", account->files);
		message.AddInt32("total_files", account->totalFiles);
		message.AddDouble("speed", account->speed);
		for (int32 i = 0; i < account->current.CountStrings(); i++)
			message.AddString("current", account->current.StringAt(i));
	}
	if (account->state == kCloudStateSigningIn) {
		message.AddBool("new", account->isNew);
		if (!account->authURL.IsEmpty())
			message.AddString("auth_url", account->authURL);
		if (account->hasQuestion)
			message.AddMessage("question", &account->question);
	}
}


void
CloudStorageServer::_FillState(BMessage& state) const
{
	BMessage settings;
	settings.AddInt32("interval", fInterval);
	settings.AddBool("watch", fWatch);
	settings.AddBool("notify", fNotify);
	settings.AddBool("autostart", fAutostart);
	settings.AddInt32("upload_limit", fUploadLimit);
	settings.AddInt32("download_limit", fDownloadLimit);
	state.AddMessage("settings", &settings);
	state.AddInt32("engine", fEngine);
	state.AddString("engine_message", fEngineMessage);
	state.AddString("engine_version", fRclone.Version());
	state.AddInt64("serial", fSerial);
	for (int32 i = 0; i < fAccounts.CountItems(); i++) {
		BMessage account;
		_FillAccount(fAccounts.ItemAt(i), account);
		state.AddMessage("account", &account);
	}
}


void
CloudStorageServer::_Changed()
{
	fChanged = true;
}


void
CloudStorageServer::_Broadcast()
{
	fChanged = false;
	BMessage state(kCloudStateChanged);
	_FillState(state);
	if (!fEventID.IsEmpty()) {
		state.AddString("failed_id", fEventID);
		state.AddString("failed_error", fEventError);
		fEventID = "";
		fEventError = "";
	}
	for (int32 i = fSubscribers.CountItems() - 1; i >= 0; i--) {
		BMessenger* target = fSubscribers.ItemAt(i);
		if (!target->IsValid()
			|| target->SendMessage(&state, (BHandler*)NULL, 1000000)
				== B_BAD_PORT_ID) {
			fSubscribers.RemoveItemAt(i);
		}
	}
}


void
CloudStorageServer::_AddActivity(const Account* account, int32 kind,
	const char* path, const char* text)
{
	BMessage* entry = new BMessage;
	entry->AddInt64("serial", ++fSerial);
	entry->AddInt64("when", (int64)time(NULL));
	entry->AddString("id", account->id);
	entry->AddInt32("kind", kind);
	entry->AddString("path", path);
	if (text != NULL)
		entry->AddString("text", text);
	fActivity.AddItem(entry);
	while (fActivity.CountItems() > kMaxActivity)
		delete fActivity.RemoveItemAt(0);
	_Changed();
}


void
CloudStorageServer::_Notify(const Account* account, const char* text,
	bool error)
{
	if (!fNotify)
		return;
	BNotification notification(error
		? B_ERROR_NOTIFICATION : B_INFORMATION_NOTIFICATION);
	notification.SetGroup(B_TRANSLATE("Cloud Storage"));
	notification.SetTitle(account->name);
	notification.SetContent(text);
	// one notification per account: the latest news replaces the last
	BString id("cloud-storage-");
	id << account->id;
	notification.SetMessageID(id);
	notification.SetOnClickApp(kCloudStoragePreferencesSignature);
	notification.Send();
}


// #pragma mark -


int
main()
{
	CloudStorageServer server;
	server.Run();
	return 0;
}
