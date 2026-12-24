/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include <DateFormatterCache.h>

#include <new>

#include <string.h>

#include <AutoDeleter.h>
#include <FormattingConventionsPrivate.h>
#include <LanguagePrivate.h>
#include <TimeZone.h>

#include <ICUWrapper.h>
#include <locks.h>
#include <util/DoublyLinkedList.h>

#include <unicode/datefmt.h>
#include <unicode/locid.h>
#include <unicode/smpdtfmt.h>
#include <unicode/timezone.h>
#include <unicode/ucal.h>


U_NAMESPACE_USE


namespace BPrivate {


// Tracker's list view uses five patterns, a clock that shows several time zones
// one or two for each. A formatter takes some 10 KiB.
static const int32 kMaxCachedFormatters = 12;

// All combinations for one locale.
static const int32 kMaxCachedPatterns = 24;


struct CachedDateFormatter::Entry
	: DoublyLinkedListLinkImpl<CachedDateFormatter::Entry> {
	DateFormatterKind	kind;
	BString				locale;
	BString				pattern;
	BString				timeZone;
		// empty for the default time zone
	ObjectDeleter<DateFormat> formatter;

	bool Matches(DateFormatterKind _kind, const char* _locale,
		const BString& _pattern, const BString& _timeZone) const
	{
		return kind == _kind && pattern == _pattern && locale == _locale
			&& timeZone == _timeZone;
	}
};

typedef DoublyLinkedList<CachedDateFormatter::Entry> EntryList;


struct CachedPattern : DoublyLinkedListLinkImpl<CachedPattern> {
	BString				locale;
	int					dateStyle;
	int					timeStyle;
	BString				pattern;
};

typedef DoublyLinkedList<CachedPattern> PatternList;


// Neither the lock nor the lists have a destructor that does anything, so
// static objects of a program can still format dates when it exits.
static mutex sLock = MUTEX_INITIALIZER("date formatter cache");
static EntryList sFormatters;
	// the most recently used one first; without those in use
static int32 sFormatterCount;
static PatternList sPatterns;
static int32 sPatternCount;


/*!	The default time zone of the team can change at any time, also behind our
	back, by a call to ICU. Comparing the zones is cheap.
*/
static void
update_default_time_zone(DateFormat* formatter)
{
	TimeZone* timeZone = TimeZone::createDefault();
	if (timeZone == NULL)
		return;

	if (*timeZone == formatter->getTimeZone())
		delete timeZone;
	else
		formatter->adoptTimeZone(timeZone);
}


/*!	The locale that provides the strings.
*/
static const Locale&
string_locale(const BFormattingConventions& conventions,
	const BLanguage& language)
{
	return conventions.UseStringsFromPreferredLanguage()
		? *BLanguage::Private(&language).ICULocale()
		: *BFormattingConventions::Private(&conventions).ICULocale();
}


// #pragma mark - CachedDateFormatter


CachedDateFormatter::CachedDateFormatter(DateFormatterKind kind,
	const BFormattingConventions& conventions, const BLanguage& language,
	const BString& pattern, const BTimeZone* timeZone)
	:
	fEntry(NULL)
{
	const char* localeName = string_locale(conventions, language).getName();
	BString timeZoneID;
	if (timeZone != NULL) {
		timeZoneID = timeZone->ID();
		if (timeZoneID.IsEmpty())
			timeZoneID = UCAL_UNKNOWN_ZONE_ID;
	}

	mutex_lock(&sLock);
	for (EntryList::Iterator it = sFormatters.GetIterator();
			Entry* entry = it.Next();) {
		if (entry->Matches(kind, localeName, pattern, timeZoneID)) {
			it.Remove();
			sFormatterCount--;
			fEntry = entry;
			break;
		}
	}
	mutex_unlock(&sLock);

	if (fEntry != NULL) {
		if (timeZoneID.IsEmpty())
			update_default_time_zone(fEntry->formatter.Get());
		return;
	}

	ObjectDeleter<Entry> entry(new(std::nothrow) Entry);
	if (!entry.IsSet())
		return;

	entry->kind = kind;
	entry->locale = localeName;
	entry->pattern = pattern;
	entry->timeZone = timeZoneID;
	entry->formatter.SetTo(Create(kind, conventions, language, pattern));
	if (!entry->formatter.IsSet())
		return;

	if (timeZone != NULL) {
		TimeZone* icuTimeZone = TimeZone::createTimeZone(timeZoneID.String());
		if (icuTimeZone == NULL)
			return;
		entry->formatter->adoptTimeZone(icuTimeZone);
	}

	fEntry = entry.Detach();
}


CachedDateFormatter::~CachedDateFormatter()
{
	if (fEntry == NULL)
		return;

	Entry* oldest = NULL;

	mutex_lock(&sLock);
	sFormatters.Add(fEntry, false);
	if (++sFormatterCount > kMaxCachedFormatters) {
		oldest = sFormatters.RemoveTail();
		sFormatterCount--;
	}
	mutex_unlock(&sLock);

	delete oldest;
}


DateFormat*
CachedDateFormatter::Get() const
{
	return fEntry != NULL ? fEntry->formatter.Get() : NULL;
}


/*static*/ DateFormat*
CachedDateFormatter::Create(DateFormatterKind kind,
	const BFormattingConventions& conventions, const BLanguage& language,
	const BString& pattern)
{
	const Locale& locale = string_locale(conventions, language);
	DateFormat* formatter = NULL;
	switch (kind) {
		case DATE_FORMATTER:
			formatter = DateFormat::createDateInstance(DateFormat::kShort,
				locale);
			break;
		case TIME_FORMATTER:
			formatter = DateFormat::createTimeInstance(DateFormat::kShort,
				locale);
			break;
		case DATE_TIME_FORMATTER:
			formatter = DateFormat::createDateTimeInstance(
				DateFormat::kDefault, DateFormat::kDefault, locale);
			break;
	}
	if (formatter == NULL)
		return NULL;

	static_cast<SimpleDateFormat*>(formatter)->applyPattern(
		UnicodeString(pattern.String()));

	return formatter;
}


/*static*/ void
CachedDateFormatter::EmptyCache()
{
	EntryList formatters;
	PatternList patterns;

	mutex_lock(&sLock);
	formatters.TakeFrom(&sFormatters);
	sFormatterCount = 0;
	patterns.TakeFrom(&sPatterns);
	sPatternCount = 0;
	mutex_unlock(&sLock);

	while (Entry* entry = formatters.RemoveHead())
		delete entry;
	while (CachedPattern* pattern = patterns.RemoveHead())
		delete pattern;
}


// #pragma mark - patterns


status_t
get_icu_date_time_pattern(const Locale& locale, int dateStyle, int timeStyle,
	BString& _pattern)
{
	const char* localeName = locale.getName();

	mutex_lock(&sLock);
	for (PatternList::Iterator it = sPatterns.GetIterator();
			CachedPattern* cached = it.Next();) {
		if (cached->dateStyle == dateStyle && cached->timeStyle == timeStyle
			&& cached->locale == localeName) {
			_pattern = cached->pattern;
			mutex_unlock(&sLock);
			return B_OK;
		}
	}
	mutex_unlock(&sLock);

	ObjectDeleter<DateFormat> formatter;
	if (timeStyle < 0) {
		formatter.SetTo(DateFormat::createDateInstance(
			(DateFormat::EStyle)dateStyle, locale));
	} else if (dateStyle < 0) {
		formatter.SetTo(DateFormat::createTimeInstance(
			(DateFormat::EStyle)timeStyle, locale));
	} else {
		formatter.SetTo(DateFormat::createDateTimeInstance(
			(DateFormat::EStyle)dateStyle, (DateFormat::EStyle)timeStyle,
			locale));
	}
	if (!formatter.IsSet())
		return B_NO_MEMORY;

	UnicodeString icuPattern;
	static_cast<SimpleDateFormat*>(formatter.Get())->toPattern(icuPattern);
	BString pattern;
	BStringByteSink stringConverter(&pattern);
	icuPattern.toUTF8(stringConverter);
	_pattern = pattern;

	CachedPattern* cached = new(std::nothrow) CachedPattern;
	if (cached == NULL)
		return B_OK;

	cached->locale = localeName;
	cached->dateStyle = dateStyle;
	cached->timeStyle = timeStyle;
	cached->pattern = pattern;

	// Two threads may both have added the same pattern, that does no harm.
	CachedPattern* oldest = NULL;
	mutex_lock(&sLock);
	sPatterns.Add(cached, false);
	if (++sPatternCount > kMaxCachedPatterns) {
		oldest = sPatterns.RemoveTail();
		sPatternCount--;
	}
	mutex_unlock(&sLock);

	delete oldest;
	return B_OK;
}


}	// namespace BPrivate
