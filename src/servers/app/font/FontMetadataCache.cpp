/*
 * Distributed under the terms of the MIT License.
 */


#include "FontMetadataCache.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>


// Local, disposable data. Bump the version if the layout or the interpretation
// of any of the cached metrics changes.
static const uint32 kVersion = 'FMC1';
static const size_t kMaxEntries = 4096;


static uint32
checksum(const void* data, size_t size)
{
	const uint8* bytes = (const uint8*)data;
	uint32 hash = 2166136261U;
	while (size-- > 0)
		hash = (hash ^ *bytes++) * 16777619U;
	return hash;
}


FontMetadataCache::FontMetadataCache(FT_Library library, const BPath& cachePath)
	:
	fPath(cachePath),
	fEntries(NULL),
	fCount(0),
	fHits(0)
{
	if (fPath.InitCheck() != B_OK
		|| find_directory(B_SYSTEM_FONTS_DIRECTORY, &fFonts) != B_OK
		|| find_directory(B_SYSTEM_PACKAGES_DIRECTORY, &fPackages) != B_OK) {
		fPath.Unset();
		return;
	}

	fNext.SetBlockSize(64 * 1024);
	fHeader.version = kVersion;
	FT_Library_Version(library, &fHeader.major, &fHeader.minor, &fHeader.patch);

	BFile file(fPath.Path(), B_READ_ONLY | O_NOFOLLOW | O_NONBLOCK);
	Header header;
	off_t size;
	if (!file.IsFile() || file.GetSize(&size) != B_OK
		|| size <= (off_t)sizeof(header)
		|| size > (off_t)(sizeof(header) + kMaxEntries * sizeof(Entry))
		|| file.ReadExactly(&header, sizeof(header)) != B_OK
		|| header.version != kVersion || header.major != fHeader.major
		|| header.minor != fHeader.minor || header.patch != fHeader.patch)
		return;

	size -= sizeof(header);
	if (size % sizeof(Entry) != 0)
		return;
	fEntries = (Entry*)malloc(size);
	if (fEntries == NULL || file.ReadExactly(fEntries, size) != B_OK
		|| checksum(fEntries, size) != header.checksum)
		return;

	fCount = size / sizeof(Entry);
	qsort(fEntries, fCount, sizeof(Entry), _Compare);
}


FontMetadataCache::~FontMetadataCache()
{
	free(fEntries);
}


bool
FontMetadataCache::GetKey(const BEntry& file, const char* path,
	const struct stat& font, Key& key) const
{
	if (fPath.InitCheck() != B_OK || !S_ISREG(font.st_mode))
		return false;

	const size_t length = strlen(fFonts.Path());
	if (strncmp(path, fFonts.Path(), length) != 0 || path[length] != '/')
		return false;

	// Only cache files in read-only system packages. A package can be
	// replaced without changing its name or the dates of its contents.
	memset(&key, 0, sizeof(key));
	if (strlcpy(key.path, path + length + 1, sizeof(key.path)) >= sizeof(key.path))
		return false;
	BNode node(&file);
	ssize_t bytes = node.ReadAttr("SYS:PACKAGE_FILE", B_STRING_TYPE, 0,
		key.package, sizeof(key.package));
	if (bytes <= 1 || bytes > (ssize_t)sizeof(key.package)
		|| key.package[bytes - 1] != '\0' || strchr(key.package, '/') != NULL)
		return false;

	BPath package(fPackages.Path(), key.package);
	struct stat st;
	if (package.InitCheck() != B_OK || lstat(package.Path(), &st) != 0
		|| !S_ISREG(st.st_mode))
		return false;

	key.inode = st.st_ino;
	key.size = st.st_size;
	key.modified = st.st_mtim;
	key.changed = st.st_ctim;
	key.fontSize = font.st_size;
	key.fontModified = font.st_mtim;
	return true;
}


const FontStyleInfo*
FontMetadataCache::Find(const Key& key)
{
	if (fCount == 0)
		return NULL;

	const Entry* entry = (const Entry*)bsearch(&key, fEntries, fCount,
		sizeof(Entry), _Compare);
	if (entry == NULL)
		return NULL;

	const FontStyleInfo& info = entry->info;
	if (info.family[0] == '\0' || info.family[B_FONT_FAMILY_LENGTH] != '\0'
		|| info.style[0] == '\0' || info.style[B_FONT_STYLE_LENGTH] != '\0'
		|| !isfinite(info.height.ascent) || !isfinite(info.height.descent)
		|| !isfinite(info.height.leading) || info.tunedCount < 0
		|| info.scalable != 1 || info.fixedWidth > 1 || info.hasKerning > 1
		|| info.fullAndHalfFixed > 1)
		return NULL;

	fHits++;
	return &info;
}


void
FontMetadataCache::Add(const Key& key, const FontStyleInfo& info)
{
	if (fPath.InitCheck() != B_OK
		|| fNext.BufferLength() >= kMaxEntries * sizeof(Entry))
		return;

	Entry entry = {};
	entry.key = key;
	entry.info = info;
	if (fNext.WriteExactly(&entry, sizeof(entry)) != B_OK)
		fPath.Unset();
}


void
FontMetadataCache::Save()
{
	size_t size = fNext.BufferLength();
	if (fPath.InitCheck() != B_OK || size == 0
		|| (fHits == fCount && size == fCount * sizeof(Entry)))
		return;

	// A partial write must not replace a usable cache.
	char temporary[B_PATH_NAME_LENGTH];
	int length = snprintf(temporary, sizeof(temporary), "%s.XXXXXX", fPath.Path());
	if (length < 0 || (size_t)length >= sizeof(temporary))
		return;
	int fd = mkstemp(temporary);
	if (fd < 0)
		return;

	fHeader.checksum = checksum(fNext.Buffer(), size);
	bool complete = write(fd, &fHeader, sizeof(fHeader)) == sizeof(fHeader)
		&& write(fd, fNext.Buffer(), size) == (ssize_t)size;
	if (close(fd) != 0 || !complete || rename(temporary, fPath.Path()) != 0)
		unlink(temporary);
}


/*static*/ int
FontMetadataCache::_Compare(const void* a, const void* b)
{
	// The zero-filled key is the first member of each entry.
	return memcmp(a, b, sizeof(Key));
}
