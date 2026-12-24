/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Character classes, case mapping and conversion for UTF-8 locales (and, for
	the conversions, for the POSIX locale once there is a locale backend).

	All of it answers exactly as the ICU backend's ICUCtypeData does for these
	encodings, its few peculiarities included, so that it does not matter to a
	program which of them it gets: locale_tables_test compares them. The
	one exception: ICU's converter to ASCII leaves out characters like the soft
	hyphen without an error, this reports them.
*/


#include "LazyLocaleBackend.h"

#include <ctype.h>
#include <string.h>

#include "UTF8CtypeTables.h"


namespace BPrivate {
namespace Libroot {


static inline const CharProperties&
char_properties(wint_t wc)
{
	uint32 c = (uint32)wc;
	if (c > 0x10ffff)
		return kCharProperties[0];

	uint32 block = kCharIndex1[c >> 12];
	block = kCharIndex2[(block << 5) | ((c >> 7) & 0x1f)];
	return kCharProperties[kCharIndex3[(block << 7) | (c & 0x7f)]];
}


int
utf8_is_wctype(wint_t wc, wctype_t charClass)
{
	// only the classes themselves, no combinations of them
	if (charClass == 0 || (charClass & (charClass - 1)) != 0)
		return 0;
	return (char_properties(wc).classes & charClass) != 0;
}


status_t
utf8_to_wctrans(wint_t wc, wctrans_t transition, wint_t& result)
{
	switch (transition) {
		case _ISlower:
			result = wc + char_properties(wc).toLower;
			return B_OK;
		case _ISupper:
			result = wc + char_properties(wc).toUpper;
			return B_OK;
		default:
			return B_BAD_VALUE;
	}
}


// #pragma mark - conversion


/*	In an mbstate_t used here, data[0] is the number of bytes of an incomplete
	character seen so far, followed by those bytes. "count" is what mbsinit()
	looks at. "converter" is only set by the ICU backend.
*/


static inline void
reset_state(mbstate_t* state)
{
	// Not a memset(): the structure has more than 1 KB.
	state->converter = NULL;
	state->charset[0] = '\0';
	state->count = 0;
	state->data[0] = 0;
}


static inline void
claim_state(mbstate_t* state)
{
	if (state->converter != NULL || state->charset[0] != '\0')
		reset_state(state);
}


enum {
	CHAR_INVALID	= -1,
	CHAR_INCOMPLETE	= -2
};


/*!	Decodes one character from \a bytes, of which \a length (at least one) may
	be used. Returns its length, or \c CHAR_INVALID, or \c CHAR_INCOMPLETE if
	the bytes are the beginning of a valid one.
*/
static inline int
decode(bool ascii, const uint8* bytes, size_t length, wchar_t& _char)
{
	uint32 lead = bytes[0];
	if (lead < 0x80) {
		_char = lead;
		return 1;
	}
	if (ascii || lead < 0xc2 || lead > 0xf4)
		return CHAR_INVALID;

	int size = lead < 0xe0 ? 2 : lead < 0xf0 ? 3 : 4;
	uint32 value = lead & (0x7f >> size);

	// The second byte decides about overlong forms, surrogates, and values
	// that are too large.
	uint32 low = 0x80;
	uint32 high = 0xbf;
	switch (lead) {
		case 0xe0:
			low = 0xa0;
			break;
		case 0xed:
			high = 0x9f;
			break;
		case 0xf0:
			low = 0x90;
			break;
		case 0xf4:
			high = 0x8f;
			break;
	}

	for (int i = 1; i < size; i++) {
		if ((size_t)i >= length)
			return CHAR_INCOMPLETE;
		uint32 byte = bytes[i];
		if (byte < low || byte > high)
			return CHAR_INVALID;
		value = (value << 6) | (byte & 0x3f);
		low = 0x80;
		high = 0xbf;
	}

	_char = value;
	return size;
}


/*!	Like decode(), after the incomplete character in \a state. The length
	returned is that of the part from \a bytes.
*/
static int
decode_continued(bool ascii, mbstate_t* state, const uint8* bytes,
	size_t length, wchar_t& _char)
{
	uint8 buffer[4];
	int pending = state->data[0];
	memcpy(buffer, state->data + 1, pending);
	size_t added = sizeof(buffer) - pending;
	if (added > length)
		added = length;
	memcpy(buffer + pending, bytes, added);

	int result = decode(ascii, buffer, pending + added, _char);
	if (result == CHAR_INCOMPLETE) {
		memcpy(state->data + 1 + pending, bytes, added);
		state->data[0] = pending + added;
		return CHAR_INCOMPLETE;
	}
	state->data[0] = 0;
	return result < 0 ? result : result - pending;
}


/*!	Encodes \a wc. Returns its length or 0, if it has no encoding. */
static inline int
encode(bool ascii, wchar_t wc, char* bytes)
{
	uint32 c = (uint32)wc;
	if (c < 0x80) {
		bytes[0] = c;
		return 1;
	}
	if (ascii || (c >= 0xd800 && c < 0xe000) || c > 0x10ffff)
		return 0;
	if (c < 0x800) {
		bytes[0] = 0xc0 | (c >> 6);
		bytes[1] = 0x80 | (c & 0x3f);
		return 2;
	}
	if (c < 0x10000) {
		bytes[0] = 0xe0 | (c >> 12);
		bytes[1] = 0x80 | ((c >> 6) & 0x3f);
		bytes[2] = 0x80 | (c & 0x3f);
		return 3;
	}
	bytes[0] = 0xf0 | (c >> 18);
	bytes[1] = 0x80 | ((c >> 12) & 0x3f);
	bytes[2] = 0x80 | ((c >> 6) & 0x3f);
	bytes[3] = 0x80 | (c & 0x3f);
	return 4;
}


status_t
utf8_mb_to_wchar(bool ascii, wchar_t* wcOut, const char* mb, size_t mbLength,
	mbstate_t* mbState, size_t& lengthOut)
{
	claim_state(mbState);

	wchar_t wc = 0;
	int length;
	if (mbState->data[0] != 0) {
		length = decode_continued(ascii, mbState, (const uint8*)mb, mbLength,
			wc);
	} else {
		length = decode(ascii, (const uint8*)mb, mbLength, wc);
		if (length == CHAR_INCOMPLETE) {
			memcpy(mbState->data + 1, mb, mbLength);
			mbState->data[0] = mbLength;
		}
	}

	if (length == CHAR_INVALID)
		return B_BAD_DATA;
	if (length == CHAR_INCOMPLETE) {
		mbState->count = mbLength;
		return B_BAD_INDEX;
	}

	if (wc == 0) {
		reset_state(mbState);
		lengthOut = 0;
	} else {
		mbState->count = 0;
		lengthOut = length;
	}
	if (wcOut != NULL)
		*wcOut = wc;
	return B_OK;
}


status_t
utf8_mb_string_to_wchar(bool ascii, wchar_t* wcDest, size_t wcDestLength,
	const char** mbSource, size_t mbSourceLength, mbstate_t* mbState,
	size_t& lengthOut)
{
	claim_state(mbState);

	const uint8* source = (const uint8*)*mbSource;
	size_t left = mbSourceLength;
	if (wcDest == NULL)
		wcDestLength = (size_t)-1;

	lengthOut = 0;
	while (lengthOut < wcDestLength && left > 0) {
		wchar_t wc;
		int length;
		if (mbState->data[0] != 0)
			length = decode_continued(ascii, mbState, source, left, wc);
		else
			length = decode(ascii, source, left, wc);

		if (length < 0) {
			// A character that is cut off by the end of the source is an
			// error here as well.
			mbState->data[0] = 0;
			if (wcDest != NULL)
				*mbSource = (const char*)source;
			return B_BAD_DATA;
		}

		if (wcDest != NULL)
			*wcDest++ = wc;
		if (wc == 0) {
			reset_state(mbState);
			if (wcDest != NULL)
				*mbSource = NULL;
			return B_OK;
		}
		source += length;
		left -= length;
		lengthOut++;
	}

	mbState->count = 0;
	if (wcDest != NULL)
		*mbSource = (const char*)source;
	return B_OK;
}


status_t
utf8_wchar_to_mb(bool ascii, char* mbOut, wchar_t wc, mbstate_t* mbState,
	size_t& lengthOut)
{
	claim_state(mbState);

	if ((uint32)wc > 0x10ffff)
		return B_BAD_VALUE;

	char buffer[4];
	int length = encode(ascii, wc, buffer);
	if (length == 0)
		return B_BAD_DATA;
	if (mbOut != NULL) {
		for (int i = 0; i < length; i++)
			mbOut[i] = buffer[i];
	}
	lengthOut = length;

	if (wc == 0)
		reset_state(mbState);
	return B_OK;
}


status_t
utf8_wchar_string_to_mb(bool ascii, char* mbDest, size_t mbDestLength,
	const wchar_t** wcSource, size_t wcSourceLength, mbstate_t* mbState,
	size_t& lengthOut)
{
	claim_state(mbState);

	const wchar_t* source = *wcSource;
	lengthOut = 0;
	for (; wcSourceLength > 0; wcSourceLength--, source++) {
		if (mbDest != NULL && lengthOut >= mbDestLength)
			break;

		char buffer[4];
		int length = encode(ascii, *source, buffer);
		if (length == 0) {
			if (mbDest != NULL)
				*wcSource = source;
			return B_BAD_DATA;
		}

		if (mbDest != NULL) {
			if ((size_t)length > mbDestLength - lengthOut)
				break;
			for (int i = 0; i < length; i++)
				*mbDest++ = buffer[i];
		}
		if (*source == 0) {
			reset_state(mbState);
			if (mbDest != NULL)
				*wcSource = NULL;
			return B_OK;
		}
		lengthOut += length;
	}

	mbState->count = 0;
	if (mbDest != NULL)
		*wcSource = source;
	return B_OK;
}


}	// namespace Libroot
}	// namespace BPrivate
