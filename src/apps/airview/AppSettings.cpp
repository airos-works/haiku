/*
 * Copyright 2003-2011 Haiku Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Michael Pfeiffer, laplace@haiku-os.org
 */


#include "AppSettings.h"

#include <File.h>
#include <FindDirectory.h>
#include <Path.h>


AppSettings::AppSettings()
	:
	fLock("settings lock"),
	fUpdated(false)
{
	_Load();
}


AppSettings::~AppSettings()
{
	if (Lock()) {
		if (fUpdated)
			_Save();

		Unlock();
	}
}


bool
AppSettings::Lock()
{
	return fLock.Lock();
}


void
AppSettings::Unlock()
{
	fLock.Unlock();
}


bool
AppSettings::GetBool(const char* name, bool defaultValue)
{
	bool value;
	if (fSettings.FindBool(name, &value) == B_OK)
		return value;

	return defaultValue;
}


int32
AppSettings::GetInt32(const char* name, int32 defaultValue)
{
	int32 value;
	if (fSettings.FindInt32(name, &value) == B_OK)
		return value;

	return defaultValue;
}


float
AppSettings::GetFloat(const char* name, float defaultValue)
{
	float value;
	if (fSettings.FindFloat(name, &value) == B_OK)
		return value;

	return defaultValue;
}


BRect
AppSettings::GetRect(const char* name, BRect defaultValue)
{
	BRect value;
	if (fSettings.FindRect(name, &value) == B_OK)
		return value;

	return defaultValue;
}


bigtime_t
AppSettings::GetTime(const char* name, bigtime_t defaultValue)
{
	int64 value;
	if (fSettings.FindInt64(name, &value) == B_OK)
		return value;

	return defaultValue;
}


const char*
AppSettings::GetString(const char* name, const char* defaultValue)
{
	const char* value;
	if (fSettings.FindString(name, &value) == B_OK)
		return value;

	return defaultValue;
}


void
AppSettings::SetBool(const char* name, bool value)
{
	if (fSettings.HasBool(name))
		fSettings.ReplaceBool(name, value);
	else
		fSettings.AddBool(name, value);

	fUpdated = true;
}


void
AppSettings::SetInt32(const char* name, int32 value)
{
	if (fSettings.HasInt32(name))
		fSettings.ReplaceInt32(name, value);
	else
		fSettings.AddInt32(name, value);

	fUpdated = true;
}


void
AppSettings::SetFloat(const char* name, float value)
{
	if (fSettings.HasFloat(name))
		fSettings.ReplaceFloat(name, value);
	else
		fSettings.AddFloat(name, value);

	fUpdated = true;
}


void
AppSettings::SetRect(const char* name, BRect value)
{
	if (fSettings.HasRect(name))
		fSettings.ReplaceRect(name, value);
	else
		fSettings.AddRect(name, value);

	fUpdated = true;
}


void
AppSettings::SetTime(const char* name, bigtime_t value)
{
	if (fSettings.ReplaceInt64(name, value) != B_OK)
		fSettings.AddInt64(name, value);

	fUpdated = true;
}


void
AppSettings::SetString(const char* name, const char* value)
{
	if (fSettings.HasString(name))
		fSettings.ReplaceString(name, value);
	else
		fSettings.AddString(name, value);

	fUpdated = true;
}


bool
AppSettings::_OpenSettingsFile(BFile* file, bool forReading)
{
	BPath path;
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, &path);
	if (status != B_OK)
		return false;

	path.Append("airView_settings");

	return file->SetTo(path.Path(), forReading
		? B_READ_ONLY : B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE) == B_OK;
}


void
AppSettings::_Load()
{
	BFile file;
	if (_OpenSettingsFile(&file, true))
		fSettings.Unflatten(&file);
}


void
AppSettings::_Save()
{
	BFile file;
	if (_OpenSettingsFile(&file, false))
		fSettings.Flatten(&file);
}
