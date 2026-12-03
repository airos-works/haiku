/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "PrintGallery.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include <Directory.h>
#include <File.h>
#include <FindDirectory.h>
#include <Message.h>
#include <Path.h>

#include "Trace.h"


static status_t
gallery_path(BPath& path, bool create)
{
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, &path, create);
	if (status != B_OK)
		return status;
	path.Append("system/fingerprint");
	if (create)
		create_directory(path.Path(), 0700);
	return path.Append("prints");
}


status_t
PrintGallery::Load()
{
	fPrints.clear();

	BPath path;
	status_t status = gallery_path(path, false);
	if (status != B_OK)
		return status;

	BFile file(path.Path(), B_READ_ONLY);
	status = file.InitCheck();
	if (status != B_OK)
		return status == B_ENTRY_NOT_FOUND ? B_OK : status;

	BMessage archive;
	status = archive.Unflatten(&file);
	if (status != B_OK) {
		ERROR("%s is damaged: %s\n", path.Path(), strerror(status));
		return status;
	}

	BMessage printArchive;
	for (int32 i = 0; archive.FindMessage("print", i, &printArchive) == B_OK;
			i++) {
		Print print;
		print.id = printArchive.GetString("id", "");
		print.finger = printArchive.GetInt32("finger", 0);
		print.name = printArchive.GetString("name", "");
		print.created = printArchive.GetInt64("created", 0);
		print.reader = printArchive.GetString("reader", "");
		if (!print.id.IsEmpty())
			fPrints.push_back(print);
	}
	return B_OK;
}


status_t
PrintGallery::Save() const
{
	BPath path;
	status_t status = gallery_path(path, true);
	if (status != B_OK)
		return status;

	BMessage archive('fpgl');
	archive.AddInt32("version", 1);
	for (size_t i = 0; i < fPrints.size(); i++) {
		const Print& print = fPrints[i];
		BMessage printArchive;
		printArchive.AddString("id", print.id);
		printArchive.AddInt32("finger", print.finger);
		printArchive.AddString("name", print.name);
		printArchive.AddInt64("created", print.created);
		printArchive.AddString("reader", print.reader);
		archive.AddMessage("print", &printArchive);
	}

	// written beside, then moved over the old one
	BString temporary(path.Path());
	temporary << ".new";
	BFile file(temporary.String(), B_WRITE_ONLY | B_CREATE_FILE
		| B_ERASE_FILE);
	status = file.InitCheck();
	if (status == B_OK)
		status = archive.Flatten(&file);
	if (status == B_OK)
		status = file.Sync();
	file.SetPermissions(0600);
	file.Unset();
	if (status == B_OK && rename(temporary.String(), path.Path()) != 0)
		status = errno;
	if (status != B_OK)
		ERROR("saving %s: %s\n", path.Path(), strerror(status));
	return status;
}


int32
PrintGallery::CountPrints(const char* reader) const
{
	int32 count = 0;
	for (size_t i = 0; i < fPrints.size(); i++) {
		if (fPrints[i].reader == reader)
			count++;
	}
	return count;
}


const Print*
PrintGallery::Find(const char* reader, const char* id) const
{
	for (size_t i = 0; i < fPrints.size(); i++) {
		if (fPrints[i].reader == reader && fPrints[i].id == id)
			return &fPrints[i];
	}
	return NULL;
}


const Print*
PrintGallery::FindFinger(const char* reader, int32 finger) const
{
	for (size_t i = 0; i < fPrints.size(); i++) {
		if (fPrints[i].reader == reader && fPrints[i].finger == finger)
			return &fPrints[i];
	}
	return NULL;
}


void
PrintGallery::GetPrints(const char* reader, std::vector<Print>& prints) const
{
	for (size_t i = 0; i < fPrints.size(); i++) {
		if (fPrints[i].reader == reader)
			prints.push_back(fPrints[i]);
	}
}


void
PrintGallery::Add(const Print& print)
{
	fPrints.push_back(print);
}


bool
PrintGallery::Remove(const char* reader, const char* id)
{
	for (size_t i = 0; i < fPrints.size(); i++) {
		if (fPrints[i].reader == reader && fPrints[i].id == id) {
			fPrints.erase(fPrints.begin() + i);
			return true;
		}
	}
	return false;
}


bool
PrintGallery::Rename(const char* reader, const char* id, const char* name)
{
	for (size_t i = 0; i < fPrints.size(); i++) {
		if (fPrints[i].reader == reader && fPrints[i].id == id) {
			fPrints[i].name = name;
			return true;
		}
	}
	return false;
}


int32
PrintGallery::RemoveAll(const char* reader)
{
	int32 removed = 0;
	for (size_t i = fPrints.size(); i-- > 0;) {
		if (fPrints[i].reader == reader) {
			fPrints.erase(fPrints.begin() + i);
			removed++;
		}
	}
	return removed;
}
