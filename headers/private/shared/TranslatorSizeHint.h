/*
 * Copyright 2026 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _TRANSLATOR_SIZE_HINT_H
#define _TRANSLATOR_SIZE_HINT_H


#include <Message.h>
#include <SupportDefs.h>


// Fields in the ioExtension message of a translation to B_TRANSLATOR_BITMAP,
// for a program that shows the picture small.

// int32, set by the program: the longer side need not have more pixels than
// this. A translator that can read a smaller version of the picture in less
// time and memory does so, with at least that many; it must look the same.
// Others ignore the field. As such programs translate many files at once, a
// translator should not start threads then.
#define B_TRANSLATOR_EXT_SIZE_HINT		"sizeHint"

// int32, set by the translator if the bitmap is smaller than the picture: the
// size of the picture, the right way up like the bitmap.
#define B_TRANSLATOR_EXT_FULL_WIDTH		"fullWidth"
#define B_TRANSLATOR_EXT_FULL_HEIGHT	"fullHeight"


namespace BPrivate {


/*!	The size hint in \a ioExtension (which may be NULL), or 0. */
static inline int32
translator_size_hint(const BMessage* ioExtension)
{
	int32 hint;
	if (ioExtension == NULL || ioExtension->FindInt32(
			B_TRANSLATOR_EXT_SIZE_HINT, &hint) != B_OK || hint < 1)
		return 0;
	return hint;
}


static inline void
set_translator_full_size(BMessage* ioExtension, int32 width, int32 height)
{
	ioExtension->RemoveName(B_TRANSLATOR_EXT_FULL_WIDTH);
	ioExtension->RemoveName(B_TRANSLATOR_EXT_FULL_HEIGHT);
	ioExtension->AddInt32(B_TRANSLATOR_EXT_FULL_WIDTH, width);
	ioExtension->AddInt32(B_TRANSLATOR_EXT_FULL_HEIGHT, height);
}


}	// namespace BPrivate


#endif	// _TRANSLATOR_SIZE_HINT_H
