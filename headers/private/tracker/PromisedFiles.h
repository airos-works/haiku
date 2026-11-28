/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _PROMISED_FILES_H
#define _PROMISED_FILES_H


/*!	Files on the clipboard that do not exist yet.

	A program that can produce files on request (vm_agent, for the files
	copied on a virtual machine's host) puts their names on the clipboard
	together with a messenger, instead of entry_refs. Tracker's Paste then
	asks that messenger to write them into the folder pasted into; it does
	not wait for them to arrive, and new entries show up as they are written.

	Clipboard fields:
		B_PROMISED_FILES_ORIGINATOR	BMessenger	who writes the files
		B_PROMISED_FILES_TOKEN		int64		identifies this content
		B_PROMISED_FILES_NAME		string		one per file or folder
		B_PROMISED_FILES_FOLDER		bool		one per name: a folder?

	The request sent to the originator:
		what = B_PROMISED_FILES_PASTE
		"token"			int64		as on the clipboard
		"directory"		entry_ref	where to put the files
*/


#define B_PROMISED_FILES_ORIGINATOR	"be:promised-files:originator"
#define B_PROMISED_FILES_TOKEN		"be:promised-files:token"
#define B_PROMISED_FILES_NAME		"be:promised-files:name"
#define B_PROMISED_FILES_FOLDER		"be:promised-files:folder"

enum {
	B_PROMISED_FILES_PASTE			= 'PFpa'
};


#endif	// _PROMISED_FILES_H
