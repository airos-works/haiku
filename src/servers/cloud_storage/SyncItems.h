/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef CLOUD_STORAGE_SYNC_ITEMS_H
#define CLOUD_STORAGE_SYNC_ITEMS_H


#include <FindDirectory.h>
#include <Message.h>
#include <ObjectList.h>
#include <Path.h>
#include <String.h>
#include <StringList.h>


/*!	What settings sync carries for one application: its definition, read
	from a JSON file in data/settings_sync (docs/airos/SETTINGS-SYNC.md has
	the format), and the bundles that carry its settings from one computer
	to another.

	A bundle is a flattened BMessage ('SSbd') with the item's files: their
	paths (relative to the item's base folder, or to the folder its
	application exported to), contents, permissions and attributes. Its hash
	covers all of that and nothing else (no times), so the same settings on
	two computers have the same hash.
*/


enum sync_policy {
	// changes on any computer go to all the others; the newest wins
	kSyncPolicySync = 0,
	// what one computer has is given to computers that have none yet, and
	// never replaces what another one has: for sign-ins that belong to one
	// computer each once they are there (a Telegram session)
	kSyncPolicySeed = 1
};


struct SyncItemDefinition {
								SyncItemDefinition();

			BString				id;
			BString				name;
			BString				description;
			BString				signature;
			// applications that may not run while the settings are put in
			// place (the signature is one of them)
			BStringList			running;
			int32				policy;
			// files relative to the base folder: "Mail/accounts/**"
			directory_which		base;
			BStringList			include;
			BStringList			exclude;
			// files that show that the item is set up on this computer;
			// without them, any file of the item does
			BStringList			present;
			// JSON files whose top-level keys stay on each computer:
			// "file" strings, each with "keys" strings in a message
			BMessage			keepLocal;
			// The application writes and reads its settings itself: it is
			// launched with --settings-sync-export DIR and
			// --settings-sync-import DIR (see RunExporter()). Then "files"
			// are the ones whose change calls for a new export.
			bool				exporter;
			// Keys of the key store that go with the files: "key" messages
			// with "keyring" ("" is the master keyring), "identifier" and
			// "secondary" (globs).
			BMessage			keys;
			// A part of the system that is asked through its own messages
			// instead of files: "network_shares" (the mount_server's).
			BString				handler;
			BString				source;

			BPath				BasePath() const;
			bool				Matches(const char* relativePath) const;
			bool				IsKeptLocal(const char* relativePath,
									BStringList* _keys = NULL) const;
};


typedef BObjectList<SyncItemDefinition, true> SyncItemList;


// The definitions in the data/settings_sync folders of the system, the user
// and the non-packaged ones; one in a later folder replaces one with the
// same id.
void			LoadSyncItems(SyncItemList& items);


// A summary of the item's files that changes when they do: names, sizes,
// times and attributes. "" when there are none.
BString			SyncFingerprint(const SyncItemDefinition& item);
// Whether one of the item's "present" files is there (not a pattern): an
// application used here even when the files it syncs are missing
bool			SyncPresentFileExists(const SyncItemDefinition& item);

// When the item's files were last changed; 0 when it does not know.
time_t			SyncNewestChange(const SyncItemDefinition& item);

// The item's files as they are now. _present says whether the item is set
// up here (an empty bundle is a valid bundle: all settings removed). Fails
// with B_BUSY when the files change while they are read.
status_t		BuildFileBundle(const SyncItemDefinition& item,
					BMessage& _bundle, bool& _present, BString& _error);

// The settings of an item with a handler, as a bundle, and back.
status_t		BuildHandlerBundle(const SyncItemDefinition& item,
					BMessage& _bundle, bool& _present, BString& _error);
status_t		ApplyHandlerBundle(const SyncItemDefinition& item,
					const BMessage& bundle, BString& _error);

// Puts a bundle's files in place, and removes the item's files that it
// does not have. Keys of keepLocal files stay as they are here.
status_t		ApplyFileBundle(const SyncItemDefinition& item,
					const BMessage& bundle, BString& _error);

// Every file below \a directory, as a bundle.
status_t		BuildDirectoryBundle(const BPath& directory, BMessage& _bundle,
					BString& _error);
// The bundle's files below \a directory (which is emptied first).
status_t		WriteDirectoryBundle(const BMessage& bundle,
					const BPath& directory, BString& _error);

// The hash of a bundle's contents, 32 hex digits.
BString			BundleHash(const BMessage& bundle);
int32			BundleFileCount(const BMessage& bundle);

status_t		ReadBundle(const char* path, BMessage& _bundle);
status_t		WriteBundle(const char* path, const BMessage& bundle);

// Removes \a path and everything in it.
void			RemoveTree(const char* path);


// Lets the application export (or import) its settings: launches it with
// --settings-sync-export DIR (--settings-sync-import DIR); a running
// instance gets them as B_ARGV_RECEIVED. It writes DIR/.result, "ok" or
// what went wrong, when it is done. Blocks until then or the timeout.
status_t		RunExporter(const SyncItemDefinition& item, bool import,
					const BPath& directory, bigtime_t timeout,
					BString& _error);


#endif	// CLOUD_STORAGE_SYNC_ITEMS_H
