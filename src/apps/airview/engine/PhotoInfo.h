/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef PHOTO_INFO_H
#define PHOTO_INFO_H


#include <stddef.h>
#include <stdint.h>

#include <string>
#include <vector>


class DataSource {
public:
	virtual						~DataSource() {}

	virtual	bool				ReadAt(uint64_t offset, void* buffer,
									size_t size) = 0;
									// all or nothing
	virtual	uint64_t			Size() = 0;
};


class MemorySource : public DataSource {
public:
								MemorySource(const void* data, size_t size)
									: fData((const uint8_t*)data),
									fSize(size) {}

	virtual	bool				ReadAt(uint64_t offset, void* buffer,
									size_t size);
	virtual	uint64_t			Size() { return fSize; }

private:
			const uint8_t*		fData;
			size_t				fSize;
};


// What a camera wrote into a picture. Numbers are 0 when it didn't say.
struct PhotoInfo {
	std::string		make;
	std::string		model;
	std::string		lens;
	std::string		dateTaken;
		// "2026:12:24 18:30:00"
	double			exposureTime;
		// seconds
	double			aperture;
	double			focalLength;
		// millimeters
	int				focalLength35mm;
	int				iso;
	double			exposureBias;
	int				orientation;
		// 1 to 8, as in TIFF

	// the largest JPEG picture inside of a raw file
	uint64_t		previewOffset;
	uint64_t		previewSize;
	int				previewWidth;
	int				previewHeight;

					PhotoInfo();
	bool			IsEmpty() const;
};


// Reads JPEG, PNG, WebP, TIFF, and the raw formats of cameras that are built
// like TIFF (all but few), Fuji's, and Canon's CR3.
bool read_photo_info(DataSource& source, PhotoInfo& info);

// The Exif data of a JPEG file, as it is in the file after "Exif\0\0"
bool read_exif_block(DataSource& jpeg, std::vector<uint8_t>& block);

// Says that the picture is upright, as it is once the program turned it.
void reset_exif_orientation(std::vector<uint8_t>& block);

// Puts a block into a JPEG file that has none.
bool insert_exif_block(std::vector<uint8_t>& jpeg,
	const std::vector<uint8_t>& block);


#endif	// PHOTO_INFO_H
