/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The date and time formats of the locale kit keep ICU's formatters in a
	cache of the team. This checks that they return what a new ICU formatter
	returns: for several locales, styles and time zones, in random order, with
	more combinations than the cache holds, from several threads at once, and
	after the default time zone or the preferred clock changed. Then it
	measures.

	Exit status 0 when all strings were right, 1 otherwise.
*/


#include <unicode/uversion.h>

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#include <DateFormat.h>
#include <DateTimeFormat.h>
#include <FormattingConventions.h>
#include <Language.h>
#include <Locale.h>
#include <OS.h>
#include <String.h>
#include <TimeFormat.h>
#include <TimeZone.h>

#include <ICUWrapper.h>

#include <unicode/locid.h>
#include <unicode/smpdtfmt.h>
#include <unicode/timezone.h>


static const char* const kLocales[] = {
	"en_US", "en_AU", "de_DE", "fr_FR", "ja_JP", "ar_EG", "sv_SE", "th_TH"
};
static const char* const kTimeZones[] = {
	NULL, "Europe/Berlin", "America/New_York", "Asia/Kolkata", "GMT"
};
static const int32 kLocaleCount = B_COUNT_OF(kLocales);
static const int32 kTimeZoneCount = B_COUNT_OF(kTimeZones);

static int32 sChecks;
static int32 sFailures;


static status_t
watchdog(void*)
{
	snooze(120000000);
	printf("FAIL: still running after two minutes\n");
	fflush(stdout);
	_exit(1);
	return B_OK;
}


static BString
expected(const BString& pattern, const char* locale, const char* timeZone,
	time_t time)
{
	UErrorCode error = U_ZERO_ERROR;
	icu::SimpleDateFormat formatter(
		icu::UnicodeString::fromUTF8(pattern.String()), icu::Locale(locale),
		error);
	if (timeZone != NULL)
		formatter.adoptTimeZone(icu::TimeZone::createTimeZone(timeZone));

	icu::UnicodeString string;
	formatter.format((UDate)time * 1000, string);
	BString result;
	BStringByteSink sink(&result);
	string.toUTF8(sink);
	return result;
}


static void
compare(const char* what, const char* locale, const char* timeZone,
	const BString& result, const BString& wanted)
{
	atomic_add(&sChecks, 1);
	if (result == wanted)
		return;
	if (atomic_add(&sFailures, 1) < 10) {
		printf("FAIL: %s, %s, %s: \"%s\" instead of \"%s\"\n", what, locale,
			timeZone != NULL ? timeZone : "default zone", result.String(),
			wanted.String());
	}
}


static void
check_one(unsigned int* seed)
{
	const char* locale = kLocales[rand_r(seed) % kLocaleCount];
	const char* zone = kTimeZones[rand_r(seed) % kTimeZoneCount];
	time_t time = 86400LL * 365 * 20 + (time_t)rand_r(seed);
	int kind = rand_r(seed) % 3;
	BDateFormatStyle dateStyle
		= (BDateFormatStyle)(rand_r(seed) % B_DATE_FORMAT_STYLE_COUNT);
	BTimeFormatStyle timeStyle
		= (BTimeFormatStyle)(rand_r(seed) % B_TIME_FORMAT_STYLE_COUNT);

	BLanguage language(locale);
	BFormattingConventions conventions(locale);
	if (rand_r(seed) % 3 == 0)
		conventions.SetExplicitUse24HourClock(rand_r(seed) % 2 == 0);
	BTimeZone timeZone(zone);
	const BTimeZone* timeZonePointer = zone != NULL ? &timeZone : NULL;

	BString pattern;
	BString result;
	if (kind == 0) {
		conventions.GetDateFormat(dateStyle, pattern);
		BDateFormat format(language, conventions);
		format.Format(result, time, dateStyle, timeZonePointer);
		compare("date", locale, zone, result,
			expected(pattern, locale, zone, time));
	} else if (kind == 1) {
		conventions.GetTimeFormat(timeStyle, pattern);
		BTimeFormat format(language, conventions);
		format.Format(result, time, timeStyle, timeZonePointer);
		compare("time", locale, zone, result,
			expected(pattern, locale, zone, time));
	} else {
		conventions.GetDateTimeFormat(dateStyle, timeStyle, pattern);
		BDateTimeFormat format(language, conventions);
		format.Format(result, time, dateStyle, timeStyle, timeZonePointer);
		compare("date and time", locale, zone, result,
			expected(pattern, locale, zone, time));
	}
}


static status_t
checker(void* cookie)
{
	unsigned int seed = (unsigned int)(addr_t)cookie;
	for (int32 i = 0; i < 1500; i++)
		check_one(&seed);
	return B_OK;
}


static void
check_default_time_zone()
{
	BLanguage language("en_US");
	BFormattingConventions conventions("en_US");
	BDateTimeFormat format(language, conventions);
	BString pattern;
	conventions.GetDateTimeFormat(B_SHORT_DATE_FORMAT, B_SHORT_TIME_FORMAT,
		pattern);

	icu::TimeZone* original = icu::TimeZone::createDefault();
	const time_t time = 1700000000;
	for (int32 round = 0; round < 3; round++) {
		for (int32 i = 1; i < kTimeZoneCount; i++) {
			icu::TimeZone::adoptDefault(
				icu::TimeZone::createTimeZone(kTimeZones[i]));
			BString result;
			format.Format(result, time, B_SHORT_DATE_FORMAT,
				B_SHORT_TIME_FORMAT);
			compare("changed default zone", "en_US", kTimeZones[i], result,
				expected(pattern, "en_US", kTimeZones[i], time));
		}
	}
	icu::TimeZone::adoptDefault(original);
}


static void
check_conventions()
{
	// The clock must be the same each time it is asked for, in a copy too, and
	// changing it must change all formats that show it.
	for (int32 i = 0; i < kLocaleCount; i++) {
		BFormattingConventions conventions(kLocales[i]);
		bool uses24Hours = conventions.Use24HourClock();
		BFormattingConventions copy(conventions);
		if (conventions.Use24HourClock() != uses24Hours
			|| copy.Use24HourClock() != uses24Hours) {
			printf("FAIL: Use24HourClock() of %s changes\n", kLocales[i]);
			sFailures++;
		}

		BString before;
		BString inCopy;
		BString after;
		conventions.GetDateTimeFormat(B_SHORT_DATE_FORMAT, B_SHORT_TIME_FORMAT,
			before);
		conventions.SetExplicitDateTimeFormat(B_LONG_DATE_FORMAT,
			B_LONG_TIME_FORMAT, "yyyy");
		BFormattingConventions secondCopy(conventions);
		secondCopy.GetDateTimeFormat(B_LONG_DATE_FORMAT, B_LONG_TIME_FORMAT,
			inCopy);
		if (inCopy != "yyyy") {
			printf("FAIL: copy of %s has format \"%s\"\n", kLocales[i],
				inCopy.String());
			sFailures++;
		}
		secondCopy.GetDateTimeFormat(B_SHORT_DATE_FORMAT, B_SHORT_TIME_FORMAT,
			inCopy);
		if (inCopy != before) {
			printf("FAIL: copy of %s has format \"%s\" instead of \"%s\"\n",
				kLocales[i], inCopy.String(), before.String());
			sFailures++;
		}
		conventions.SetExplicitUse24HourClock(!uses24Hours);
		conventions.GetDateTimeFormat(B_SHORT_DATE_FORMAT, B_SHORT_TIME_FORMAT,
			after);
		if (before == after) {
			printf("FAIL: %s keeps \"%s\" after the clock changed\n",
				kLocales[i], before.String());
			sFailures++;
		}
		sChecks += 5;
	}
}


static void
measure()
{
	BString string;
	time_t now = time(NULL);
	BDateTimeFormat format;
	bigtime_t start = system_time();
	for (int32 i = 0; i < 3000; i++) {
		format.Format(string, now - i * 3600, B_SHORT_DATE_FORMAT,
			B_SHORT_TIME_FORMAT);
	}
	printf("BDateTimeFormat::Format(): %.2f us\n",
		(system_time() - start) / 3000.0);

	start = system_time();
	for (int32 i = 0; i < 3000; i++) {
		BDateTimeFormat().Format(string, now - i * 3600, B_SHORT_DATE_FORMAT,
			B_SHORT_TIME_FORMAT);
	}
	printf("the same with a new BDateTimeFormat each time: %.2f us\n",
		(system_time() - start) / 3000.0);
}


int
main()
{
	disable_debugger(1);
	resume_thread(spawn_thread(&watchdog, "watchdog", B_NORMAL_PRIORITY,
		NULL));

	unsigned int seed = 42;
	for (int32 i = 0; i < 1500; i++)
		check_one(&seed);

	thread_id threads[4];
	for (int32 i = 0; i < 4; i++) {
		threads[i] = spawn_thread(&checker, "checker", B_NORMAL_PRIORITY,
			(void*)(addr_t)(i + 1));
		resume_thread(threads[i]);
	}
	for (int32 i = 0; i < 4; i++)
		wait_for_thread(threads[i], NULL);

	check_default_time_zone();
	check_conventions();

	printf("%" B_PRId32 " checks, %" B_PRId32 " failures\n", sChecks,
		sFailures);
	measure();
	printf("%s\n", sFailures == 0 ? "PASS" : "FAIL");
	return sFailures == 0 ? 0 : 1;
}
