/*
 * Distributed under the terms of the MIT License.
 */


#include <DataIO.h>
#include <package/hpkg/ErrorOutput.h>
#include <package/hpkg/PackageFileHeapReader.h>

#include <stdio.h>
#include <string.h>


using BPackageKit::BHPKG::BErrorOutput;
using BPackageKit::BHPKG::BPrivate::PackageFileHeapReader;


#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "line %d: %s failed\n", __LINE__, #condition); \
		return 1; \
	} \
} while (false)


struct TestFile : BMemoryIO {
	TestFile(void* data, size_t size)
		:
		BMemoryIO(data, size),
		reads(0),
		fail(false)
	{
	}

	virtual ssize_t ReadAt(off_t offset, void* buffer, size_t size)
	{
		reads++;
		if (fail) {
			// Even a failed read may have overwritten the old chunk.
			memset(buffer, 0xff, size);
			return B_IO_ERROR;
		}
		return BMemoryIO::ReadAt(offset, buffer, size);
	}

	int		reads;
	bool	fail;
};


struct TestErrorOutput : BErrorOutput {
	virtual void PrintErrorVarArgs(const char*, va_list)
	{
		errors++;
	}

	int errors;
};


int
main()
{
	const size_t kChunk = PackageFileHeapReader::kChunkSize;
	const size_t kSize = kChunk + 17;
	static uint8 data[kSize];
	static uint8 otherData[kSize];
	memset(data, 1, kChunk);
	memset(data + kChunk, 2, kSize - kChunk);
	memset(otherData, 3, kSize);

	TestFile file(data, kSize);
	TestFile other(otherData, kSize);
	TestErrorOutput output;
	output.errors = 0;
	PackageFileHeapReader reader(&output, &file, 0, kSize, kSize, NULL);
	CHECK(reader.Init() == B_OK);
	uint8 bytes[32];
	CHECK(reader.ReadData(7, bytes, 1) == B_OK && bytes[0] == 1);
	CHECK(reader.ReadData(0, bytes, 1) == B_OK && bytes[0] == 1);
	CHECK(file.reads == 1);

	// Cross into the short final chunk, then reuse its last byte.
	CHECK(reader.ReadData(kSize - sizeof(bytes), bytes, sizeof(bytes)) == B_OK);
	CHECK(memcmp(bytes, data + kSize - sizeof(bytes), sizeof(bytes)) == 0);
	CHECK(reader.ReadData(kSize - 1, bytes, 1) == B_OK && bytes[0] == 2);
	CHECK(reader.ReadData(kSize - 1, bytes, 2) == B_BAD_VALUE);
	CHECK(file.reads == 2);

	file.fail = true;
	CHECK(reader.ReadData(0, bytes, 1) == B_IO_ERROR);
	CHECK(file.reads == 3 && output.errors == 1);
	file.fail = false;
	CHECK(reader.ReadData(kChunk, bytes, 1) == B_OK && bytes[0] == 2);
	CHECK(file.reads == 4);
	CHECK(reader.ReadData(0, bytes, 1) == B_OK && bytes[0] == 1);
	CHECK(file.reads == 5);

	PackageFileHeapReader* clone = reader.Clone();
	CHECK(clone != NULL);
	CHECK(clone->ReadData(0, bytes, 1) == B_OK && bytes[0] == 1);
	CHECK(file.reads == 6);
	reader.SetFile(&other);
	CHECK(reader.ReadData(0, bytes, 1) == B_OK && bytes[0] == 3);
	CHECK(clone->ReadData(0, bytes, 1) == B_OK && bytes[0] == 1);
	delete clone;
	CHECK(file.reads == 6 && other.reads == 1);
	puts("Boot package chunk reuse, bounds, failed I/O and file changes OK");
	return 0;
}
