/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "AppMetaMimeCache.h"

#include <new>

#include <string.h>
#include <sys/stat.h>

#include <Autolock.h>
#include <Node.h>
#include <Volume.h>

#include <mime/Database.h>
#include <mime/DatabaseLocation.h>


namespace BPrivate {
namespace Storage {
namespace Mime {


static const size_t kMaxInfos = 512;


static status_t
get_stat(const entry_ref& ref, struct stat& _stat)
{
	BNode node;
	status_t status = node.SetTo(&ref);
		// does not follow links, just as AppMetaMimeCreator
	if (status == B_OK)
		status = node.GetStat(&_stat);
	return status;
}


static bool
operator==(const timespec& a, const timespec& b)
{
	return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}


// #pragma mark -


bool
AppMetaMimeCache::RefLess::operator()(const entry_ref& a,
	const entry_ref& b) const
{
	if (a.device != b.device)
		return a.device < b.device;
	if (a.directory != b.directory)
		return a.directory < b.directory;
	return strcmp(a.name != NULL ? a.name : "", b.name != NULL ? b.name : "")
		< 0;
}


AppMetaMimeCache::AppMetaMimeCache(Database* database)
	:
	fLock("app meta mime cache"),
	fDatabase(database),
	fGeneration(0)
{
}


bool
AppMetaMimeCache::Contains(const entry_ref& ref)
{
	Info info;
	{
		BAutolock _(fLock);
		InfoMap::const_iterator it = fInfos.find(ref);
		if (it == fInfos.end())
			return false;
		info = it->second;
	}

	struct stat stat;
	if (get_stat(ref, stat) != B_OK || stat.st_ino != info.node
		|| stat.st_size != info.size || !(stat.st_mtim == info.modified)
		|| !(stat.st_ctim == info.changed)) {
			// (writing an attribute only changes the last one)
		return false;
	}

	// The settings directory might have been cleaned up without our knowledge.
	return fDatabase->Location()->IsInstalled(info.signature);
}


bool
AppMetaMimeCache::Prepare(const entry_ref& ref, struct stat& _stat,
	int32& _generation)
{
	{
		BAutolock _(fLock);
		_generation = fGeneration;
	}

	if (get_stat(ref, _stat) != B_OK || !S_ISREG(_stat.st_mode))
		return false;

	// Contains() is called by the thread that serves everybody. It must not
	// wait for a server on the network.
	return !BVolume(ref.device).IsShared();
}


void
AppMetaMimeCache::Add(const entry_ref& ref, const struct stat& stat,
	int32 generation)
{
	Info info;
	info.node = stat.st_ino;
	info.size = stat.st_size;
	info.modified = stat.st_mtim;
	info.changed = stat.st_ctim;

	BNode node(&ref);
	if (node.ReadAttrString("BEOS:APP_SIG", &info.signature) != B_OK)
		return;

	BAutolock _(fLock);
	if (generation != fGeneration)
		return;

	try {
		if (fInfos.size() >= kMaxInfos)
			fInfos.clear();
		fInfos[ref] = info;
	} catch (std::bad_alloc&) {
	}
}


void
AppMetaMimeCache::MakeEmpty()
{
	BAutolock _(fLock);
	fInfos.clear();
	fGeneration++;
}


}	// namespace Mime
}	// namespace Storage
}	// namespace BPrivate
