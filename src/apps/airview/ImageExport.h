/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef IMAGE_EXPORT_H
#define IMAGE_EXPORT_H


#include <vector>

#include <String.h>
#include <TranslationDefs.h>

#include "Raster.h"


class BMessage;
class BPositionIO;
struct entry_ref;


// A file format that an installed translator writes
struct ExportFormat {
	translator_id	translator;
	uint32			type;
	BString			name;
	BString			mimeType;

	BString			Extension() const;
						// without the dot; empty if the type has none
};


std::vector<ExportFormat> export_formats();
	// the best translator for each, sorted by name
bool find_export_format(const char* mimeType, ExportFormat& format);

status_t write_image(const Raster& image, const ExportFormat& format,
	BPositionIO& target, const std::vector<uint8_t>& exif);

// Replaces the file only when all of the new one is written, and keeps its
// attributes.
status_t save_image(const Raster& image, const ExportFormat& format,
	const entry_ref& target, const std::vector<uint8_t>& exif);

void save_image_size(const entry_ref& ref, int32 width, int32 height);
	// in the attributes that Tracker shows

// For drag and drop, and the clipboard
void add_export_types(BMessage& drag, const char* preferredType);
status_t answer_drop(BMessage* message, const Raster& image);
status_t copy_to_clipboard(const Raster& image);


#endif	// IMAGE_EXPORT_H
