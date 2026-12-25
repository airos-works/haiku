/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	localtime() without ICU (see TimeZoneRules, TimeZoneNames and
	LazyLocaleBackend in libroot) against the ICU backend, which has to give the
	same results: all fields of struct tm, tzname, timezone and daylight.

	- time zones, at each of their changes from 1900 to 2100 and at random
	  times, also through mktime();
	- the names of the zones in the locales;
	- random sequences of what a program can do: other values of TZ in all its
	  forms, another locale, another time zone of the system (as root).

	Without arguments it takes samples of these, which are enough to notice that
	the system got another version of ICU. libroot then uses ICU for everything,
	which is right but slow, until TimeZoneTables.h has been made again: --generate
	writes it into the current directory. It belongs into
	src/system/libroot/posix/locale; --full has to pass with it.

	--full tests every zone (20 seconds on a PC), --all also the names of all
	zones in all locales (some minutes).
*/


#include <dlfcn.h>
#include <errno.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include <image.h>
#include <OS.h>

#include <unicode/basictz.h>
#include <unicode/locid.h>
#include <unicode/simpletz.h>
#include <unicode/strenum.h>
#include <unicode/timezone.h>
#include <unicode/tznames.h>
#include <unicode/tztrans.h>
#include <unicode/uloc.h>
#include <unicode/uvernum.h>

#include <LocaleBackend.h>
#include <TimeZoneTables.h>


using namespace icu;
using BPrivate::Libroot::LocaleBackend;
using BPrivate::Libroot::LocaleDataBridge;
using BPrivate::Libroot::TimeConversionDataBridge;


extern "C" status_t _kern_get_timezone(int32* _timezoneOffset, char* name,
	size_t nameLength);
extern "C" status_t _kern_set_timezone(int32 timezoneOffset, const char* name,
	size_t nameLength);


static const time_t kStart = -2208988800LL;
	// 1900-01-01
static const time_t kEnd = 4133980800LL;
	// 2101-01-01

static LocaleBackend* sICU;
static TimeConversionDataBridge* sBridge;
static int sFailures;
static int64 sChecks;


static void
fail(const char* where, const char* what, long long time)
{
	if (sFailures++ < 20)
		printf("FAILED: %s: %s at %lld\n", where, what, time);
}


static bool
load_icu_backend()
{
	void* handle = dlopen("libroot-addon-icu.so", RTLD_LAZY);
	if (handle == NULL)
		return false;
	LocaleBackend* (*create)()
		= (LocaleBackend* (*)())dlsym(handle, "CreateInstance");
	if (create == NULL)
		return false;
	sICU = create();
	LocaleDataBridge* bridge = new LocaleDataBridge(false);
	sICU->Initialize(bridge);
	sBridge = &bridge->timeConversionDataBridge;
	return true;
}


static bool
is_icu_loaded()
{
	image_info info;
	int32 cookie = 0;
	while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
		if (strstr(info.name, "libroot-addon-icu") != NULL)
			return true;
	}
	return false;
}


static std::vector<std::string>
zone_ids()
{
	std::vector<std::string> list;
	StringEnumeration* zones = TimeZone::createEnumeration();
	UErrorCode error = U_ZERO_ERROR;
	while (const char* id = zones->next(NULL, error))
		list.push_back(id);
	delete zones;
	return list;
}


/*!	The locales ICU has data about, as far as libroot knows their kind of name.
	POSIX is the first.
*/
static std::vector<std::string>
locales()
{
	std::vector<std::string> list;
	for (int32_t i = 0; i < uloc_countAvailable(); i++) {
		const char* name = uloc_getAvailable(i);
		if (strlen(name) == 2 || (strlen(name) == 5 && name[2] == '_'))
			list.push_back(name);
	}
	std::sort(list.begin(), list.end());
	list.insert(list.begin(), "POSIX");
	return list;
}


static uint64 sRandom = 0x9e3779b97f4a7c15ULL;


static uint64
next_random()
{
	sRandom ^= sRandom << 13;
	sRandom ^= sRandom >> 7;
	sRandom ^= sRandom << 17;
	return sRandom;
}


static time_t
random_time()
{
	return kStart + (time_t)(next_random() % (uint64)(kEnd - kStart));
}


// #pragma mark - comparison


static bool
same_time(const struct tm& a, const struct tm& b)
{
	return a.tm_sec == b.tm_sec && a.tm_min == b.tm_min
		&& a.tm_hour == b.tm_hour && a.tm_mday == b.tm_mday
		&& a.tm_mon == b.tm_mon && a.tm_year == b.tm_year
		&& a.tm_wday == b.tm_wday && a.tm_yday == b.tm_yday
		&& a.tm_isdst == b.tm_isdst && a.tm_gmtoff == b.tm_gmtoff
		&& a.tm_zone != NULL && strcmp(a.tm_zone, b.tm_zone) == 0;
}


static void
compare_localtime(const char* where, time_t time)
{
	struct tm tm;
	struct tm expected;
	memset(&tm, 0x55, sizeof(tm));
	memset(&expected, 0xaa, sizeof(expected));
	localtime_r(&time, &tm);
	sICU->Localtime(&time, &expected);
	if (!same_time(tm, expected))
		fail(where, "localtime()", time);
	sChecks++;
}


static void
compare_mktime(const char* where, time_t time)
{
	struct tm tm;
	gmtime_r(&time, &tm);
	tm.tm_isdst = (int)(next_random() % 3) - 1;
	struct tm expected = tm;
	time_t result = mktime(&tm);
	time_t expectedResult;
	sICU->Mktime(&expected, expectedResult);
	if (result != expectedResult || !same_time(tm, expected))
		fail(where, "mktime()", time);
	sChecks++;
}


static void
compare_variables(const char* where)
{
	if (strcmp(tzname[0], sBridge->addrOfTZName[0]) != 0
		|| strcmp(tzname[1], sBridge->addrOfTZName[1]) != 0) {
		fail(where, (std::string("tzname ") + tzname[0] + " " + tzname[1]
			+ " instead of " + sBridge->addrOfTZName[0] + " "
			+ sBridge->addrOfTZName[1]).c_str(), 0);
	}
	if (timezone != *sBridge->addrOfTimezone)
		fail(where, "timezone", timezone);
	if ((daylight != 0) != (*sBridge->addrOfDaylight != 0))
		fail(where, "daylight", daylight);
	sChecks++;
}


// #pragma mark - the tests


/*!	Whether the tables in libroot belong to the ICU of this system. */
static void
test_versions()
{
	UErrorCode error = U_ZERO_ERROR;
	const char* data = TimeZone::getTZDataVersion(error);
	const char* file = "/boot/system/data/icu/" TIME_ZONE_ICU_VERSION "/"
		TIME_ZONE_ICU_DATA ".dat";
	printf("tables of ICU %s, data %s\n", TIME_ZONE_ICU_VERSION,
		TIME_ZONE_DATA_VERSION);
	if (strcmp(U_ICU_VERSION, TIME_ZONE_ICU_VERSION) != 0 || data == NULL
		|| strcmp(data, TIME_ZONE_DATA_VERSION) != 0
		|| access(file, R_OK) != 0) {
		printf("FAILED: The system has ICU %s, data %s. localtime() is slow "
			"until the\ntables of libroot are made again: run time_zone_test "
			"--generate, and put\nTimeZoneTables.h into "
			"src/system/libroot/posix/locale.\n", U_ICU_VERSION,
			data != NULL ? data : "unknown");
		sFailures++;
	}
}


/*!	What it is about: ICU is not loaded for the usual zones. */
static void
test_without_icu()
{
	static const char* const kZones[] = { ":Europe/Berlin", "America/New_York",
		":Asia/Kolkata", "UTC", "Australia/Lord_Howe" };
	static const char* const kLocales[] = { "POSIX", "en_US.UTF-8",
		"de_DE.UTF-8", "ar_EG" };
	const char* before = NULL;
	if (is_icu_loaded())
		before = "it was loaded already";
	else if (time(NULL) < 1704067200) {
		// (see TimeZoneNames)
		before = "the clock is not set";
	}
	for (size_t i = 0; before == NULL && i < B_COUNT_OF(kLocales); i++) {
		setlocale(LC_TIME, kLocales[i]);
		for (size_t j = 0; j < B_COUNT_OF(kZones); j++) {
			setenv("TZ", kZones[j], 1);
			time_t now = time(NULL);
			struct tm tm;
			localtime_r(&now, &tm);
			if (is_icu_loaded()) {
				fail(kZones[j], "ICU was loaded", now);
				i = B_COUNT_OF(kLocales);
				break;
			}
		}
	}
	setlocale(LC_TIME, "C");
	printf("localtime() without ICU: %s%s\n",
		before != NULL ? "not tested, " : "done", before != NULL ? before : "");
}


static void
test_zones(const std::vector<std::string>& ids, bool full)
{
	int64 transitions = 0;
	size_t count = 0;
	for (size_t i = 0; i < ids.size(); i += full ? 1 : 80, count++) {
		const char* id = ids[i].c_str();
		setenv("TZ", (":" + ids[i]).c_str(), 1);
		tzset();
		sICU->TZSet(id, NULL);
		compare_variables(id);

		std::vector<time_t> times;
		TimeZone* zone = TimeZone::createTimeZone(id);
		BasicTimeZone* basic = dynamic_cast<BasicTimeZone*>(zone);
		if (basic == NULL) {
			fail(id, "not a BasicTimeZone", 0);
			continue;
		}
		TimeZoneTransition transition;
		UDate date = (double)kStart * 1000;
		while (date < (double)kEnd * 1000
			&& basic->getNextTransition(date, false, transition)) {
			date = transition.getTime();
			times.push_back((time_t)(date / 1000));
			transitions++;
		}
		delete zone;

		for (size_t j = 0; j < times.size(); j++) {
			static const int kDistances[] = { -86400, -3601, -3600, -3599, -1,
				0, 1, 1799, 1800, 3599, 3600, 86400 };
			for (size_t k = 0; k < B_COUNT_OF(kDistances); k++)
				compare_localtime(id, times[j] + kDistances[k]);
		}
		for (int j = 0; j < (full ? 3000 : 100); j++)
			compare_localtime(id, random_time());
		// the turns of the years, where the rule for the future starts
		for (int year = 1900; year <= 2100; year++) {
			struct tm tm = {};
			tm.tm_year = year - 1900;
			tm.tm_mday = 1;
			time_t start = timegm(&tm);
			for (int j = -15; j <= 15; j += 3)
				compare_localtime(id, start + j * 3600);
			compare_localtime(id, start - 1);
		}
		// far away
		static const int64 kFar[] = { -12212553601LL, -12212553600LL,
			-12212553599LL, -12212500000LL, -12212400000LL, -9999999999LL,
			32503680000LL, 253402300800LL, 9007199254740LL, 9007199254741LL,
			9007199200000LL };
		for (size_t j = 0; j < B_COUNT_OF(kFar); j++)
			compare_localtime(id, kFar[j]);

		for (size_t j = 0; j < times.size(); j += 1 + times.size() / 40) {
			for (int k = -3; k <= 3; k++)
				compare_mktime(id, times[j] + k * 1800 + timezone);
		}
		for (int j = 0; j < 50; j++)
			compare_mktime(id, random_time());
		for (int j = 0; j < 20; j++)
			compare_localtime(id, random_time());
		compare_variables(id);
	}
	printf("%zu time zones with %" B_PRId64 " changes: done\n", count,
		transitions);
}


static void
test_names(const std::vector<std::string>& ids, bool full, bool all)
{
	const std::vector<std::string> names = locales();
	const time_t now = time(NULL);
	int64 count = 0;
	for (size_t i = 0; i < names.size(); i += full ? 1 : 20) {
		const char* name = names[i].c_str();
		const std::string encoding = names[i] + (i % 2 == 1 ? ".UTF-8" : "");
		if (setlocale(LC_TIME, encoding.c_str()) == NULL
			|| sICU->SetLocale(LC_TIME, name) == NULL) {
			fail(name, "setlocale()", 0);
			continue;
		}
		for (size_t j = all ? 0 : i % 61; j < ids.size(); j += all ? 1 : 61) {
			// (a name is only looked up for another zone than before)
			setenv("TZ", (":" + ids[j]).c_str(), 1);
			tzset();
			sICU->TZSet(ids[j].c_str(), NULL);
			std::string where = names[i] + " " + ids[j];
			compare_variables(where.c_str());
			compare_localtime(where.c_str(), now);
			compare_localtime(where.c_str(), now + 182 * 86400);
			count++;
		}
	}
	setlocale(LC_TIME, "C");
	sICU->SetLocale(LC_TIME, "POSIX");
	printf("%" B_PRId64 " names of zones in %s locales: done\n", count,
		full ? "all" : "some");
}


/*!	One program's life. The ICU backend gets what libroot passed on to it when
	it was the only one that knew time zones.
*/
static int
run_sequence(const std::vector<std::string>& ids, const char* systemZone,
	bool changeSystemZone)
{
	static const char* const kForms[] = { "", ":", "GMT", "gmt", "UTC", "CET",
		"MEZ", "EST", "EST5EDT", "CET-1CEST", "CET-1CEST,M3.5.0,M10.5.0/3",
		"GMT+3", "GMT-5:30", "UTC+2", "<+03>-3", ":UTC", ":GMT", ":CET",
		"Europe/Berlin", "europe/berlin", ":Europe/Berlin", ":europe/berlin",
		":Europe/London", "Europe/London", "W-SU", "NZ-CHAT", ":W-SU",
		"GMT+0", "GMT0", "Etc/GMT+5", ":Etc/GMT-14", "Nowhere/City",
		":Nowhere/City", ":/etc/localtime", "PST8PDT", "US/Pacific", "Zulu",
		"GMT+1", "ACT", "Etc/Unknown", " UTC" };
	static const char* const kLocales[] = { "POSIX", "en_US.UTF-8", "de_DE",
		"de", "fr_FR.UTF-8", "ja_JP", "en_AU.UTF-8", "de_DE@strings=messages",
		"en_US.ISO-8859-1", "sr_RS", "en_XX", "pt_BR" };

	std::string zone = systemZone;
	std::string history;
	for (int step = 0; step < 12; step++) {
		switch (next_random() % 8) {
			case 0:
			case 1:
			case 2:
			{
				const char* form
					= kForms[next_random() % B_COUNT_OF(kForms)];
				setenv("TZ", form, 1);
				history = history + "TZ=" + form + " ";
				break;
			}
			case 3:
			{
				std::string id = ids[next_random() % ids.size()];
				if (next_random() % 2 == 0)
					id = ":" + id;
				setenv("TZ", id.c_str(), 1);
				history = history + "TZ=" + id + " ";
				break;
			}
			case 4:
			case 5:
				unsetenv("TZ");
				history += "no TZ ";
				break;
			case 6:
			{
				const char* locale
					= kLocales[next_random() % B_COUNT_OF(kLocales)];
				const int category
					= next_random() % 3 == 0 ? LC_MESSAGES : LC_TIME;
				history = history + locale + " ";
				bool set = setlocale(category, locale) != NULL;
				if (set != (sICU->SetLocale(category, locale) != NULL)) {
					fail((history + (category == LC_TIME ? "time" : "messages"))
						.c_str(), set ? "setlocale() 1" : "setlocale() 0", 0);
				}
				break;
			}
			case 7:
				if (!changeSystemZone)
					break;
				zone = ids[next_random() % ids.size()];
				_kern_set_timezone(0, zone.c_str(), zone.size() + 1);
				history = history + "system: " + zone + " ";
				break;
		}

		sICU->TZSet(zone.c_str(), getenv("TZ"));
		const int first = next_random() % 4;
		if (first == 0)
			tzset();
		else if (first == 1)
			compare_mktime(history.c_str(), random_time());
		for (int i = 0; i < 5; i++)
			compare_localtime(history.c_str(), random_time());
		compare_localtime(history.c_str(), time(NULL));
		compare_variables(history.c_str());
		if (next_random() % 4 == 0)
			compare_mktime(history.c_str(), random_time());
		compare_variables(history.c_str());
		if (sFailures > 0)
			return 1;
	}
	return 0;
}


static void
test_sequences(const std::vector<std::string>& ids, int count)
{
	// (after the other tests; each child has the state of a program that
	// has not asked for the local time yet)
	char systemZone[B_FILE_NAME_LENGTH] = "GMT";
	int32 offset = 0;
	_kern_get_timezone(&offset, systemZone, sizeof(systemZone));
	const bool changeSystemZone = _kern_set_timezone(offset, systemZone,
		strlen(systemZone) + 1) == B_OK;

	int failed = 0;
	for (int i = 0; i < count; i++) {
		next_random();
		fflush(stdout);
		pid_t child = fork();
		if (child == 0) {
			disable_debugger(1);
			alarm(60);
			sFailures = 0;
			int result = run_sequence(ids, systemZone, changeSystemZone);
			fflush(stdout);
			_exit(result);
		}
		int status = -1;
		if (child < 0 || waitpid(child, &status, 0) != child || status != 0) {
			if (failed++ < 5)
				printf("FAILED: sequence %d, status %#x\n", i, status);
			sFailures++;
		}
		if (changeSystemZone) {
			_kern_set_timezone(offset, systemZone, strlen(systemZone) + 1);
		}
	}
	printf("%d sequences, %s changes of the system's time zone: done\n", count,
		changeSystemZone ? "with" : "without");
}


// #pragma mark - tables


static std::string sStrings(1, '\0');
	// (0 stands for no string)


static int
string_offset(const std::string& string)
{
	std::string terminated(string.c_str(), string.size() + 1);
	size_t position = sStrings.find(terminated, 1);
	if (position == std::string::npos) {
		position = sStrings.size();
		sStrings += terminated;
	}
	return position;
}


static std::string
zone_name(TimeZone* zone, bool dst, const Locale& locale)
{
	// as ICUTimeConversion does it
	UnicodeString name;
	zone->getDisplayName(dst, TimeZone::SHORT, locale, name);
	std::string result;
	name.toUTF8String(result);
	return result == "GMT+00:00" ? "GMT" : result;
}


static void
write_numbers(FILE* file, const char* type, const char* name,
	const std::vector<int>& values)
{
	fprintf(file, "static const %s %s[%zu] = {", type, name, values.size());
	for (size_t i = 0; i < values.size(); i++)
		fprintf(file, "%s%d,", i % 10 == 0 ? "\n\t" : " ", values[i]);
	fprintf(file, "\n};\n\n\n");
}


static bool
generate(const std::vector<std::string>& ids)
{
	typedef std::pair<std::string, std::string> Names;

	// from this day on, the names of today are valid
	const time_t kSince = 1704067200;
		// 2024-01-01
	const std::vector<std::string> localeNames = locales();
	UErrorCode error = U_ZERO_ERROR;

	if (!std::is_sorted(ids.begin(), ids.end())) {
		printf("the zones aren't sorted\n");
		return false;
	}

	std::vector<TimeZone*> zones;
	std::vector<int> standard;
	std::vector<int> dst;
	std::vector<int> offsets;
	TimeZoneNames* metaZones = TimeZoneNames::createInstance(Locale("en"),
		error);
	for (size_t i = 0; i < ids.size(); i++) {
		TimeZone* zone = TimeZone::createTimeZone(ids[i].c_str());
		zones.push_back(zone);
		standard.push_back(zone->getRawOffset() / 1000);
		dst.push_back(standard.back() + zone->getDSTSavings() / 1000);
		offsets.push_back(standard.back());
		offsets.push_back(dst.back());

		UnicodeString id;
		UnicodeString first;
		TimeZone::getCanonicalID(ids[i].c_str(), id, error);
		metaZones->getMetaZoneID(id, (double)kSince * 1000, first);
		for (time_t time = kSince; time < kEnd; time += 30 * 86400) {
			UnicodeString other;
			metaZones->getMetaZoneID(id, (double)time * 1000, other);
			if (other != first) {
				printf("%s changes its name after 2024\n", ids[i].c_str());
				return false;
			}
		}
	}
	std::sort(offsets.begin(), offsets.end());
	offsets.erase(std::unique(offsets.begin(), offsets.end()), offsets.end());

	std::vector<std::vector<std::string> > formats;
	std::vector<int> localeFormats;
	std::vector<std::vector<Names> > names;
		// by locale and zone, empty if it's the offset
	for (size_t i = 0; i < localeNames.size(); i++) {
		Locale locale = Locale::createCanonical(
			i == 0 ? "en_US_POSIX" : localeNames[i].c_str());
		std::vector<std::string> format;
		for (size_t j = 0; j < offsets.size(); j++) {
			SimpleTimeZone zone(offsets[j] * 1000, "Nowhere/City");
			format.push_back(zone_name(&zone, false, locale));
		}
		size_t index = std::find(formats.begin(), formats.end(), format)
			- formats.begin();
		if (index == formats.size())
			formats.push_back(format);
		localeFormats.push_back(index);

		names.push_back(std::vector<Names>());
		for (size_t j = 0; j < ids.size(); j++) {
			Names name(zone_name(zones[j], false, locale),
				zone_name(zones[j], true, locale));
			if (name.first.size() > 63 || name.second.size() > 63)
				return false;
#define OFFSET_NAME(offset) \
	format[std::find(offsets.begin(), offsets.end(), offset) - offsets.begin()]
			if (name.first == OFFSET_NAME(standard[j]))
				name.first.clear();
			if (name.second == OFFSET_NAME(dst[j]))
				name.second.clear();
			names.back().push_back(name);
		}
	}

	// Zones that have the same names in all locales make a group.
	std::map<std::vector<Names>, int> groups;
	std::vector<int> zoneGroups;
	std::vector<size_t> groupZones;
	bool unknownAdded = false;
	for (size_t i = 0; i < ids.size(); i++) {
		if (!unknownAdded && ids[i] > UCAL_UNKNOWN_ZONE_ID) {
			// ICU has it in its data, but not in the list we got
			zoneGroups.push_back(255);
			unknownAdded = true;
		}
		std::vector<Names> key;
		for (size_t j = 0; j < localeNames.size(); j++)
			key.push_back(names[j][i]);
		if (groups.find(key) == groups.end()) {
			int index = groups.size();
			groups[key] = index;
			groupZones.push_back(i);
		}
		zoneGroups.push_back(groups[key]);
	}

	std::vector<std::string> nameSets;
	std::vector<int> localeNameSets;
	std::vector<int> nameSetStarts;
	std::string nameRows;
	int nameCount = 0;
	for (size_t i = 0; i < localeNames.size(); i++) {
		std::string rows;
		int count = 0;
		for (size_t j = 0; j < groupZones.size(); j++) {
			const Names& name = names[i][groupZones[j]];
			if (name.first.empty() && name.second.empty())
				continue;
			char row[64];
			snprintf(row, sizeof(row), "%s{ %zu, %d, %d },",
				count % 3 == 0 ? "\n\t" : " ", j,
				name.first.empty() ? 0 : string_offset(name.first),
				name.second.empty() ? 0 : string_offset(name.second));
			rows += row;
			count++;
		}
		size_t index = std::find(nameSets.begin(), nameSets.end(), rows)
			- nameSets.begin();
		if (index == nameSets.size()) {
			nameSets.push_back(rows);
			nameSetStarts.push_back(nameCount);
			nameRows += rows;
			nameCount += count;
		}
		localeNameSets.push_back(index);
	}
	nameSetStarts.push_back(nameCount);

	if (groupZones.size() > 255 || formats.size() > 256
		|| nameSets.size() > 256) {
		printf("too many groups\n");
		return false;
	}

	FILE* file = fopen("TimeZoneTables.h", "w");
	fprintf(file, "/*\n"
		" * Copyright 2026, Haiku, Inc. All rights reserved.\n"
		" * Distributed under the terms of the MIT License.\n"
		" *\n"
		" * Generated by time_zone_test --generate with ICU %s: do not edit.\n"
		" */\n"
		"#ifndef _TIME_ZONE_TABLES_H\n"
		"#define _TIME_ZONE_TABLES_H\n\n\n"
		"#define TIME_ZONE_ICU_VERSION \"%s\"\n"
		"#define TIME_ZONE_ICU_DATA \"icudt%dl\"\n"
		"#define TIME_ZONE_DATA_VERSION \"%s\"\n\n\n"
		"namespace BPrivate {\n"
		"namespace Libroot {\n\n\n", U_ICU_VERSION, U_ICU_VERSION,
		U_ICU_VERSION_MAJOR_NUM, TimeZone::getTZDataVersion(error));
	fprintf(file, "static const int64 kTimeZoneNamesSince = %lldLL;\n\n\n",
		(long long)kSince);

	fprintf(file, "struct TimeZoneLocale {\n"
		"\tchar\tname[6];\n"
		"\tuint8\tformat;\n"
		"\tuint8\tnameSet;\n"
		"};\n\n\n"
		"static const TimeZoneLocale kTimeZoneLocales[%zu] = {",
		localeNames.size());
	std::vector<std::pair<std::string, size_t> > sorted;
	for (size_t i = 0; i < localeNames.size(); i++)
		sorted.push_back(std::make_pair(localeNames[i], i));
	std::sort(sorted.begin(), sorted.end());
	for (size_t i = 0; i < sorted.size(); i++) {
		fprintf(file, "%s{ \"%s\", %d, %d },", i % 3 == 0 ? "\n\t" : " ",
			sorted[i].first.c_str(), localeFormats[sorted[i].second],
			localeNameSets[sorted[i].second]);
	}
	fprintf(file, "\n};\n\n\n");

	fprintf(file, "// The names of a zone without one, by its offset.\n");
	write_numbers(file, "int32", "kTimeZoneOffsets", offsets);
	fprintf(file, "static const uint16 kTimeZoneOffsetNames[%zu][%zu] = {\n",
		formats.size(), offsets.size());
	for (size_t i = 0; i < formats.size(); i++) {
		fprintf(file, "\t{");
		for (size_t j = 0; j < offsets.size(); j++) {
			fprintf(file, "%s%d,", j % 10 == 0 ? "\n\t\t" : " ",
				string_offset(formats[i][j]));
		}
		fprintf(file, "\n\t},\n");
	}
	fprintf(file, "};\n\n\n");

	fprintf(file, "// Zones with the same names in all locales, by the index "
		"in ICU's list of zones.\n// 255: not a zone\n");
	write_numbers(file, "uint8", "kTimeZoneGroups", zoneGroups);
	fprintf(file, "struct TimeZoneName {\n"
		"\tuint8\tgroup;\n"
		"\tuint16\tstandard;\n"
		"\tuint16\tdst;\n"
		"\t\t// 0, if it is that of the offset\n"
		"};\n\n\n"
		"static const TimeZoneName kTimeZoneNames[%d] = {%s\n};\n\n\n",
		nameCount, nameRows.c_str());
	fprintf(file, "// The first name of each set, and the end.\n");
	write_numbers(file, "uint16", "kTimeZoneNameSets", nameSetStarts);

	if (sStrings.size() > 65535) {
		printf("too many strings\n");
		return false;
	}
	fprintf(file, "static const char kTimeZoneStrings[] =");
	std::string line;
	for (size_t start = 0; start < sStrings.size();) {
		std::string escaped;
		size_t end = sStrings.find('\0', start) + 1;
		for (; start < end; start++) {
			unsigned char c = sStrings[start];
			char number[8];
			snprintf(number, sizeof(number), "\\%03o", c);
			if (c < 0x20 || c >= 0x7f || c == '"' || c == '\\' || c == '?')
				escaped += number;
			else
				escaped += c;
		}
		if (!line.empty() && line.size() + escaped.size() > 74) {
			fprintf(file, "\n\t\"%s\"", line.c_str());
			line.clear();
		}
		line += escaped;
	}
	fprintf(file, "\n\t\"%s\"", line.c_str());
	fprintf(file, ";\n\n\n"
		"}\t// namespace Libroot\n"
		"}\t// namespace BPrivate\n\n\n"
		"#endif\t// _TIME_ZONE_TABLES_H\n");
	fclose(file);
	printf("%zu locales, %zu formats of %zu offsets, %zu groups of zones, %zu "
		"sets of %d names, %zu bytes of strings\n", localeNames.size(),
		formats.size(), offsets.size(), groupZones.size(), nameSets.size(),
		nameCount, sStrings.size());
	return true;
}


int
main(int argc, char** argv)
{
	const char* option = argc > 1 ? argv[1] : "";
	const bool all = strcmp(option, "--all") == 0;
	const bool generateTables = strcmp(option, "--generate") == 0;
	const bool sequences = strcmp(option, "--sequences") == 0;

	const bool full = all || strcmp(option, "--full") == 0;

	disable_debugger(1);
	alarm(all ? 3600 : full || sequences || generateTables ? 900 : 55);
	if (!generateTables && !sequences)
		test_without_icu();

	// ICU takes its default locale from the environment, if there is no other.
	setlocale(LC_ALL, "C");
	unsetenv("TZ");
	if (!load_icu_backend()) {
		printf("The ICU backend can't be loaded.\n");
		return 1;
	}
	const std::vector<std::string> ids = zone_ids();
	if (generateTables)
		return generate(ids) ? 0 : 1;

	if (sequences)
		test_sequences(ids, argc > 2 ? atoi(argv[2]) : 300);
	else {
		test_versions();
		test_zones(ids, full);
		test_names(ids, full, all);
		// The sequences need a program that has not used a time zone yet.
		fflush(stdout);
		if (system((std::string(argv[0]) + 
				+ (full ? " --sequences 300" : " --sequences 8")).c_str())
				!= 0) {
			sFailures++;
		}
	}

	if (sequences)
		return sFailures > 0 ? 1 : 0;

	UErrorCode error = U_ZERO_ERROR;
	printf("%" B_PRId64 " comparisons with ICU %s, data %s: %d FAILED\n",
		sChecks, U_ICU_VERSION, TimeZone::getTZDataVersion(error), sFailures);
	return sFailures > 0 ? 1 : 0;
}
