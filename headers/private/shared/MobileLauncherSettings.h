/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _MOBILE_LAUNCHER_SETTINGS_H
#define _MOBILE_LAUNCHER_SETTINGS_H

#include <File.h>
#include <FindDirectory.h>
#include <Message.h>
#include <Path.h>
#include <String.h>

#include <errno.h>
#include <stdio.h>
#include <unistd.h>

namespace MobileLauncher {

const char* const kPreferences = "Mobile_settings";
const char* const kLayout = "Mobile_layout";
const uint32 kChanged = 'mLsc';


inline status_t
Read(const char* name, BMessage& message)
{
	BPath path;
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, &path);
	if (status == B_OK)
		status = path.Append(name);
	if (status != B_OK)
		return status;
	BFile file(path.Path(), B_READ_ONLY);
	return file.InitCheck() == B_OK ? message.Unflatten(&file) : file.InitCheck();
}


// Each file has one writer (the preflet or the home view).
inline status_t
Write(const char* name, const BMessage& message)
{
	BPath path;
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, &path);
	if (status == B_OK)
		status = path.Append(name);
	if (status != B_OK)
		return status;
	BString temporary(path.Path());
	temporary << ".new";
	BFile file(temporary.String(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	status = file.InitCheck();
	if (status == B_OK)
		status = message.Flatten(&file);
	if (status == B_OK)
		status = file.Sync();
	file.Unset();
	if (status == B_OK && rename(temporary.String(), path.Path()) != 0)
		status = errno;
	if (status != B_OK)
		unlink(temporary.String());
	return status;
}

} // namespace MobileLauncher

#endif
