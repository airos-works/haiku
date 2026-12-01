/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef FIRMWARE_ARCHIVE_H
#define FIRMWARE_ARCHIVE_H


#include <stdint.h>

#include <map>
#include <string>
#include <vector>

#include "ByteReader.h"


/*!	The archive of vendor firmware the Asahi Linux installer leaves on the
	EFI system partition of an Apple Silicon Mac: "vendorfw/firmware.tar"
	(names like "brcm/brcmfmac4378b1-pcie.apple,santorini.bin") and the same
	files as "vendorfw/firmware.cpio" (the "newc" format; names with
	"vendorfw/" in front). Files with the same contents are stored once and
	are hard links otherwise, which is most of them.

	The archive is indexed, not unpacked: an entry is where a file's bytes
	are.
*/
class FirmwareArchive {
public:
	struct Entry {
		std::string	name;
			// without "./" and without the cpio's "vendorfw/"
		uint64_t	offset;
		uint64_t	size;
		std::string	link;
			// the name of the entry that has the bytes, for a link
	};

public:
								FirmwareArchive();

	/*!	Reads the headers of all entries. False if this is not a tar or
		cpio archive or it is damaged; Error() says how.
	*/
			bool				Open(ByteReader& reader);

			const char*			Format() const { return fFormat; }
			const std::string&	Error() const { return fError; }
			const std::vector<Entry>& Entries() const { return fEntries; }

			const Entry*		Find(const std::string& name) const;
	/*!	The entry with the contents of \a entry: itself, or what its chain
		of links leads to. NULL if that leads nowhere.
	*/
			const Entry*		Resolve(const Entry& entry) const;

private:
			bool				_OpenTar(ByteReader& reader);
			bool				_OpenCpio(ByteReader& reader);
			bool				_Add(const std::string& name, uint64_t offset,
									uint64_t size, const std::string& link);
			bool				_Fail(const char* format, ...);

private:
			const char*			fFormat;
			std::string			fError;
			std::vector<Entry>	fEntries;
			std::map<std::string, size_t> fIndex;
};


#endif	// FIRMWARE_ARCHIVE_H
