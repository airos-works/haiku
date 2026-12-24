/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _DATE_FORMATTER_CACHE_H
#define _DATE_FORMATTER_CACHE_H


#include <unicode/uversion.h>

#include <String.h>


class BFormattingConventions;
class BLanguage;
class BTimeZone;

namespace U_ICU_NAMESPACE {
	class DateFormat;
	class Locale;
}


namespace BPrivate {


enum DateFormatterKind {
	// selects the ICU factory method; the formatter then gets our own pattern
	DATE_FORMATTER = 0,
	TIME_FORMATTER,
	DATE_TIME_FORMATTER
};


/*!	A date formatter borrowed from the cache of this team.

	Creating an ICU formatter costs about ten times as much as using it. The
	formatters are therefore kept, by locale, pattern and time zone. While this
	object exists nobody else gets the same formatter: ICU's formatters are not
	thread safe, and this way no lock is held while formatting. The formatter
	must go back the way it came, so don't change its pattern or time zone.
*/
class CachedDateFormatter {
public:
								CachedDateFormatter(DateFormatterKind kind,
									const BFormattingConventions& conventions,
									const BLanguage& language,
									const BString& pattern,
									const BTimeZone* timeZone = NULL);
								~CachedDateFormatter();

			bool				IsSet() const
									{ return fEntry != NULL; }
			U_ICU_NAMESPACE::DateFormat* Get() const;
			U_ICU_NAMESPACE::DateFormat* operator->() const
									{ return Get(); }

	static	U_ICU_NAMESPACE::DateFormat* Create(DateFormatterKind kind,
									const BFormattingConventions& conventions,
									const BLanguage& language,
									const BString& pattern);

	//! Frees all formatters; for when the preferences have changed.
	static	void				EmptyCache();

			struct Entry;

private:
								CachedDateFormatter(
									const CachedDateFormatter&);
								CachedDateFormatter& operator=(
									const CachedDateFormatter&);

			Entry*				fEntry;
};


/*!	The pattern ICU has for the given styles in the given locale. Looks it up
	only once per team: ICU can only tell it through a new formatter.
	A style of -1 leaves out the date or the time.
*/
status_t get_icu_date_time_pattern(const U_ICU_NAMESPACE::Locale& locale,
	int dateStyle, int timeStyle, BString& _pattern);


}	// namespace BPrivate


#endif	// _DATE_FORMATTER_CACHE_H
