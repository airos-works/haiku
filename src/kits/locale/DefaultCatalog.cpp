/*
 * Copyright 2003-2009, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Oliver Tappe, zooey@hirschkaefer.de
 *		Adrien Destugues, pulkomandy@gmail.com
 */


#include <algorithm>
#include <new>

#include <AppFileInfo.h>
#include <Application.h>
#include <DataIO.h>
#include <Directory.h>
#include <File.h>
#include <FindDirectory.h>
#include <fs_attr.h>
#include <Message.h>
#include <Mime.h>
#include <Path.h>
#include <Resources.h>
#include <Roster.h>
#include <StackOrHeapArray.h>

#include <DefaultCatalog.h>
#include <FlatCatalog.h>
#include <MutableLocaleRoster.h>


#include <cstdio>


using std::min;
using std::max;
using std::pair;


/*!	This file implements the default catalog-type for the opentracker locale
	kit. Alternatively, this could be used as a full add-on, but currently this
	is provided as part of liblocale.so.
*/


static const char *kCatFolder = "catalogs";
static const char *kCatExtension = ".catalog";


namespace BPrivate {


const char *DefaultCatalog::kCatMimeType
	= "locale/x-vnd.Be.locale-catalog.default";

static const directory_which kDataDirectories[] = {
	B_USER_NONPACKAGED_DATA_DIRECTORY,
	B_USER_DATA_DIRECTORY,
	B_SYSTEM_NONPACKAGED_DATA_DIRECTORY,
	B_SYSTEM_DATA_DIRECTORY
};

static int16 kCatArchiveVersion = 1;
	// version of the catalog archive structure, bump this if you change it!

const uint8 DefaultCatalog::kDefaultCatalogAddOnPriority = 1;
	// give highest priority to our embedded catalog-add-on


/*!	Constructs a DefaultCatalog with given signature and language and reads
	the catalog from disk.
	InitCheck() will be B_OK if catalog could be loaded successfully, it will
	give an appropriate error-code otherwise.
*/
DefaultCatalog::DefaultCatalog(const entry_ref &catalogOwner,
	const char *language, uint32 fingerprint)
	:
	HashMapCatalog("", language, fingerprint)
{
	// We created the catalog with an invalid signature, but we fix that now.
	SetSignature(catalogOwner);
	status_t status;

	// search for catalog living in sub-folder of app's folder:
	node_ref nref;
	nref.device = catalogOwner.device;
	nref.node = catalogOwner.directory;
	BDirectory appDir(&nref);
	BString catalogName("locale/");
	catalogName << kCatFolder
		<< "/" << fSignature
		<< "/" << fLanguageName
		<< kCatExtension;
	BPath catalogPath(&appDir, catalogName.String());
	status = ReadFromFile(catalogPath.Path());

	// search for catalogs in the standard ../data/locale/ directories
	// (packaged/non-packaged and system/home)
	if (status != B_OK)
		status = ReadFromStandardLocations();

	if (status != B_OK) {
		// give lowest priority to catalog embedded as resource in application
		// executable, so they can be overridden easily.
		status = ReadFromResource(catalogOwner);
	}

	fInitCheck = status;
}


/*!	Constructs a DefaultCatalog and reads it from the resources of the
	given entry-ref (which usually is an app- or add-on-file).
	InitCheck() will be B_OK if catalog could be loaded successfully, it will
	give an appropriate error-code otherwise.
*/
DefaultCatalog::DefaultCatalog(entry_ref *appOrAddOnRef)
	:
	HashMapCatalog("", "", 0)
{
	fInitCheck = ReadFromResource(*appOrAddOnRef);
}


/*!	Constructs an empty DefaultCatalog with given sig and language.
	This is used for editing/testing purposes.
	InitCheck() will always be B_OK.
*/
DefaultCatalog::DefaultCatalog(const char *path, const char *signature,
	const char *language)
	:
	HashMapCatalog(signature, language, 0),
	fPath(path)
{
	fInitCheck = B_OK;
}


DefaultCatalog::~DefaultCatalog()
{
}


void
DefaultCatalog::SetSignature(const entry_ref &catalogOwner)
{
	// figure out mimetype from image
	BFile objectFile(&catalogOwner, B_READ_ONLY);
	BAppFileInfo objectInfo(&objectFile);
	char objectSignature[B_MIME_TYPE_LENGTH];
	if (objectInfo.GetSignature(objectSignature) != B_OK) {
		fSignature = "";
		return;
	}

	// drop supertype from mimetype (should be "application/"):
	char* stripSignature = objectSignature;
	while (*stripSignature != '/' && *stripSignature != '\0')
		stripSignature ++;

	if (*stripSignature == '\0')
		stripSignature = objectSignature;
	else
		stripSignature ++;

	fSignature = stripSignature;
}


status_t
DefaultCatalog::SetRawString(const CatKey& key, const char *translated)
{
	return fCatMap.Put(key, translated);
}


/*!	Returns in \a _path where \a directory would have the catalog. */
static bool
get_catalog_path(directory_which directory, const BString& signature,
	const BString& language, BString& _path)
{
	BPath path;
	if (find_directory(directory, &path) != B_OK)
		return false;

	_path = path.Path();
	_path << "/locale/" << kCatFolder
		<< "/" << signature
		<< "/" << language
		<< kCatExtension;
	return true;
}


status_t
DefaultCatalog::ReadFromStandardLocations()
{
	status_t status = B_ENTRY_NOT_FOUND;

	for (size_t i = 0; i < B_COUNT_OF(kDataDirectories); i++) {
		BString path;
		if (get_catalog_path(kDataDirectories[i], fSignature, fLanguageName,
				path)) {
			status = ReadFromFile(path.String());
			if (status == B_OK)
				break;
		}
	}

	return status;
}


status_t
DefaultCatalog::ReadFromFile(const char *path)
{
	if (!path)
		path = fPath.String();

	BFile catalogFile;
	status_t res = catalogFile.SetTo(path, B_READ_ONLY);
	if (res != B_OK)
		return B_ENTRY_NOT_FOUND;

	fPath = path;

	off_t sz = 0;
	res = catalogFile.GetSize(&sz);
	if (res != B_OK) {
		return res;
	}

	BStackOrHeapArray<char, 0> buf(sz);
	if (!buf.IsValid())
		return B_NO_MEMORY;
	res = catalogFile.Read(buf, sz);
	if (res < B_OK)
		return res;
	if (res < sz)
		return res;
	res = _ReadData(buf, sz);

	if (res == B_OK) {
		// some information living in member variables needs to be copied
		// to attributes. Although these attributes should have been written
		// when creating the catalog, we make sure that they exist there:
		UpdateAttributes(catalogFile);
	}

	return res;
}


status_t
DefaultCatalog::ReadFromResource(const entry_ref &appOrAddOnRef)
{
	BFile file;
	status_t res = file.SetTo(&appOrAddOnRef, B_READ_ONLY);
	if (res != B_OK)
		return B_ENTRY_NOT_FOUND;

	BResources rsrc;
	res = rsrc.SetTo(&file);
	if (res != B_OK)
		return res;

	size_t sz;
	const void *buf = rsrc.LoadResource('CADA', fLanguageName, &sz);
	if (!buf)
		return B_NAME_NOT_FOUND;

	return _ReadData(buf, sz);
}


status_t
DefaultCatalog::WriteToFile(const char *path)
{
	return _WriteFile(path, false);
}


status_t
DefaultCatalog::WriteFlatFile(const char *path)
{
	return _WriteFile(path, true);
}


status_t
DefaultCatalog::_WriteFile(const char *path, bool flat)
{
	BFile catalogFile;
	if (path)
		fPath = path;
	status_t res = catalogFile.SetTo(fPath.String(),
		B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (res != B_OK)
		return res;

	BMallocIO mallocIO;
	mallocIO.SetBlockSize(max(fCatMap.Size() * 20, (int32)256));
		// set a largish block-size in order to avoid reallocs
	if (flat) {
		UpdateFingerprint();
		res = flatten_catalog(*this, fSignature.String(),
			fLanguageName.String(), fFingerprint, mallocIO);
	} else
		res = Flatten(&mallocIO);
	if (res == B_OK) {
		ssize_t wsz;
		wsz = catalogFile.Write(mallocIO.Buffer(), mallocIO.BufferLength());
		if (wsz != (ssize_t)mallocIO.BufferLength())
			return B_FILE_ERROR;

		// set mimetype-, language- and signature-attributes:
		UpdateAttributes(catalogFile);
	}
	if (res == B_OK)
		UpdateAttributes(catalogFile);
	return res;
}


status_t
DefaultCatalog::WriteToResource(const entry_ref &appOrAddOnRef)
{
	BFile file;
	status_t res = file.SetTo(&appOrAddOnRef, B_READ_WRITE);
	if (res != B_OK)
		return res;

	BResources rsrc;
	res = rsrc.SetTo(&file);
	if (res != B_OK)
		return res;

	BMallocIO mallocIO;
	mallocIO.SetBlockSize(max(fCatMap.Size() * 20, (int32)256));
		// set a largish block-size in order to avoid reallocs
	res = Flatten(&mallocIO);

	int mangledLanguage = CatKey::HashFun(fLanguageName.String(), 0);

	if (res == B_OK) {
		res = rsrc.AddResource('CADA', mangledLanguage,
			mallocIO.Buffer(), mallocIO.BufferLength(),
			BString(fLanguageName));
	}

	return res;
}


/*!	Writes mimetype, language-name and signature of catalog into the
	catalog-file.
*/
void
DefaultCatalog::UpdateAttributes(BFile& catalogFile)
{
	static const int bufSize = 256;
	char buf[bufSize];
	uint32 temp;
	if (catalogFile.ReadAttr("BEOS:TYPE", B_MIME_STRING_TYPE, 0, &buf,
			bufSize) <= 0
		|| strcmp(kCatMimeType, buf) != 0) {
		catalogFile.WriteAttr("BEOS:TYPE", B_MIME_STRING_TYPE, 0,
			kCatMimeType, strlen(kCatMimeType)+1);
	}
	if (catalogFile.ReadAttr(BLocaleRoster::kCatLangAttr, B_STRING_TYPE, 0,
			&buf, bufSize) <= 0
		|| fLanguageName != buf) {
		catalogFile.WriteAttr(BLocaleRoster::kCatLangAttr, B_STRING_TYPE, 0,
			fLanguageName.String(), fLanguageName.Length()+1);
	}
	if (catalogFile.ReadAttr(BLocaleRoster::kCatSigAttr, B_STRING_TYPE, 0,
			&buf, bufSize) <= 0
		|| fSignature != buf) {
		catalogFile.WriteAttr(BLocaleRoster::kCatSigAttr, B_STRING_TYPE, 0,
			fSignature.String(), fSignature.Length()+1);
	}
	if (catalogFile.ReadAttr(BLocaleRoster::kCatFingerprintAttr, B_UINT32_TYPE,
		0, &temp, sizeof(uint32)) <= 0) {
		catalogFile.WriteAttr(BLocaleRoster::kCatFingerprintAttr, B_UINT32_TYPE,
			0, &fFingerprint, sizeof(uint32));
	}
}


status_t
DefaultCatalog::Flatten(BDataIO *dataIO)
{
	UpdateFingerprint();
		// make sure we have the correct fingerprint before we flatten it

	status_t res;
	BMessage archive;
	int32 count = fCatMap.Size();
	res = archive.AddString("class", "DefaultCatalog");
	if (res == B_OK)
		res = archive.AddInt32("c:sz", count);
	if (res == B_OK)
		res = archive.AddInt16("c:ver", kCatArchiveVersion);
	if (res == B_OK)
		res = archive.AddString("c:lang", fLanguageName.String());
	if (res == B_OK)
		res = archive.AddString("c:sig", fSignature.String());
	if (res == B_OK)
		res = archive.AddInt32("c:fpr", fFingerprint);
	if (res == B_OK)
		res = archive.Flatten(dataIO);

	CatMap::Iterator iter = fCatMap.GetIterator();
	CatMap::Entry entry;
	while (res == B_OK && iter.HasNext()) {
		entry = iter.Next();
		archive.MakeEmpty();
		res = archive.AddString("c:ostr", entry.key.fString.String());
		if (res == B_OK)
			res = archive.AddString("c:ctxt", entry.key.fContext.String());
		if (res == B_OK)
			res = archive.AddString("c:comt", entry.key.fComment.String());
		if (res == B_OK)
			res = archive.AddInt32("c:hash", entry.key.fHashVal);
		if (res == B_OK)
			res = archive.AddString("c:tstr", entry.value.String());
		if (res == B_OK)
			res = archive.Flatten(dataIO);
	}

	return res;
}


/*!	Reads a catalog in either format. \a data has to be aligned. */
status_t
DefaultCatalog::_ReadData(const void *data, size_t size)
{
	if (FlatCatalogReader::IsFlatCatalog(data, size))
		return _ReadFlat(data, size);

	BMemoryIO memIO(data, size);
	return Unflatten(&memIO);
}


/*!	Fills the hash map from a flat catalog. (A program that only wants the
	translations gets a FlatCatalog instead, see Instantiate().)
*/
status_t
DefaultCatalog::_ReadFlat(const void *data, size_t size)
{
	fCatMap.Clear();

	FlatCatalogReader reader;
	status_t status = reader.SetTo(data, size);
	if (status != B_OK)
		return status;

	if (reader.Fingerprint() != 0 && fFingerprint != 0
		&& reader.Fingerprint() != fFingerprint) {
		return B_MISMATCHED_VALUES;
	}

	fLanguageName = reader.Language();
	fSignature = reader.Signature();
	fFingerprint = reader.Fingerprint();

	for (int32 i = 0; status == B_OK && i < reader.CountItems(); i++) {
		CatKey key;
		const char *string;
		const char *context;
		const char *comment;
		const char *translation;
		reader.GetItemAt(i, key.fHashVal, string, context, comment,
			translation);
		key.fString = string;
		key.fContext = context;
		key.fComment = comment;
		status = fCatMap.Put(key, translation);
	}
	return status;
}


status_t
DefaultCatalog::Unflatten(BDataIO *dataIO)
{
	fCatMap.Clear();
	int32 count = 0;
	int16 version;
	BMessage archiveMsg;
	status_t res = archiveMsg.Unflatten(dataIO);

	if (res == B_OK) {
		res = archiveMsg.FindInt16("c:ver", &version)
			|| archiveMsg.FindInt32("c:sz", &count);
	}
	if (res == B_OK) {
		fLanguageName = archiveMsg.FindString("c:lang");
		fSignature = archiveMsg.FindString("c:sig");
		uint32 foundFingerprint = archiveMsg.FindInt32("c:fpr");

		// if a specific fingerprint has been requested and the catalog does in
		// fact have a fingerprint, both are compared. If they mismatch, we do
		// not accept this catalog:
		if (foundFingerprint != 0 && fFingerprint != 0
			&& foundFingerprint != fFingerprint) {
			res = B_MISMATCHED_VALUES;
		} else
			fFingerprint = foundFingerprint;
	}

	if (res == B_OK && count > 0) {
		CatKey key;
		const char *keyStr;
		const char *keyCtx;
		const char *keyCmt;
		const char *translated;

		// fCatMap.resize(count);
			// There is no resize method in Haiku's HashMap to preallocate
			// memory.
		for (int i=0; res == B_OK && i < count; ++i) {
			res = archiveMsg.Unflatten(dataIO);
			if (res == B_OK)
				res = archiveMsg.FindString("c:ostr", &keyStr);
			if (res == B_OK)
				res = archiveMsg.FindString("c:ctxt", &keyCtx);
			if (res == B_OK)
				res = archiveMsg.FindString("c:comt", &keyCmt);
			if (res == B_OK)
				res = archiveMsg.FindInt32("c:hash", (int32*)&key.fHashVal);
			if (res == B_OK)
				res = archiveMsg.FindString("c:tstr", &translated);
			if (res == B_OK) {
				key.fString = keyStr;
				key.fContext = keyCtx;
				key.fComment = keyCmt;
				fCatMap.Put(key, translated);
			}
		}
		uint32 checkFP = ComputeFingerprint();
		if (fFingerprint != checkFP)
			return B_BAD_DATA;
	}
	return res;
}


/*!	Makes a catalog, of the class that fits the format, of a file's or
	resource's data. For a file \a path and \a file are given, and \a data may
	be just its start (which has to be enough to tell the format).
*/
status_t
DefaultCatalog::_MakeCatalog(const void *data, size_t dataSize, size_t size,
	const char *path, BFile *file, const char *signature, const char *language,
	uint32 fingerprint, BCatalogData *&_catalog)
{
	if (FlatCatalogReader::IsFlatCatalog(data, dataSize)) {
		if (dataSize == size)
			return FlatCatalog::Load(data, size, fingerprint, _catalog);
		return FlatCatalog::Load(*file, size, fingerprint, _catalog);
	}

	BStackOrHeapArray<char, 0> buffer(dataSize == size ? 0 : size);
	if (dataSize != size) {
		if (!buffer.IsValid())
			return B_NO_MEMORY;
		memcpy(buffer, data, dataSize);
		ssize_t bytesRead = file->ReadAt(dataSize, buffer + dataSize,
			size - dataSize);
		if (bytesRead < 0)
			return bytesRead;
		if ((size_t)bytesRead != size - dataSize)
			return B_BAD_DATA;
		data = buffer;
	}

	DefaultCatalog *catalog
		= new(std::nothrow) DefaultCatalog(path, signature, language);
	if (catalog == NULL)
		return B_NO_MEMORY;
	catalog->fFingerprint = fingerprint;

	status_t status = catalog->_ReadData(data, size);
	if (status != B_OK) {
		delete catalog;
		return status;
	}

	// (see ReadFromFile())
	if (file != NULL)
		catalog->UpdateAttributes(*file);

	_catalog = catalog;
	return B_OK;
}


status_t
DefaultCatalog::_LoadFile(const char *path, const char *signature,
	const char *language, uint32 fingerprint, BCatalogData *&_catalog)
{
	BFile file;
	if (file.SetTo(path, B_READ_ONLY) != B_OK)
		return B_ENTRY_NOT_FOUND;

	off_t size;
	status_t status = file.GetSize(&size);
	if (status != B_OK)
		return status;
	if (size > INT32_MAX)
		return B_BAD_DATA;

	// Many catalogs are not larger than this.
	uint32 start[B_PAGE_SIZE / sizeof(uint32)];
	const size_t toRead = min(size, (off_t)sizeof(start));
	ssize_t bytesRead = file.ReadAt(0, start, toRead);
	if (bytesRead < 0)
		return bytesRead;
	if ((size_t)bytesRead != toRead)
		return B_BAD_DATA;

	return _MakeCatalog(start, toRead, size, path, &file, signature, language,
		fingerprint, _catalog);
}


status_t
DefaultCatalog::_LoadResource(const entry_ref &appOrAddOnRef,
	const char *signature, const char *language, uint32 fingerprint,
	BCatalogData *&_catalog)
{
	BFile file;
	if (file.SetTo(&appOrAddOnRef, B_READ_ONLY) != B_OK)
		return B_ENTRY_NOT_FOUND;

	BResources resources;
	status_t status = resources.SetTo(&file);
	if (status != B_OK)
		return status;

	size_t size;
	const void *data = resources.LoadResource('CADA', language, &size);
	if (data == NULL)
		return B_NAME_NOT_FOUND;

	return _MakeCatalog(data, size, size, "", NULL, signature, language,
		fingerprint, _catalog);
}


/*!	Loads the catalog the constructor for the same parameters would, but for one
	that can be shared returns an object without a copy of its strings.
*/
BCatalogData *
DefaultCatalog::Instantiate(const entry_ref &catalogOwner, const char *language,
	uint32 fingerprint)
{
	DefaultCatalog owner(NULL, "", language);
	owner.SetSignature(catalogOwner);
	const BString &signature = owner.fSignature;

	// search for catalog living in sub-folder of app's folder:
	node_ref nref;
	nref.device = catalogOwner.device;
	nref.node = catalogOwner.directory;
	BDirectory appDir(&nref);
	BString catalogName("locale/");
	catalogName << kCatFolder
		<< "/" << signature
		<< "/" << language
		<< kCatExtension;
	BPath catalogPath(&appDir, catalogName.String());

	BCatalogData *catalog = NULL;
	if (_LoadFile(catalogPath.Path(), signature.String(), language, fingerprint,
			catalog) == B_OK) {
		return catalog;
	}

	catalog = _LoadFromStandardLocations(signature.String(), language,
		fingerprint);
	if (catalog != NULL)
		return catalog;

	// give lowest priority to catalog embedded as resource in application
	// executable, so they can be overridden easily.
	if (_LoadResource(catalogOwner, signature.String(), language, fingerprint,
			catalog) == B_OK) {
		return catalog;
	}
	return NULL;
}


BCatalogData *
DefaultCatalog::LoadFromStandardLocations(const char *signature,
	const char *language)
{
	return _LoadFromStandardLocations(signature, language, 0);
}


BCatalogData *
DefaultCatalog::_LoadFromStandardLocations(const char *signature,
	const char *language, uint32 fingerprint)
{
	for (size_t i = 0; i < B_COUNT_OF(kDataDirectories); i++) {
		BString path;
		BCatalogData *catalog;
		if (get_catalog_path(kDataDirectories[i], signature, language, path)
			&& _LoadFile(path.String(), signature, language, fingerprint,
				catalog) == B_OK) {
			return catalog;
		}
	}
	return NULL;
}


BCatalogData *
DefaultCatalog::Create(const char *signature, const char *language)
{
	DefaultCatalog *catalog
		= new(std::nothrow) DefaultCatalog("", signature, language);
	if (catalog && catalog->InitCheck() != B_OK) {
		delete catalog;
		return NULL;
	}
	return catalog;
}


} // namespace BPrivate


extern "C" status_t
default_catalog_get_available_languages(BMessage* availableLanguages,
	const char* sigPattern, const char* langPattern, int32 fingerprint)
{
	if (availableLanguages == NULL || sigPattern == NULL)
		return B_BAD_DATA;

	app_info appInfo;
	be_app->GetAppInfo(&appInfo);
	node_ref nref;
	nref.device = appInfo.ref.device;
	nref.node = appInfo.ref.directory;
	BDirectory appDir(&nref);
	BString catalogName("locale/");
	catalogName << kCatFolder
		<< "/" << sigPattern ;
	BPath catalogPath(&appDir, catalogName.String());
	BEntry file(catalogPath.Path());
	BDirectory dir(&file);

	char fileName[B_FILE_NAME_LENGTH];
	while(dir.GetNextEntry(&file) == B_OK) {
		file.GetName(fileName);
		BString langName(fileName);
		langName.Replace(kCatExtension, "", 1);
		availableLanguages->AddString("language", langName);
	}

	// search in data folders

	for (size_t i = 0; i < B_COUNT_OF(BPrivate::kDataDirectories); i++) {
		BPath path;
		if (find_directory(BPrivate::kDataDirectories[i], &path) == B_OK) {
			catalogName = BString("locale/")
				<< kCatFolder
				<< "/" << sigPattern;

			BPath catalogPath(path.Path(), catalogName.String());
			BEntry file(catalogPath.Path());
			BDirectory dir(&file);

			char fileName[B_FILE_NAME_LENGTH];
			while(dir.GetNextEntry(&file) == B_OK) {
				file.GetName(fileName);
				BString langName(fileName);
				langName.Replace(kCatExtension, "", 1);
				availableLanguages->AddString("language", langName);
			}
		}
	}

	return B_OK;
}
