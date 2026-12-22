/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "PhotoInfo.h"

#include <string.h>

#include <algorithm>


bool
MemorySource::ReadAt(uint64_t offset, void* buffer, size_t size)
{
	if (offset > fSize || size > fSize - offset)
		return false;
	memcpy(buffer, fData + offset, size);
	return true;
}


PhotoInfo::PhotoInfo()
	:
	exposureTime(0),
	aperture(0),
	focalLength(0),
	focalLength35mm(0),
	iso(0),
	exposureBias(0),
	orientation(1),
	previewOffset(0),
	previewSize(0),
	previewWidth(0),
	previewHeight(0)
{
}


bool
PhotoInfo::IsEmpty() const
{
	return make.empty() && model.empty() && dateTaken.empty()
		&& exposureTime == 0 && aperture == 0 && focalLength == 0 && iso == 0;
}


namespace {


// #pragma mark - JPEG


struct JpegFrame {
	int		width;
	int		height;
	int		components;
	bool	viewable;
		// not the lossless kind that raw data is stored in
};


bool
read_jpeg_frame(DataSource& source, uint64_t offset, uint64_t size,
	JpegFrame& frame)
{
	uint8_t head[4];
	if (size < 4 || !source.ReadAt(offset, head, 2) || head[0] != 0xff
		|| head[1] != 0xd8)
		return false;
	uint64_t at = 2;
	for (int i = 0; i < 200 && at + 4 <= size; i++) {
		if (!source.ReadAt(offset + at, head, 4) || head[0] != 0xff)
			return false;
		int marker = head[1];
		if (marker == 0xff) {
			at++;
			continue;
		}
		uint32_t length = (head[2] << 8) | head[3];
		if (length < 2)
			return false;
		if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4
			&& marker != 0xc8 && marker != 0xcc) {
			uint8_t data[6];
			if (!source.ReadAt(offset + at + 4, data, 6))
				return false;
			frame.height = (data[1] << 8) | data[2];
			frame.width = (data[3] << 8) | data[4];
			frame.components = data[5];
			frame.viewable = marker <= 0xc2 && data[0] == 8
				&& (frame.components == 1 || frame.components == 3)
				&& frame.width > 0 && frame.height > 0;
			return true;
		}
		if (marker == 0xda)
			return false;
		at += 2 + length;
	}
	return false;
}


// #pragma mark - TIFF


struct Entry {
	uint16_t	tag;
	uint16_t	type;
	uint32_t	count;
	uint64_t	position;
		// of its value, in the source
};


class TiffReader {
public:
	TiffReader(DataSource& source, uint64_t start, PhotoInfo& info)
		:
		fSource(source),
		fStart(start),
		fInfo(info),
		fBigEndian(false),
		fDirectories(0)
	{
	}

	// exifOnly: the directory is the one with the settings of the camera
	bool Read(bool exifOnly = false)
	{
		uint8_t head[8];
		if (!fSource.ReadAt(fStart, head, 8))
			return false;
		if (head[0] == 'I' && head[1] == 'I')
			fBigEndian = false;
		else if (head[0] == 'M' && head[1] == 'M')
			fBigEndian = true;
		else
			return false;
		// 42, and what Olympus and Panasonic write in its place
		uint16_t magic = _U16(head + 2);
		if (magic != 42 && magic != 0x4f52 && magic != 0x5352
			&& magic != 0x55)
			return false;

		uint32_t next = _U32(head + 4);
		for (int i = 0; i < 8 && next != 0; i++) {
			uint32_t directory = next;
			if (!_ReadDirectory(directory, exifOnly ? kExif : kImage, i == 0,
					next))
				break;
		}
		return true;
	}

	void AddPreview(uint64_t offset, uint64_t size)
	{
		if (size < 128 || offset >= fSource.Size()
			|| size > fSource.Size() - offset)
			return;
		JpegFrame frame;
		if (!read_jpeg_frame(fSource, offset, size, frame) || !frame.viewable
			|| (int64_t)frame.width * frame.height
				<= (int64_t)fInfo.previewWidth * fInfo.previewHeight)
			return;
		fInfo.previewOffset = offset;
		fInfo.previewSize = size;
		fInfo.previewWidth = frame.width;
		fInfo.previewHeight = frame.height;
	}

private:
	enum directory_kind { kImage, kExif };

	uint16_t _U16(const uint8_t* data) const
	{
		return fBigEndian ? (data[0] << 8) | data[1]
			: (data[1] << 8) | data[0];
	}

	uint32_t _U32(const uint8_t* data) const
	{
		return fBigEndian ? ((uint32_t)_U16(data) << 16) | _U16(data + 2)
			: ((uint32_t)_U16(data + 2) << 16) | _U16(data);
	}

	static uint32_t _TypeSize(uint16_t type)
	{
		static const uint8_t kSizes[] = { 0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4,
			8, 4 };
		return type < sizeof(kSizes) ? kSizes[type] : 0;
	}

	double _Number(const Entry& entry, uint32_t index = 0)
	{
		uint32_t size = _TypeSize(entry.type);
		uint8_t data[8];
		if (index >= entry.count || size == 0
			|| !fSource.ReadAt(entry.position + (uint64_t)index * size, data,
				size))
			return 0;
		switch (entry.type) {
			case 1:
			case 7:
				return data[0];
			case 6:
				return (int8_t)data[0];
			case 3:
				return _U16(data);
			case 8:
				return (int16_t)_U16(data);
			case 4:
			case 13:
				return _U32(data);
			case 9:
				return (int32_t)_U32(data);
			case 5:
			{
				uint32_t divisor = _U32(data + 4);
				return divisor == 0 ? 0 : (double)_U32(data) / divisor;
			}
			case 10:
			{
				int32_t divisor = (int32_t)_U32(data + 4);
				return divisor == 0 ? 0
					: (double)(int32_t)_U32(data) / divisor;
			}
		}
		return 0;
	}

	std::string _Text(const Entry& entry)
	{
		if (entry.type != 2 || entry.count == 0)
			return std::string();
		char text[256];
		size_t length = std::min((size_t)entry.count, sizeof(text) - 1);
		if (!fSource.ReadAt(entry.position, text, length))
			return std::string();
		text[length] = '\0';
		std::string result(text);
		// some fill it up with blanks
		size_t end = result.find_last_not_of(" ");
		result.resize(end == std::string::npos ? 0 : end + 1);
		return result;
	}

	bool _ReadDirectory(uint32_t offset, directory_kind kind, bool first,
		uint32_t& next)
	{
		next = 0;
		// files that are damaged may go in circles
		if (++fDirectories > 40)
			return false;
		uint8_t data[12];
		uint64_t at = fStart + offset;
		if (!fSource.ReadAt(at, data, 2))
			return false;
		uint32_t count = _U16(data);
		at += 2;

		uint64_t jpegOffset = 0;
		uint64_t jpegSize = 0;
		uint64_t stripOffset = 0;
		uint64_t stripSize = 0;
		int compression = 0;
		for (uint32_t i = 0; i < count; i++, at += 12) {
			if (!fSource.ReadAt(at, data, 12))
				return false;
			Entry entry;
			entry.tag = _U16(data);
			entry.type = _U16(data + 2);
			entry.count = _U32(data + 4);
			uint64_t bytes = (uint64_t)entry.count * _TypeSize(entry.type);
			entry.position = bytes <= 4 ? at + 8 : fStart + _U32(data + 8);

			if (kind == kExif) {
				_ReadExifEntry(entry);
				continue;
			}
			switch (entry.tag) {
				case 0x002e:
					// Panasonic keeps its JPEG here
					if (entry.type == 7)
						AddPreview(entry.position, entry.count);
					break;
				case 0x0103:
					compression = (int)_Number(entry);
					break;
				case 0x010f:
					if (fInfo.make.empty())
						fInfo.make = _Text(entry);
					break;
				case 0x0110:
					if (fInfo.model.empty())
						fInfo.model = _Text(entry);
					break;
				case 0x0111:
					if (entry.count == 1)
						stripOffset = fStart + (uint64_t)_Number(entry);
					break;
				case 0x0112:
					if (first) {
						int value = (int)_Number(entry);
						if (value >= 1 && value <= 8)
							fInfo.orientation = value;
					}
					break;
				case 0x0117:
					if (entry.count == 1)
						stripSize = (uint64_t)_Number(entry);
					break;
				case 0x0132:
					if (fInfo.dateTaken.empty())
						fInfo.dateTaken = _Text(entry);
					break;
				case 0x014a:
					for (uint32_t j = 0; j < std::min(entry.count, 8u); j++) {
						uint32_t ignored;
						_ReadDirectory((uint32_t)_Number(entry, j), kImage,
							false, ignored);
					}
					break;
				case 0x0201:
					jpegOffset = fStart + (uint64_t)_Number(entry);
					break;
				case 0x0202:
					jpegSize = (uint64_t)_Number(entry);
					break;
				case 0x8769:
				{
					uint32_t ignored;
					_ReadDirectory((uint32_t)_Number(entry), kExif, false,
						ignored);
					break;
				}
			}
		}
		if (jpegOffset != 0 && jpegSize != 0)
			AddPreview(jpegOffset, jpegSize);
		if ((compression == 6 || compression == 7) && stripOffset != 0)
			AddPreview(stripOffset, stripSize);

		if (fSource.ReadAt(at, data, 4))
			next = _U32(data);
		return true;
	}

	void _ReadExifEntry(const Entry& entry)
	{
		switch (entry.tag) {
			case 0x829a:
				fInfo.exposureTime = _Number(entry);
				break;
			case 0x829d:
				fInfo.aperture = _Number(entry);
				break;
			case 0x8827:
				fInfo.iso = (int)std::min(_Number(entry), 1e9);
				break;
			case 0x9003:
			{
				std::string date = _Text(entry);
				if (!date.empty())
					fInfo.dateTaken = date;
				break;
			}
			case 0x927c:
				_ReadOlympusNote(entry);
				break;
			case 0x9204:
				fInfo.exposureBias = _Number(entry);
				break;
			case 0x920a:
				fInfo.focalLength = _Number(entry);
				break;
			case 0xa405:
				fInfo.focalLength35mm = (int)_Number(entry);
				break;
			case 0xa434:
				fInfo.lens = _Text(entry);
				break;
		}
	}

	// Finds a directory's entry that is a single number.
	uint32_t _FindNumber(uint64_t at, uint16_t tag)
	{
		uint8_t data[12];
		if (!fSource.ReadAt(at, data, 2))
			return 0;
		uint32_t count = _U16(data);
		at += 2;
		for (uint32_t i = 0; i < count; i++, at += 12) {
			if (!fSource.ReadAt(at, data, 12))
				return 0;
			if (_U16(data) == tag) {
				uint16_t type = _U16(data + 2);
				return (type == 4 || type == 13) && _U32(data + 4) == 1
					? _U32(data + 8) : 0;
			}
		}
		return 0;
	}

	// Olympus and OM System keep the JPEG picture of a raw file in their own
	// notes, with offsets from where the notes start.
	void _ReadOlympusNote(const Entry& entry)
	{
		uint8_t head[12];
		if (!fSource.ReadAt(entry.position, head, sizeof(head)))
			return;
		uint32_t directory;
		if (memcmp(head, "OLYMPUS\0", 8) == 0)
			directory = 12;
		else if (memcmp(head, "OM SYSTEM\0", 10) == 0)
			directory = 16;
		else
			return;
		uint32_t settings = _FindNumber(entry.position + directory, 0x2020);
		if (settings == 0)
			return;
		uint32_t offset = _FindNumber(entry.position + settings, 0x0101);
		uint32_t size = _FindNumber(entry.position + settings, 0x0102);
		if (offset != 0)
			AddPreview(entry.position + offset, size);
	}

	DataSource&	fSource;
	uint64_t	fStart;
	PhotoInfo&	fInfo;
	bool		fBigEndian;
	int			fDirectories;
};


uint32_t
big32(const uint8_t* data)
{
	return ((uint32_t)data[0] << 24) | (data[1] << 16) | (data[2] << 8)
		| data[3];
}


uint32_t
little32(const uint8_t* data)
{
	return ((uint32_t)data[3] << 24) | (data[2] << 16) | (data[1] << 8)
		| data[0];
}


// Finds the Exif data in a JPEG file.
bool
find_exif(DataSource& source, uint64_t start, uint64_t& position,
	uint32_t& size)
{
	uint8_t head[10];
	uint64_t at = start + 2;
	for (int i = 0; i < 200; i++) {
		if (!source.ReadAt(at, head, 4) || head[0] != 0xff)
			return false;
		if (head[1] == 0xff) {
			at++;
			continue;
		}
		if (head[1] == 0xda || head[1] == 0xd9)
			return false;
		uint32_t length = (head[2] << 8) | head[3];
		if (length < 2)
			return false;
		if (head[1] == 0xe1 && length > 16 && source.ReadAt(at + 4, head, 6)
			&& memcmp(head, "Exif\0", 5) == 0) {
			position = at + 10;
			size = length - 8;
			return true;
		}
		at += 2 + length;
	}
	return false;
}


}	// namespace


// #pragma mark -


// Canon's CR3 is built like an MP4 file: boxes in boxes. TIFF blocks tell about
// the picture, and there are JPEG pictures in a box and in the first track.
static void
read_canon_boxes(DataSource& source, uint64_t at, uint64_t end,
	PhotoInfo& info, int depth, uint64_t& sampleSize)
{
	uint8_t head[24];
	for (int i = 0; i < 100 && at + 8 <= end && source.ReadAt(at, head, 8);
			i++) {
		uint64_t size = big32(head);
		uint64_t body = at + 8;
		if (size == 1) {
			uint8_t large[8];
			if (!source.ReadAt(body, large, 8))
				return;
			size = ((uint64_t)big32(large) << 32) | big32(large + 4);
			body += 8;
		} else if (size == 0)
			size = end - at;
		if (size < body - at || size > end - at)
			return;
		const uint64_t next = at + size;
		auto is = [&](const char* type) {
			return memcmp(head + 4, type, 4) == 0;
		};

		if (depth < 6 && (is("moov") || is("trak") || is("mdia")
				|| is("minf") || is("stbl"))) {
			read_canon_boxes(source, body, next, info, depth + 1, sampleSize);
		} else if (is("uuid") && depth < 6) {
			uint8_t id[4];
			if (!source.ReadAt(body, id, 4))
				return;
			if (big32(id) == 0x85c0b687) {
				read_canon_boxes(source, body + 16, next, info, depth + 1,
					sampleSize);
			} else if (big32(id) == 0xeaf42b5e) {
				read_canon_boxes(source, body + 24, next, info, depth + 1,
					sampleSize);
			}
		} else if (is("CMT1"))
			TiffReader(source, body, info).Read();
		else if (is("CMT2"))
			TiffReader(source, body, info).Read(true);
		else if (is("PRVW") && source.ReadAt(body, head, 16))
			TiffReader(source, 0, info).AddPreview(body + 16, big32(head + 12));
		else if (is("stsz") && size >= 24 && source.ReadAt(body, head, 16)) {
			// one size for all, or a table of them
			sampleSize = big32(head + 4);
			if (sampleSize == 0)
				sampleSize = big32(head + 12);
		}
		else if (is("co64") && source.ReadAt(body, head, 16)) {
			// What isn't a JPEG picture is ignored.
			TiffReader(source, 0, info).AddPreview(
				((uint64_t)big32(head + 8) << 32) | big32(head + 12),
				sampleSize);
			sampleSize = 0;
		}
		at = next;
	}
}


bool
read_photo_info(DataSource& source, PhotoInfo& info)
{
	uint8_t head[16];
	if (!source.ReadAt(0, head, sizeof(head)))
		return false;

	if (head[0] == 0xff && head[1] == 0xd8) {
		uint64_t position;
		uint32_t size;
		return find_exif(source, 0, position, size)
			&& TiffReader(source, position, info).Read();
	}
	if (memcmp(head + 4, "ftypcrx ", 8) == 0) {
		uint64_t sampleSize = 0;
		read_canon_boxes(source, 0, source.Size(), info, 0, sampleSize);
		return !info.make.empty();
	}
	if (memcmp(head, "FUJIFILMCCD-RAW ", 16) == 0) {
		uint8_t where[8];
		if (!source.ReadAt(84, where, 8))
			return false;
		uint64_t offset = big32(where);
		uint64_t length = big32(where + 4);
		JpegFrame frame;
		if (offset + length > source.Size()
			|| !read_jpeg_frame(source, offset, length, frame)
			|| !frame.viewable)
			return false;
		uint64_t position;
		uint32_t size;
		if (find_exif(source, offset, position, size))
			TiffReader(source, position, info).Read();
		info.previewOffset = offset;
		info.previewSize = length;
		info.previewWidth = frame.width;
		info.previewHeight = frame.height;
		return true;
	}
	if (memcmp(head, "RIFF", 4) == 0 && memcmp(head + 8, "WEBP", 4) == 0) {
		uint64_t at = 12;
		for (int i = 0; i < 1000 && source.ReadAt(at, head, 8); i++) {
			uint32_t size = little32(head + 4);
			if (memcmp(head, "EXIF", 4) == 0) {
				uint8_t prefix[6];
				bool skip = source.ReadAt(at + 8, prefix, 6)
					&& memcmp(prefix, "Exif\0", 5) == 0;
				return TiffReader(source, at + 8 + (skip ? 6 : 0),
					info).Read();
			}
			at += 8 + (uint64_t)size + (size & 1);
		}
		return false;
	}
	if (memcmp(head, "\x89PNG\r\n\x1a\n", 8) == 0) {
		uint64_t at = 8;
		for (int i = 0; i < 10000 && source.ReadAt(at, head, 8); i++) {
			if (memcmp(head + 4, "eXIf", 4) == 0)
				return TiffReader(source, at + 8, info).Read();
			if (memcmp(head + 4, "IEND", 4) == 0)
				return false;
			at += 12 + (uint64_t)big32(head);
		}
		return false;
	}
	return TiffReader(source, 0, info).Read();
}


bool
read_exif_block(DataSource& jpeg, std::vector<uint8_t>& block)
{
	uint8_t head[2];
	uint64_t position;
	uint32_t size;
	if (!jpeg.ReadAt(0, head, 2) || head[0] != 0xff || head[1] != 0xd8
		|| !find_exif(jpeg, 0, position, size))
		return false;
	block.resize(size);
	return jpeg.ReadAt(position, block.data(), size);
}


void
reset_exif_orientation(std::vector<uint8_t>& block)
{
	if (block.size() < 8)
		return;
	bool big = block[0] == 'M';
	auto get16 = [&](size_t at) -> uint32_t {
		return big ? (block[at] << 8) | block[at + 1]
			: (block[at + 1] << 8) | block[at];
	};
	uint32_t at = big ? big32(&block[4]) : little32(&block[4]);
	if (at > block.size() - 2)
		return;
	uint32_t count = get16(at);
	for (uint32_t i = 0; i < count; i++) {
		size_t entry = (size_t)at + 2 + i * 12;
		if (entry + 12 > block.size())
			return;
		if (get16(entry) == 0x0112) {
			block[entry + 8] = big ? 0 : 1;
			block[entry + 9] = big ? 1 : 0;
			return;
		}
	}
}


bool
insert_exif_block(std::vector<uint8_t>& jpeg,
	const std::vector<uint8_t>& block)
{
	if (jpeg.size() < 4 || jpeg[0] != 0xff || jpeg[1] != 0xd8
		|| block.empty() || block.size() > 65535 - 8)
		return false;
	std::vector<uint8_t> segment;
	uint32_t length = (uint32_t)block.size() + 8;
	const uint8_t head[10] = { 0xff, 0xe1, (uint8_t)(length >> 8),
		(uint8_t)length, 'E', 'x', 'i', 'f', 0, 0 };
	segment.insert(segment.end(), head, head + 10);
	segment.insert(segment.end(), block.begin(), block.end());

	// after the JFIF header, if there is one
	size_t at = 2;
	if (jpeg[2] == 0xff && jpeg[3] == 0xe0 && jpeg.size() > 6)
		at += 2 + ((jpeg[4] << 8) | jpeg[5]);
	if (at > jpeg.size())
		return false;
	jpeg.insert(jpeg.begin() + at, segment.begin(), segment.end());
	return true;
}
