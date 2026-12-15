/*
 * Distributed under the terms of the MIT License.
 */


#include "FontMetadataCache.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>


#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "line %d: %s failed\n", __LINE__, #condition); \
		return 1; \
	} \
} while (false)


static int
check_cache(FT_Library library, const BPath& path)
{
	FontMetadataCache::Key key = {};
	strcpy(key.path, "ttfonts/Test.ttf");
	strcpy(key.package, "fonts-1-1-any.hpkg");
	key.inode = 42;
	FontMetadataCache::Key other = key;
	strcpy(other.path, "ttfonts/Another.ttf");
	FontStyleInfo info = {};
	strcpy(info.family, "Test");
	strcpy(info.style, "Regular");
	info.scalable = 1;
	info.height.ascent = 0.75f;
	info.glyphCount = 123;

	{
		FontMetadataCache cache(library, path);
		CHECK(cache.Find(key) == NULL);
		cache.Add(key, info);
		info.glyphCount = 456;
		cache.Add(other, info);
		cache.Save();
	}

	struct stat before;
	CHECK(stat(path.Path(), &before) == 0);
	{
		FontMetadataCache cache(library, path);
		const FontStyleInfo* first = cache.Find(key);
		const FontStyleInfo* second = cache.Find(other);
		CHECK(first != NULL && first->glyphCount == 123);
		CHECK(first->height.ascent == 0.75f);
		CHECK(second != NULL && second->glyphCount == 456);

		// Same font path and package name, but replaced or modified.
		FontMetadataCache::Key changed = key;
		changed.inode++;
		CHECK(cache.Find(changed) == NULL);
		changed = key;
		changed.modified.tv_nsec++;
		CHECK(cache.Find(changed) == NULL);
		changed = key;
		changed.fontSize++;
		CHECK(cache.Find(changed) == NULL);

		cache.Add(other, *second);
		cache.Add(key, *first);
		cache.Save();
	}
	struct stat after;
	CHECK(stat(path.Path(), &after) == 0 && before.st_ino == after.st_ino);

	// A removed font must not survive the next scan.
	{
		FontMetadataCache cache(library, path);
		const FontStyleInfo* second = cache.Find(other);
		CHECK(second != NULL);
		cache.Add(other, *second);
		cache.Save();
	}
	{
		FontMetadataCache cache(library, path);
		CHECK(cache.Find(key) == NULL && cache.Find(other) != NULL);
	}

	// Corrupt a record, then truncate the file in the header.
	int fd = open(path.Path(), O_RDWR);
	CHECK(fd >= 0 && lseek(fd, -1, SEEK_END) >= 0);
	CHECK(write(fd, "x", 1) == 1 && close(fd) == 0);
	CHECK(FontMetadataCache(library, path).Find(other) == NULL);
	CHECK(truncate(path.Path(), 5) == 0);
	CHECK(FontMetadataCache(library, path).Find(other) == NULL);
	puts("Font metadata lookup, invalidation and corruption checks passed");
	return 0;
}


int
main()
{
	FT_Library library;
	CHECK(FT_Init_FreeType(&library) == 0);
	char directory[] = "/tmp/font_metadata_cache_test.XXXXXX";
	CHECK(mkdtemp(directory) != NULL);
	BPath path(directory, "cache");
	int result = check_cache(library, path);
	unlink(path.Path());
	rmdir(directory);
	FT_Done_FreeType(library);
	return result;
}
