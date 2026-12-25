/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Tests the flat catalog format against the older one.

	Without arguments: writes a catalog in both formats, reads both in every way
	there is, and looks up strings in thousands of damaged copies.

	--installed: reads every catalog below the system's data directory with
	DefaultCatalog (into a hash map) and with BCatalog, as programs do, and
	compares all strings.
*/


#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ByteOrder.h>
#include <Catalog.h>
#include <DataIO.h>
#include <Entry.h>
#include <File.h>
#include <OS.h>

#include <DefaultCatalog.h>
#include <FlatCatalog.h>
#include <HashMapCatalog.h>


using BPrivate::CatKey;
using BPrivate::DefaultCatalog;
using BPrivate::FlatCatalog;
using BPrivate::FlatCatalogReader;
using BPrivate::HashMapCatalog;


#define CHECK(condition) \
	do { \
		if (!(condition)) { \
			printf("FAIL: line %d: %s\n", __LINE__, #condition); \
			exit(1); \
		} \
	} while (false)


static const char* const kSignature = "x-vnd.test-flat_catalog";


static bool
same_string(const char* a, const char* b)
{
	return a == NULL || b == NULL ? a == b : strcmp(a, b) == 0;
}


/*!	Checks that \a catalog gives what \a reference has, for every entry. */
static int32
compare(HashMapCatalog& reference, BCatalogData& catalog)
{
	int32 count = 0;
	HashMapCatalog::CatWalker walker(&reference);
	for (; !walker.AtEnd(); walker.Next(), count++) {
		const CatKey& key = walker.GetKey();
		const char* string = key.fString.String();
		const char* context = key.fContext.String();
		const char* comment = key.fComment.String();
		CHECK(same_string(reference.GetString(string, context, comment),
			catalog.GetString(string, context, comment)));
		CHECK(same_string(reference.GetString(key.fHashVal),
			catalog.GetString(key.fHashVal)));

		// no other context or comment gets this one
		CHECK(same_string(reference.GetString(string, context, "none"),
			catalog.GetString(string, context, "none")));
		CHECK(same_string(reference.GetString(string),
			catalog.GetString(string)));
	}
	CHECK(count == reference.CountItems());
	CHECK(count == catalog.CountItems());
	return count;
}


static void
fill(DefaultCatalog& catalog)
{
	CHECK(catalog.SetRawString(CatKey("string", "context", NULL), "Schnur")
		== B_OK);
	CHECK(catalog.SetRawString(CatKey("string", "context", "comment"),
		"Leine") == B_OK);
	CHECK(catalog.SetRawString(CatKey("string", "other", NULL), "String")
		== B_OK);
	CHECK(catalog.SetRawString(CatKey("string", NULL, NULL), "string")
		== B_OK);
	CHECK(catalog.SetRawString(CatKey("not translated", "context", NULL), "")
		== B_OK);
	CHECK(catalog.SetRawString(CatKey("", "", ""), "nothing") == B_OK);
	CHECK(catalog.SetRawString(CatKey("\xc3\xa4\xe2\x80\xa6", "context", NULL),
		"\xe6\x97\xa5\xe6\x9c\xac\n\t\"%s\"") == B_OK);
	CHECK(catalog.SetRawString(
		CatKey("{0, plural, one{# file} other{# files}}", "context", NULL),
		"{0, plural, one{# Datei} other{# Dateien}}") == B_OK);

	// entries with an ID, one of which is the hash of another entry
	CHECK(catalog.SetString((int32)32, "by ID") == B_OK);
	CHECK(catalog.SetString((int32)CatKey("string", "context", NULL).fHashVal,
		"by hash") == B_OK);

	// Different strings can have the same hash: one letter up counts as much as
	// five in the letter that follows.
	uint32 hash = CatKey("b\1x", "collision", NULL).fHashVal;
	CHECK(CatKey("a\6x", "collision", NULL).fHashVal == hash);
	CHECK(CatKey("c", "collision", NULL).fHashVal != hash);
	CHECK(catalog.SetRawString(CatKey("b\1x", "collision", NULL), "one")
		== B_OK);
	CHECK(catalog.SetRawString(CatKey("a\6x", "collision", NULL), "two")
		== B_OK);

	for (int i = 0; i < 300; i++) {
		char string[32];
		char translation[64];
		snprintf(string, sizeof(string), "string number %d", i);
		snprintf(translation, sizeof(translation), "Zeichenkette Nr. %d", i);
		CHECK(catalog.SetRawString(CatKey(string, "numbers", NULL),
			translation) == B_OK);
	}
}


static ssize_t
read_file(const char* path, char* buffer, size_t size)
{
	BFile file(path, B_READ_ONLY);
	return file.InitCheck() == B_OK ? file.Read(buffer, size) : -1;
}


static void
test_formats(const char* directory)
{
	BString oldPath;
	oldPath << directory << "/old.catalog";
	BString flatPath;
	flatPath << directory << "/flat.catalog";
	BString againPath;
	againPath << directory << "/again.catalog";

	DefaultCatalog catalog(NULL, kSignature, "de");
	fill(catalog);
	CHECK(catalog.WriteToFile(oldPath) == B_OK);
	CHECK(catalog.WriteFlatFile(flatPath) == B_OK);

	// the editor's class reads both
	DefaultCatalog fromOld(NULL, "", "");
	CHECK(fromOld.ReadFromFile(oldPath) == B_OK);
	compare(catalog, fromOld);
	DefaultCatalog fromFlat(NULL, "", "");
	CHECK(fromFlat.ReadFromFile(flatPath) == B_OK);
	int32 count = compare(catalog, fromFlat);

	// writing what was read gives the same file
	CHECK(fromOld.WriteFlatFile(againPath) == B_OK);
	static char data[65536];
	static char again[65536];
	ssize_t size = read_file(flatPath, data, sizeof(data));
	CHECK(size > 0 && size < (ssize_t)sizeof(data));
	CHECK(read_file(againPath, again, sizeof(again)) == size);
	CHECK(memcmp(data, again, size) == 0);

	// the programs' class
	BCatalogData* flat = NULL;
	CHECK(FlatCatalog::Load(data, size, 0, flat) == B_OK);
	compare(catalog, *flat);
	CHECK(flat->SetString("string", "changed") != B_OK);
	CHECK(same_string(flat->GetString("string", "context"), "Schnur"));
	CHECK(flat->GetString("not translated", "context") == NULL);
	CHECK(flat->GetString("missing", "context") == NULL);
	CHECK(same_string(flat->GetString((uint32)32), "by ID"));
	CHECK(same_string(flat->GetString("b\1x", "collision"), "one"));
	CHECK(same_string(flat->GetString("a\6x", "collision"), "two"));
	delete flat;

	// the fingerprint
	FlatCatalogReader reader;
	CHECK(reader.SetTo(data, size) == B_OK);
	CHECK(FlatCatalog::Load(data, size, reader.Fingerprint(), flat) == B_OK);
	delete flat;
	CHECK(FlatCatalog::Load(data, size, reader.Fingerprint() + 1, flat)
		== B_MISMATCHED_VALUES);
	CHECK(strcmp(reader.Signature(), kSignature) == 0);
	CHECK(strcmp(reader.Language(), "de") == 0);

	// a catalog without entries
	DefaultCatalog empty(NULL, kSignature, "de");
	CHECK(empty.WriteFlatFile(flatPath) == B_OK);
	CHECK(fromFlat.ReadFromFile(flatPath) == B_OK);
	CHECK(fromFlat.CountItems() == 0);

	unlink(oldPath);
	unlink(flatPath);
	unlink(againPath);
	printf("both formats: %" B_PRId32 " strings ok\n", count);
}


/*!	Looks up everything in \a data, which is at the end of a page that nothing
	follows. Any read beyond it ends the program.
*/
static bool
use_damaged(const char* data, size_t size, const char* original,
	size_t originalSize)
{
	FlatCatalogReader reader;
	if (reader.SetTo(data, size) != B_OK)
		return false;

	size_t length = strlen(reader.Signature()) + strlen(reader.Language());
	FlatCatalogReader good;
	CHECK(good.SetTo(original, originalSize) == B_OK);
	for (int32 i = 0; i < good.CountItems(); i++) {
		uint32 hash;
		const char* string;
		const char* context;
		const char* comment;
		const char* translation;
		good.GetItemAt(i, hash, string, context, comment, translation);
		translation = reader.Find(hash, string, context, comment);
		if (translation != NULL)
			length += strlen(translation);
	}
	for (int32 i = 0; i < reader.CountItems(); i++) {
		uint32 hash;
		const char* string;
		const char* context;
		const char* comment;
		const char* translation;
		reader.GetItemAt(i, hash, string, context, comment, translation);
		length += strlen(string) + strlen(context) + strlen(comment)
			+ strlen(translation);
	}
	CHECK(length < 100 * 1024 * 1024);
	return true;
}


static void
test_damaged(const char* directory)
{
	BString path;
	path << directory << "/damaged.catalog";
	DefaultCatalog catalog(NULL, kSignature, "de");
	fill(catalog);
	CHECK(catalog.WriteFlatFile(path) == B_OK);
	static uint32 aligned[65536 / 4];
	char* original = (char*)aligned;
	const size_t size = read_file(path, original, sizeof(aligned));
	CHECK(size < sizeof(aligned));

	size_t areaSize = (size + 2 * B_PAGE_SIZE - 1) & ~(B_PAGE_SIZE - 1);
	char* area = (char*)mmap(NULL, areaSize + B_PAGE_SIZE,
		PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(area != MAP_FAILED);
	CHECK(mprotect(area + areaSize, B_PAGE_SIZE, PROT_NONE) == 0);
	char* end = area + areaSize;

	// every length
	for (size_t length = 0; length < size; length++) {
		char* data = end - ((length + 3) & ~3);
		memcpy(data, original, length);
		CHECK(!use_damaged(data, length, original, size));
	}

	// a wrong length that the header agrees with
	int32 accepted = 0;
	for (size_t length = 32; length < size; length += 4) {
		char* data = end - length;
		memcpy(data, original, length);
		((BPrivate::flat_catalog_header*)data)->size
			= B_HOST_TO_LENDIAN_INT32(length);
		if (use_damaged(data, length, original, size))
			accepted++;
	}

	// other bytes, most of them where the numbers are
	const size_t paddedSize = (size + 3) & ~3;
	char* data = end - paddedSize;
	const size_t numbers = sizeof(BPrivate::flat_catalog_header)
		+ catalog.CountItems()
			* (sizeof(uint32) + sizeof(BPrivate::flat_catalog_entry));
	srandom(387);
	const int32 kRounds = 20000;
	for (int32 i = 0; i < kRounds; i++) {
		memcpy(data, original, size);
		int32 changes = 1 + random() % 4;
		for (int32 j = 0; j < changes; j++) {
			size_t range = i % 4 == 0 ? size : i % 4 == 1 ? 32 : numbers;
			data[random() % range] ^= 1 << (random() % 8);
		}
		if (use_damaged(data, size, original, size))
			accepted++;
	}

	munmap(area, areaSize + B_PAGE_SIZE);
	unlink(path);
	printf("damaged: %" B_PRId32 " copies, %" B_PRId32 " of them still "
		"consistent, no access outside\n",
		(int32)(size + (size - 32) / 4 + kRounds), accepted);
}


static int32
compare_installed(const char* directory)
{
	DIR* signatures = opendir(directory);
	if (signatures == NULL) {
		printf("no %s\n", directory);
		return 0;
	}

	int32 catalogs = 0;
	int32 flatCatalogs = 0;
	int64 strings = 0;
	while (dirent* signatureEntry = readdir(signatures)) {
		const char* signature = signatureEntry->d_name;
		if (signature[0] == '.')
			continue;
		BString path;
		path << directory << "/" << signature;
		DIR* languages = opendir(path);
		if (languages == NULL)
			continue;
		while (dirent* entry = readdir(languages)) {
			BString language(entry->d_name);
			if (!language.EndsWith(".catalog"))
				continue;
			language.Truncate(language.Length() - strlen(".catalog"));

			BString file;
			file << path << "/" << entry->d_name;
			DefaultCatalog reference(NULL, "", "");
			if (reference.ReadFromFile(file) != B_OK) {
				printf("FAIL: can't read %s\n", file.String());
				exit(1);
			}
			char start[8];
			if (read_file(file, start, sizeof(start)) == 8
				&& FlatCatalogReader::IsFlatCatalog(start, 8)) {
				flatCatalogs++;
			}

			BCatalog catalog(signature, language);
			CHECK(catalog.CountItems() == reference.CountItems());

			HashMapCatalog::CatWalker walker(&reference);
			for (; !walker.AtEnd(); walker.Next(), strings++) {
				const CatKey& key = walker.GetKey();
				const char* expected = walker.GetValue();
				const char* got = catalog.GetString(key.fString,
					key.fContext, key.fComment);
				// (an entry without translation may be in the catalog of the
				// language this one depends on)
				if (expected[0] != '\0')
					CHECK(strcmp(expected, got) == 0);
			}
			catalogs++;
		}
		closedir(languages);
	}
	closedir(signatures);
	printf("%s: %" B_PRId32 " catalogs, %" B_PRId32 " of them flat, %" B_PRId64
		" strings ok\n", directory, catalogs, flatCatalogs, strings);
	return catalogs;
}


int
main(int argc, char** argv)
{
	disable_debugger(1);
	alarm(300);

	if (argc > 1 && strcmp(argv[1], "--installed") == 0) {
		CHECK(compare_installed("/boot/system/data/locale/catalogs") > 0);
		printf("ok\n");
		return 0;
	}

	char directory[] = "/tmp/flat_catalog_test-XXXXXX";
	CHECK(mkdtemp(directory) != NULL);
	test_formats(directory);
	test_damaged(directory);
	rmdir(directory);
	printf("ok\n");
	return 0;
}
