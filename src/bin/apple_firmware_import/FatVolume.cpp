/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "FatVolume.h"

#include <ctype.h>
#include <string.h>


static const uint32_t kEntrySize = 32;
static const uint8_t kAttributeVolume = 0x08;
static const uint8_t kAttributeDirectory = 0x10;
static const uint8_t kAttributeLongName = 0x0f;
static const uint32_t kMaxDirectorySize = 4 * 1024 * 1024;
static const uint32_t kFatWindowSize = 64 * 1024;


class FatVolume::File : public ByteReader {
public:
	File(FatVolume& volume, uint32_t size)
		:
		fVolume(volume),
		fSize(size)
	{
	}

	virtual bool ReadAt(uint64_t offset, void* _buffer, size_t size)
	{
		uint8_t* buffer = (uint8_t*)_buffer;
		if (offset > fSize || size > fSize - offset)
			return false;

		const uint32_t clusterSize = fVolume.fClusterSize;
		while (size > 0) {
			size_t index = offset / clusterSize;
			uint32_t inCluster = offset % clusterSize;
			if (index >= fClusters.size())
				return false;

			// clusters that follow each other on the disk are read at once
			size_t run = 1;
			while (index + run < fClusters.size()
				&& fClusters[index + run] == fClusters[index] + run
				&& (uint64_t)run * clusterSize - inCluster < size) {
				run++;
			}
			uint64_t available = (uint64_t)run * clusterSize - inCluster;
			size_t toRead = available < size ? (size_t)available : size;

			if (!fVolume.fPartition.ReadAt(
					fVolume._ClusterOffset(fClusters[index]) + inCluster,
					buffer, toRead)) {
				return false;
			}
			offset += toRead;
			buffer += toRead;
			size -= toRead;
		}
		return true;
	}

	virtual uint64_t Size() const
	{
		return fSize;
	}

	std::vector<uint32_t>	fClusters;

private:
	FatVolume&				fVolume;
	uint32_t				fSize;
};


//	#pragma mark -


static bool
is_power_of_two(uint32_t value)
{
	return value != 0 && (value & (value - 1)) == 0;
}


static bool
same_name(const std::string& a, const char* b, size_t length)
{
	if (a.length() != length)
		return false;
	for (size_t i = 0; i < length; i++) {
		if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]))
			return false;
	}
	return true;
}


static void
append_utf8(std::string& string, uint32_t c)
{
	if (c < 0x80)
		string += (char)c;
	else if (c < 0x800) {
		string += (char)(0xc0 | (c >> 6));
		string += (char)(0x80 | (c & 0x3f));
	} else if (c < 0x10000) {
		string += (char)(0xe0 | (c >> 12));
		string += (char)(0x80 | ((c >> 6) & 0x3f));
		string += (char)(0x80 | (c & 0x3f));
	} else {
		string += (char)(0xf0 | (c >> 18));
		string += (char)(0x80 | ((c >> 12) & 0x3f));
		string += (char)(0x80 | ((c >> 6) & 0x3f));
		string += (char)(0x80 | (c & 0x3f));
	}
}


static std::string
long_name(const std::vector<uint16_t>& units)
{
	std::string name;
	for (size_t i = 0; i < units.size() && units[i] != 0; i++) {
		uint32_t c = units[i];
		if (c >= 0xd800 && c < 0xdc00 && i + 1 < units.size()
			&& units[i + 1] >= 0xdc00 && units[i + 1] < 0xe000) {
			c = 0x10000 + ((c - 0xd800) << 10) + (units[i + 1] - 0xdc00);
			i++;
		}
		append_utf8(name, c);
	}
	return name;
}


static std::string
short_name(const uint8_t* entry)
{
	std::string name;
	int length = 8;
	while (length > 0 && entry[length - 1] == ' ')
		length--;
	for (int i = 0; i < length; i++) {
		uint8_t c = entry[i];
		if (i == 0 && c == 0x05)
			c = 0xe5;
		if ((entry[12] & 0x08) != 0)
			c = tolower(c);
		name += c < 0x80 ? (char)c : '?';
	}

	length = 3;
	while (length > 0 && entry[8 + length - 1] == ' ')
		length--;
	if (length > 0)
		name += '.';
	for (int i = 0; i < length; i++) {
		uint8_t c = entry[8 + i];
		if ((entry[12] & 0x10) != 0)
			c = tolower(c);
		name += c < 0x80 ? (char)c : '?';
	}
	return name;
}


static uint8_t
short_name_checksum(const uint8_t* entry)
{
	uint8_t sum = 0;
	for (int i = 0; i < 11; i++)
		sum = ((sum & 1) << 7) + (sum >> 1) + entry[i];
	return sum;
}


//	#pragma mark -


FatVolume::FatVolume(ByteReader& partition)
	:
	fPartition(partition),
	fBits(0),
	fBytesPerSector(0),
	fClusterSize(0),
	fFatOffset(0),
	fFatSize(0),
	fRootOffset(0),
	fRootEntries(0),
	fRootCluster(0),
	fDataOffset(0),
	fClusterCount(0),
	fFatWindowOffset(0)
{
}


bool
FatVolume::Mount()
{
	uint8_t boot[512];
	if (!fPartition.ReadAt(0, boot, sizeof(boot)))
		return false;
	if (boot[510] != 0x55 || boot[511] != 0xaa)
		return false;

	uint32_t bytesPerSector = read_le16(boot + 11);
	uint32_t sectorsPerCluster = boot[13];
	uint32_t reservedSectors = read_le16(boot + 14);
	uint32_t fatCount = boot[16];
	uint32_t rootEntries = read_le16(boot + 17);
	uint64_t totalSectors = read_le16(boot + 19);
	uint64_t fatSectors = read_le16(boot + 22);
	if (totalSectors == 0)
		totalSectors = read_le32(boot + 32);
	if (fatSectors == 0)
		fatSectors = read_le32(boot + 36);

	if (bytesPerSector < 512 || bytesPerSector > 4096
		|| !is_power_of_two(bytesPerSector)
		|| !is_power_of_two(sectorsPerCluster) || reservedSectors == 0
		|| fatCount == 0 || fatSectors == 0 || totalSectors == 0) {
		return false;
	}

	uint64_t rootSectors
		= ((uint64_t)rootEntries * kEntrySize + bytesPerSector - 1)
			/ bytesPerSector;
	uint64_t firstDataSector = reservedSectors + fatCount * fatSectors
		+ rootSectors;
	if (firstDataSector >= totalSectors
		|| totalSectors * bytesPerSector > fPartition.Size()) {
		return false;
	}
	uint64_t clusterCount = (totalSectors - firstDataSector)
		/ sectorsPerCluster;
	if (clusterCount == 0 || clusterCount > 0x0ffffff5)
		return false;

	if (clusterCount < 4085)
		fBits = 12;
	else if (clusterCount < 65525)
		fBits = 16;
	else
		fBits = 32;

	fBytesPerSector = bytesPerSector;
	fClusterSize = bytesPerSector * sectorsPerCluster;
	fFatOffset = (uint64_t)reservedSectors * bytesPerSector;
	fFatSize = fatSectors * bytesPerSector;
	fRootOffset = (reservedSectors + fatCount * fatSectors) * bytesPerSector;
	fDataOffset = firstDataSector * bytesPerSector;
	fClusterCount = (uint32_t)clusterCount;
	fRootEntries = rootEntries;

	// the table has to have an entry for every cluster
	uint64_t fatEntries = fBits == 12
		? fFatSize * 2 / 3 : fFatSize / (fBits / 8);
	if (fatEntries < clusterCount + 2)
		return false;

	if (fBits == 32) {
		fRootCluster = read_le32(boot + 44);
		if (rootEntries != 0 || !_IsCluster(fRootCluster))
			return false;
	} else if (rootEntries == 0)
		return false;

	return true;
}


bool
FatVolume::_IsCluster(uint32_t cluster) const
{
	return cluster >= 2 && cluster - 2 < fClusterCount;
}


uint64_t
FatVolume::_ClusterOffset(uint32_t cluster) const
{
	return fDataOffset + (uint64_t)(cluster - 2) * fClusterSize;
}


/*!	The cluster after \a cluster in its chain, 0 if it is the last. */
bool
FatVolume::_NextCluster(uint32_t cluster, uint32_t& next)
{
	uint64_t offset;
	if (fBits == 12)
		offset = cluster + cluster / 2;
	else
		offset = (uint64_t)cluster * (fBits / 8);

	uint8_t bytes[4] = {};
	uint32_t count = fBits == 32 ? 4 : 2;
	for (uint32_t i = 0; i < count; i++) {
		uint64_t at = offset + i;
		if (at >= fFatSize)
			return false;
		if (fFatWindow.empty() || at < fFatWindowOffset
			|| at >= fFatWindowOffset + fFatWindow.size()) {
			uint64_t start = at - at % kFatWindowSize;
			uint64_t size = fFatSize - start;
			if (size > kFatWindowSize)
				size = kFatWindowSize;
			fFatWindow.resize(size);
			fFatWindowOffset = start;
			if (!fPartition.ReadAt(fFatOffset + start, fFatWindow.data(),
					size)) {
				fFatWindow.clear();
				return false;
			}
		}
		bytes[i] = fFatWindow[at - fFatWindowOffset];
	}

	uint32_t value;
	uint32_t endOfChain;
	if (fBits == 12) {
		value = read_le16(bytes);
		value = (cluster & 1) != 0 ? value >> 4 : value & 0xfff;
		endOfChain = 0xff8;
	} else if (fBits == 16) {
		value = read_le16(bytes);
		endOfChain = 0xfff8;
	} else {
		value = read_le32(bytes) & 0x0fffffff;
		endOfChain = 0x0ffffff8;
	}

	if (value >= endOfChain) {
		next = 0;
		return true;
	}
	if (!_IsCluster(value))
		return false;
			// free, reserved or marked bad: not part of a file
	next = value;
	return true;
}


/*!	The clusters of a file or directory, at most \a maxClusters of them
	(what follows is left out).
*/
bool
FatVolume::_ClusterChain(uint32_t first, uint32_t maxClusters,
	std::vector<uint32_t>& chain)
{
	chain.clear();
	uint32_t cluster = first;
	while (cluster != 0 && chain.size() < maxClusters) {
		if (!_IsCluster(cluster))
			return false;
		chain.push_back(cluster);
		if (!_NextCluster(cluster, cluster))
			return false;
	}
	return true;
}


bool
FatVolume::ReadDirectory(const Entry* directory, std::vector<Entry>& entries)
{
	entries.clear();
	if (fBits == 0)
		return false;

	std::vector<uint8_t> data;
	if (directory == NULL && fBits != 32) {
		data.resize((size_t)fRootEntries * kEntrySize);
		if (!fPartition.ReadAt(fRootOffset, data.data(), data.size()))
			return false;
	} else {
		uint32_t maxClusters = kMaxDirectorySize / fClusterSize;
		if (maxClusters == 0)
			maxClusters = 1;
		std::vector<uint32_t> chain;
		if (!_ClusterChain(directory == NULL ? fRootCluster
				: directory->cluster, maxClusters, chain)) {
			return false;
		}
		data.resize(chain.size() * (size_t)fClusterSize);
		for (size_t i = 0; i < chain.size(); i++) {
			if (!fPartition.ReadAt(_ClusterOffset(chain[i]),
					data.data() + i * (size_t)fClusterSize, fClusterSize)) {
				return false;
			}
		}
	}

	// a long name is stored in front of its entry, the last piece first
	std::vector<uint16_t> units;
	int piecesLeft = -1;
	uint8_t checksum = 0;

	for (size_t offset = 0; offset + kEntrySize <= data.size();
			offset += kEntrySize) {
		const uint8_t* raw = data.data() + offset;
		if (raw[0] == 0x00)
			break;
		if (raw[0] == 0xe5) {
			piecesLeft = -1;
			continue;
		}

		uint8_t attributes = raw[11];
		if ((attributes & 0x3f) == kAttributeLongName) {
			uint8_t sequence = raw[0];
			int piece = sequence & 0x3f;
			if ((sequence & 0x40) != 0) {
				if (piece < 1 || piece > 20) {
					piecesLeft = -1;
					continue;
				}
				units.assign((size_t)piece * 13, 0);
				piecesLeft = piece;
				checksum = raw[13];
			}
			if (piecesLeft < 1 || piece != piecesLeft
				|| raw[13] != checksum) {
				piecesLeft = -1;
				continue;
			}

			static const uint8_t kUnitOffsets[13]
				= { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
			for (int i = 0; i < 13; i++) {
				uint16_t unit = read_le16(raw + kUnitOffsets[i]);
				units[(size_t)(piece - 1) * 13 + i]
					= unit == 0xffff ? 0 : unit;
			}
			piecesLeft--;
			continue;
		}

		bool haveLongName = piecesLeft == 0
			&& checksum == short_name_checksum(raw);
		piecesLeft = -1;
		if ((attributes & kAttributeVolume) != 0)
			continue;

		Entry entry;
		entry.name = haveLongName ? long_name(units) : short_name(raw);
		if (entry.name.empty() || entry.name == "." || entry.name == "..")
			continue;
		entry.directory = (attributes & kAttributeDirectory) != 0;
		entry.cluster = read_le16(raw + 26);
		if (fBits == 32)
			entry.cluster |= (uint32_t)read_le16(raw + 20) << 16;
		entry.size = read_le32(raw + 28);
		entry.time = read_le16(raw + 22);
		entry.date = read_le16(raw + 24);
		entries.push_back(entry);
	}
	return true;
}


bool
FatVolume::Lookup(const char* path, Entry& _entry)
{
	Entry current;
	bool atRoot = true;

	while (*path != '\0') {
		while (*path == '/')
			path++;
		size_t length = strcspn(path, "/");
		if (length == 0)
			break;
		if (!atRoot && !current.directory)
			return false;

		std::vector<Entry> entries;
		if (!ReadDirectory(atRoot ? NULL : &current, entries))
			return false;

		bool found = false;
		for (size_t i = 0; i < entries.size() && !found; i++) {
			if (same_name(entries[i].name, path, length)) {
				current = entries[i];
				found = true;
			}
		}
		if (!found)
			return false;
		atRoot = false;
		path += length;
	}

	if (atRoot)
		return false;
	_entry = current;
	return true;
}


ByteReader*
FatVolume::OpenFile(const Entry& entry)
{
	if (fBits == 0 || entry.directory)
		return NULL;

	File* file = new File(*this, entry.size);
	if (entry.size > 0) {
		uint32_t needed = (uint32_t)(((uint64_t)entry.size + fClusterSize - 1)
			/ fClusterSize);
		if (!_ClusterChain(entry.cluster, needed, file->fClusters)
			|| file->fClusters.size() < needed) {
			delete file;
			return NULL;
		}
	}
	return file;
}
