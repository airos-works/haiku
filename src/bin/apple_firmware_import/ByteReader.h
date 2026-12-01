/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef BYTE_READER_H
#define BYTE_READER_H


/*	Where the importer reads from: a disk, a partition of it, a file on its
	FAT file system, an archive in that file. Reading is all there is: nothing
	in this program can write to what it reads.

	This code and everything else here but the program's main file is plain
	C++ without the system's headers, so that the test (test/run.sh) builds
	and runs it on the build host. */


#include <stddef.h>
#include <stdint.h>


class ByteReader {
public:
	virtual						~ByteReader() {}

	/*!	Reads exactly \a size bytes at \a offset; false if that fails. */
	virtual	bool				ReadAt(uint64_t offset, void* buffer,
									size_t size) = 0;
	virtual	uint64_t			Size() const = 0;
};


/*!	A file or a device, opened by the caller for reading. A device is read
	in whole blocks.
*/
class FileReader : public ByteReader {
public:
								FileReader(int fd, uint32_t blockSize,
									uint64_t size);

	virtual	bool				ReadAt(uint64_t offset, void* buffer,
									size_t size);
	virtual	uint64_t			Size() const { return fSize; }

			uint32_t			BlockSize() const { return fBlockSize; }

private:
			bool				_Read(uint64_t offset, void* buffer,
									size_t size);

private:
			int					fFD;
			uint32_t			fBlockSize;
			uint64_t			fSize;
};


/*!	A part of another reader: a partition. */
class SubReader : public ByteReader {
public:
								SubReader(ByteReader& parent, uint64_t offset,
									uint64_t size);

	virtual	bool				ReadAt(uint64_t offset, void* buffer,
									size_t size);
	virtual	uint64_t			Size() const { return fSize; }

private:
			ByteReader&			fParent;
			uint64_t			fOffset;
			uint64_t			fSize;
};


/*!	Memory of the caller's. */
class MemoryReader : public ByteReader {
public:
								MemoryReader(const void* data, size_t size);

	virtual	bool				ReadAt(uint64_t offset, void* buffer,
									size_t size);
	virtual	uint64_t			Size() const { return fSize; }

private:
			const uint8_t*		fData;
			size_t				fSize;
};


uint32_t crc32_of(const void* data, size_t size, uint32_t crc = 0);


static inline uint16_t
read_le16(const uint8_t* bytes)
{
	return bytes[0] | (bytes[1] << 8);
}


static inline uint32_t
read_le32(const uint8_t* bytes)
{
	return bytes[0] | (bytes[1] << 8) | (bytes[2] << 16)
		| ((uint32_t)bytes[3] << 24);
}


static inline uint64_t
read_le64(const uint8_t* bytes)
{
	return read_le32(bytes) | ((uint64_t)read_le32(bytes + 4) << 32);
}


static inline uint32_t
read_be32(const uint8_t* bytes)
{
	return ((uint32_t)bytes[0] << 24) | (bytes[1] << 16) | (bytes[2] << 8)
		| bytes[3];
}


#endif	// BYTE_READER_H
