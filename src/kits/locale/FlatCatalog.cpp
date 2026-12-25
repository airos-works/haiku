/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include <FlatCatalog.h>

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <new>

#include <File.h>
#include <fs_info.h>
#include <Node.h>

#include <AutoDeleterPosix.h>
#include <HashMapCatalog.h>


namespace BPrivate {


// Up to this size, a copy on the heap costs less than an area.
static const size_t kMaxCopySize = B_PAGE_SIZE;


// The files that are mapped, each of them once. They stay mapped: a string may
// be used longer than its catalog exists (when a program ends, other threads
// still draw with those of B_TRANSLATE()), and all that a mapping holds on to
// are addresses, as the memory is the file cache's.
struct Mapping {
	void*		address;
	size_t		size;
	node_ref	node;
	Mapping*	next;
};

static pthread_mutex_t sMappingsLock = PTHREAD_MUTEX_INITIALIZER;
static Mapping* sMappings = NULL;


/*!	Maps \a file read-only, unless it is not in a package: a file that changes
	or shrinks must not be mapped, as the program would crash. In a package no
	file does.
*/
static const void*
map_file(BFile& file, size_t size)
{
	node_ref node;
	fs_info info;
	if (file.GetNodeRef(&node) != B_OK
		|| fs_stat_dev(node.device, &info) != 0
		|| strcmp(info.fsh_name, "packagefs") != 0) {
		return NULL;
	}

	pthread_mutex_lock(&sMappingsLock);

	// A mapping keeps its node, so the ID can't have become another file's.
	Mapping* mapping = sMappings;
	while (mapping != NULL
		&& (mapping->node != node || mapping->size != size)) {
		mapping = mapping->next;
	}

	if (mapping == NULL) {
		FileDescriptorCloser fd(file.Dup());
		void* address = MAP_FAILED;
		if (fd.IsSet())
			address = mmap(NULL, size, PROT_READ, MAP_SHARED, fd.Get(), 0);
		if (address != MAP_FAILED) {
			mapping = new(std::nothrow) Mapping;
			if (mapping != NULL) {
				mapping->address = address;
				mapping->size = size;
				mapping->node = node;
				mapping->next = sMappings;
				sMappings = mapping;
			} else
				munmap(address, size);
		}
	}

	pthread_mutex_unlock(&sMappingsLock);
	return mapping != NULL ? mapping->address : NULL;
}


FlatCatalog::FlatCatalog()
	:
	BCatalogData("", "", 0),
	fCopy(NULL)
{
}


FlatCatalog::~FlatCatalog()
{
	free(fCopy);
}


/*static*/ status_t
FlatCatalog::Load(BFile& file, size_t size, uint32 fingerprint,
	BCatalogData*& _catalog)
{
	FlatCatalog* catalog = new(std::nothrow) FlatCatalog;
	if (catalog == NULL)
		return B_NO_MEMORY;

	const void* data = size > kMaxCopySize ? map_file(file, size) : NULL;
	status_t status = B_OK;
	if (data == NULL) {
		data = catalog->fCopy = malloc(size);
		if (data == NULL)
			status = B_NO_MEMORY;
		else {
			ssize_t bytesRead = file.ReadAt(0, catalog->fCopy, size);
			if (bytesRead < 0)
				status = bytesRead;
			else if ((size_t)bytesRead != size)
				status = B_BAD_DATA;
		}
	}

	return _Finish(catalog, status, data, size, fingerprint, _catalog);
}


/*static*/ status_t
FlatCatalog::Load(const void* data, size_t size, uint32 fingerprint,
	BCatalogData*& _catalog)
{
	FlatCatalog* catalog = new(std::nothrow) FlatCatalog;
	if (catalog == NULL)
		return B_NO_MEMORY;

	catalog->fCopy = malloc(size);
	if (catalog->fCopy != NULL)
		memcpy(catalog->fCopy, data, size);

	return _Finish(catalog, catalog->fCopy != NULL ? B_OK : B_NO_MEMORY,
		catalog->fCopy, size, fingerprint, _catalog);
}


/*!	Takes over \a catalog, whose data was read with the result \a status. */
/*static*/ status_t
FlatCatalog::_Finish(FlatCatalog* catalog, status_t status, const void* data,
	size_t size, uint32 fingerprint, BCatalogData*& _catalog)
{
	FlatCatalogReader& reader = catalog->fReader;
	if (status == B_OK)
		status = reader.SetTo(data, size);
	if (status == B_OK && fingerprint != 0 && reader.Fingerprint() != 0
		&& reader.Fingerprint() != fingerprint) {
		// not the version of the catalog the program was made with
		status = B_MISMATCHED_VALUES;
	}
	if (status != B_OK) {
		delete catalog;
		return status;
	}

	catalog->fSignature = reader.Signature();
	catalog->fLanguageName = reader.Language();
	catalog->fFingerprint = reader.Fingerprint();
	catalog->fInitCheck = B_OK;
	_catalog = catalog;
	return B_OK;
}


const char*
FlatCatalog::GetString(const char* string, const char* context,
	const char* comment)
{
	if (string == NULL)
		string = "";
	if (context == NULL)
		context = "";
	if (comment == NULL)
		comment = "";

	uint32 hash = CatKey::HashFun(string, 0);
	hash = CatKey::HashFun(context, hash);
	hash = CatKey::HashFun(comment, hash);

	const char* translation = fReader.Find(hash, string, context, comment);
	return translation != NULL && translation[0] != '\0' ? translation : NULL;
}


const char*
FlatCatalog::GetString(uint32 id)
{
	const char* translation = fReader.Find(id, "", "", "");
	return translation != NULL && translation[0] != '\0' ? translation : NULL;
}


int32
FlatCatalog::CountItems() const
{
	return fReader.CountItems();
}


}	// namespace BPrivate
