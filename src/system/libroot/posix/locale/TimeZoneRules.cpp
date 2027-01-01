/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Reads the rules of a time zone from the data file that belongs to ICU, and
	answers as ICU's OlsonTimeZone and SimpleTimeZone classes do. Loading ICU
	for this takes most of the time of a small tool like ls.

	time_zone_test compares every zone with ICU. If the data doesn't look as
	expected, nothing is set and the caller has to use ICU itself.
*/


#include "TimeZoneRules.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include <syscalls.h>
#include <vm_defs.h>

#include "TimeZoneNames.h"


namespace BPrivate {
namespace Libroot {


static const int64 kSecondsPerDay = 24 * 60 * 60;


static int32
month_length(int32 year, int32 month)
{
	static const uint8 kLengths[]
		= { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
	if (month == 1 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))
		return 29;
	return kLengths[month];
}


/*!	The Gregorian date of a number of days since 1970. \a _month starts at 0. */
static void
day_to_date(int64 day, int32& _year, int32& _month, int32& _day)
{
	// Count years from March on, so that a leap day is the last one.
	day += 719468;
		// since 0000-03-01
	int64 era = (day >= 0 ? day : day - 146096) / 146097;
	int32 dayOfEra = day - era * 146097;
	int32 yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524
		- dayOfEra / 146096) / 365;
	int32 dayOfYear = dayOfEra
		- (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
	int32 month = (5 * dayOfYear + 2) / 153;
	_day = dayOfYear - (153 * month + 2) / 5 + 1;
	_month = month < 10 ? month + 2 : month - 10;
	_year = yearOfEra + era * 400 + (_month <= 1 ? 1 : 0);
}


static int64
year_start(int32 year)
{
	int64 before = (int64)year - 1;
	return (before * 365 + before / 4 - before / 100 + before / 400 - 719162)
		* kSecondsPerDay;
}


/*!	The value in ICU's binary format for resources: a type and either an offset
	or the value itself.
*/
enum {
	TYPE_BINARY		= 1,
	TYPE_TABLE		= 2,
	TYPE_TABLE16	= 5,
	TYPE_STRING		= 6,
	TYPE_INT		= 7,
	TYPE_ARRAY		= 8,
	TYPE_ARRAY16	= 9,
	TYPE_INT_VECTOR	= 14
};


/*!	The mapped file, and ICU's zoneinfo64 resource in it. Every offset read from
	it is checked.
*/
class ZoneInfoFile {
public:
								ZoneInfoFile();
								~ZoneInfoFile();

			bool				Init();
			bool				Load(const char* id, TimeZoneRules& rules);

private:
			struct Resource {
				const uint8*	data;
				size_t			size;
			};

			bool				_FindFile(const char* name, Resource& _file);
	static	bool				_SkipHeader(Resource& file,
									const char* format);

			const uint32*		_Words(uint32 offset, uint32 count) const;
			const uint16*		_Units(uint32 offset, uint32 count) const;
			bool				_TableItem(uint32 table, const char* key,
									uint32& _item) const;
			bool				_ArrayItem(uint32 array, uint32 index,
									uint32& _item, uint32* _count = NULL) const;
			bool				_Compare(uint32 string, const char* other,
									int& _result) const;
			bool				_Numbers(uint32 table, const char* key,
									const int32*& _numbers,
									uint32& _count) const;
			bool				_LoadRule(uint32 zone, uint32 rules,
									TimeZoneRules& target) const;

private:
			void*				fMapping;
			size_t				fSize;
			Resource			fZoneInfo;
			const uint16*		fUnits;
			uint32				fUnitCount;
			uint32				fKeysEnd;
};


ZoneInfoFile::ZoneInfoFile()
	:
	fMapping(MAP_FAILED),
	fSize(0)
{
}


ZoneInfoFile::~ZoneInfoFile()
{
	if (fMapping != MAP_FAILED)
		munmap(fMapping, fSize);
}


bool
ZoneInfoFile::Init()
{
#if __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
	return false;
#endif

	// Not open() and close(): a thread that is cancelled would end in there,
	// with the locks of the callers.
	int fd = _kern_open(AT_FDCWD, kTimeZoneDataFile, O_RDONLY | O_CLOEXEC, 0);
	if (fd < 0)
		return false;
	struct stat stat;
	if (fstat(fd, &stat) == 0 && stat.st_size > 0) {
		fSize = stat.st_size;
		// mmap() asks the runtime loader for the caller's image name. A
		// library initializer can hold the loader lock and need this zone.
		void* address = NULL;
		if (_kern_map_file("time zone data", &address, B_RANDOMIZED_ANY_ADDRESS,
				fSize, B_READ_AREA, REGION_NO_PRIVATE_MAP, false, fd, 0) >= 0) {
			fMapping = address;
		}
	}
	_kern_close(fd);
	if (fMapping == MAP_FAILED)
		return false;

	if (!_FindFile(kTimeZoneResource, fZoneInfo)
		|| !_SkipHeader(fZoneInfo, "ResB")) {
		return false;
	}

	// the root's item, then: number of these, end of the keys, ..., end of the
	// 16 bit units
	const uint32* words = _Words(0, 8);
	if (words == NULL || (words[1] & 0xff) < 7)
		return false;
	uint32 keysEnd = words[2];
	uint32 unitsEnd = words[7];
	if (keysEnd > unitsEnd || unitsEnd > fZoneInfo.size / 4)
		return false;
	fKeysEnd = keysEnd * 4;
	fUnits = (const uint16*)(fZoneInfo.data + fKeysEnd);
	fUnitCount = (unitsEnd - keysEnd) * 2;

	// The names of the zones are in a table of ours, which has to be of the
	// same version.
	uint32 version;
	int difference;
	return _TableItem(words[0], "TZVersion", version)
		&& _Compare(version, kTimeZoneDataVersion, difference)
		&& difference == 0;
}


/*!	Looks up one of the files the data file is made of. */
bool
ZoneInfoFile::_FindFile(const char* name, Resource& _file)
{
	Resource package = { (const uint8*)fMapping, fSize };
	if (!_SkipHeader(package, "CmnD") || package.size < 4)
		return false;

	struct Entry {
		uint32	name;
		uint32	data;
	};
	uint32 count = *(const uint32*)package.data;
	const Entry* entries = (const Entry*)(package.data + 4);
	if (count > (package.size - 4) / sizeof(Entry))
		return false;

	const size_t nameSize = strlen(name) + 1;
	uint32 lower = 0;
	uint32 upper = count;
	while (lower < upper) {
		uint32 middle = (lower + upper) / 2;
		uint32 offset = entries[middle].name;
		if (offset > package.size || package.size - offset < nameSize)
			return false;
		int difference = strncmp(name, (const char*)package.data + offset,
			nameSize);
		if (difference == 0) {
			uint32 start = entries[middle].data;
			uint32 end = middle + 1 < count
				? entries[middle + 1].data : package.size;
			if (start % 4 != 0 || start > end || end > package.size)
				return false;
			_file.data = package.data + start;
			_file.size = end - start;
			return true;
		}
		if (difference < 0)
			upper = middle;
		else
			lower = middle + 1;
	}
	return false;
}


/*!	Skips the header every ICU data file has, if it is one of the given
	\a format and made for this kind of processor.
*/
/*static*/ bool
ZoneInfoFile::_SkipHeader(Resource& file, const char* format)
{
	const uint8* data = file.data;
	if (file.size < 24 || data[2] != 0xda || data[3] != 0x27
		|| data[8] != 0 /* little endian */ || data[9] != 0 /* ASCII */
		|| data[10] != 2 /* bytes per UTF-16 unit */
		|| memcmp(data + 12, format, 4) != 0) {
		return false;
	}
	// (the version of the format)
	if (format[0] == 'R' ? data[16] != 2 : data[16] != 1)
		return false;

	size_t headerSize = *(const uint16*)data;
	if (headerSize > file.size || headerSize % 4 != 0)
		return false;
	file.data += headerSize;
	file.size -= headerSize;
	return true;
}


inline const uint32*
ZoneInfoFile::_Words(uint32 offset, uint32 count) const
{
	uint32 available = fZoneInfo.size / 4;
	if (offset > available || count > available - offset)
		return NULL;
	return (const uint32*)fZoneInfo.data + offset;
}


inline const uint16*
ZoneInfoFile::_Units(uint32 offset, uint32 count) const
{
	if (offset > fUnitCount || count > fUnitCount - offset)
		return NULL;
	return fUnits + offset;
}


static inline uint32
resource_type(uint32 resource)
{
	return resource >> 28;
}


static inline uint32
resource_offset(uint32 resource)
{
	return resource & 0x0fffffff;
}


/*!	Compares a string, which is short, with an ASCII one. */
bool
ZoneInfoFile::_Compare(uint32 string, const char* other, int& _result) const
{
	if (resource_type(string) != TYPE_STRING)
		return false;

	uint32 offset = resource_offset(string);
	for (;; offset++, other++) {
		const uint16* unit = _Units(offset, 1);
		if (unit == NULL || *unit >= 0x80)
			return false;
		if (*unit != (uint8)*other || *unit == 0) {
			_result = (int)*unit - (uint8)*other;
			return true;
		}
	}
}


/*!	Finds the item \a key of a table. (The tables here have a few entries only.)
*/
bool
ZoneInfoFile::_TableItem(uint32 table, const char* key, uint32& _item) const
{
	const bool small = resource_type(table) == TYPE_TABLE16;
	if (!small && resource_type(table) != TYPE_TABLE)
		return false;

	const uint32 offset = resource_offset(table);
	const uint32* words = NULL;
	const uint16* keys;
	uint32 count;
	if (small) {
		keys = _Units(offset, 1);
		if (keys == NULL)
			return false;
		count = *keys;
		keys = _Units(offset + 1, count * 2);
	} else {
		words = _Words(offset, 1);
		if (words == NULL)
			return false;
		count = *(const uint16*)words;
		// the count and the keys fill up a number of words
		const uint32 keyWords = (count + 2) / 2;
		words = _Words(offset, keyWords + count);
		if (words == NULL)
			return false;
		keys = (const uint16*)words + 1;
		words += keyWords;
	}
	if (keys == NULL)
		return false;

	const size_t keySize = strlen(key) + 1;
	for (uint32 i = 0; i < count; i++) {
		if (keys[i] > fKeysEnd || fKeysEnd - keys[i] < keySize
			|| strncmp((const char*)fZoneInfo.data + keys[i], key, keySize)
				!= 0) {
			continue;
		}
		_item = small ? (uint32)TYPE_STRING << 28 | keys[count + i] : words[i];
		return true;
	}
	return false;
}


bool
ZoneInfoFile::_ArrayItem(uint32 array, uint32 index, uint32& _item,
	uint32* _count) const
{
	const uint32 offset = resource_offset(array);
	if (resource_type(array) == TYPE_ARRAY16) {
		const uint16* units = _Units(offset, 1);
		if (units == NULL)
			return false;
		uint32 count = *units;
		if (_count != NULL)
			*_count = count;
		units = _Units(offset + 1, count);
		if (units == NULL || index >= count)
			return false;
		_item = (uint32)TYPE_STRING << 28 | units[index];
		return true;
	}

	if (resource_type(array) != TYPE_ARRAY)
		return false;
	const uint32* words = _Words(offset, 1);
	if (words == NULL)
		return false;
	uint32 count = *words;
	if (_count != NULL)
		*_count = count;
	words = _Words(offset + 1, count);
	if (words == NULL || index >= count)
		return false;
	_item = words[index];
	return true;
}


/*!	Returns an array of numbers, or none if \a table doesn't have \a key. */
bool
ZoneInfoFile::_Numbers(uint32 table, const char* key, const int32*& _numbers,
	uint32& _count) const
{
	_count = 0;
	uint32 item;
	if (!_TableItem(table, key, item))
		return true;
	if (resource_type(item) != TYPE_INT_VECTOR)
		return false;
	uint32 offset = resource_offset(item);
	const uint32* words = _Words(offset, 1);
	if (words == NULL)
		return false;
	_count = *words;
	_numbers = (const int32*)_Words(offset + 1, _count);
	return _numbers != NULL;
}


/*!	Reads the rule that is valid after the last transition in the list. */
bool
ZoneInfoFile::_LoadRule(uint32 zone, uint32 rules, TimeZoneRules& target) const
{
	target.fHasFinalRule = false;
	uint32 nameItem;
	if (!_TableItem(zone, "finalRule", nameItem))
		return true;

	char name[32];
	if (resource_type(nameItem) != TYPE_STRING)
		return false;
	for (size_t i = 0;; i++) {
		const uint16* unit = _Units(resource_offset(nameItem) + i, 1);
		if (unit == NULL || *unit >= 0x80 || i == sizeof(name))
			return false;
		name[i] = *unit;
		if (*unit == 0)
			break;
	}

	uint32 raw;
	uint32 year;
	const int32* values;
	uint32 count;
	if (!_TableItem(zone, "finalRaw", raw) || resource_type(raw) != TYPE_INT
		|| !_TableItem(zone, "finalYear", year)
		|| resource_type(year) != TYPE_INT
		|| !_Numbers(rules, name, values, count) || count != 11) {
		return false;
	}
	year = resource_offset(year);
	if (year < 1970 || year > 10000)
		return false;

	target.fFinalRawOffset = (int32)(raw << 4) >> 4;
	target.fFinalStart = year_start(year);
	target.fFinalStartRule.Decode(values);
	target.fFinalEndRule.Decode(values + 5);
	target.fFinalSavings = values[10];
	if (target.fFinalStartRule.day == 0 || target.fFinalEndRule.day == 0
		|| target.fFinalSavings <= 0
		|| target.fFinalSavings > kSecondsPerDay) {
		// there is none, or ICU would do something else with it
		return false;
	}
	target.fHasFinalRule = true;
	return true;
}


static inline int64
join_halves(int32 high, int32 low)
{
	return (int64)((uint64)(uint32)high << 32 | (uint32)low);
}


bool
ZoneInfoFile::Load(const char* id, TimeZoneRules& rules)
{
	uint32 root = *_Words(0, 1);
	uint32 names;
	uint32 zones;
	uint32 ruleTable;
	uint32 count;
	uint32 item;
	if (!_TableItem(root, "Names", names) || !_TableItem(root, "Zones", zones)
		|| !_TableItem(root, "Rules", ruleTable)
		|| !_ArrayItem(names, 0, item, &count)) {
		return false;
	}

	uint32 lower = 0;
	uint32 upper = count;
	while (true) {
		if (lower >= upper)
			return false;
		uint32 middle = (lower + upper) / 2;
		int difference;
		if (!_ArrayItem(names, middle, item)
			|| !_Compare(item, id, difference)) {
			return false;
		}
		if (difference == 0) {
			rules.fIndex = middle;
			break;
		}
		if (difference > 0)
			upper = middle;
		else
			lower = middle + 1;
	}

	uint32 zone;
	if (!_ArrayItem(zones, rules.fIndex, zone))
		return false;
	if (resource_type(zone) == TYPE_INT) {
		// another name of the same zone
		if (!_ArrayItem(zones, resource_offset(zone), zone))
			return false;
	}

	// Transitions before 1901 and after 2038 are pairs of 32 bit numbers, the
	// more significant first.
	const int32* early;
	const int32* transitions;
	const int32* late;
	const int32* offsets;
	uint32 earlyCount;
	uint32 transitionCount;
	uint32 lateCount;
	uint32 offsetCount;
	if (!_Numbers(zone, "transPre32", early, earlyCount)
		|| !_Numbers(zone, "trans", transitions, transitionCount)
		|| !_Numbers(zone, "transPost32", late, lateCount)
		|| !_Numbers(zone, "typeOffsets", offsets, offsetCount)
		|| earlyCount % 2 != 0 || lateCount % 2 != 0 || offsetCount % 2 != 0
		|| offsetCount < 2 || offsetCount > 512 || earlyCount > 10000
		|| transitionCount > 10000 || lateCount > 10000) {
		return false;
	}
	const uint32 total = earlyCount / 2 + transitionCount + lateCount / 2;

	const uint8* types = NULL;
	if (total > 0) {
		if (!_TableItem(zone, "typeMap", item)
			|| resource_type(item) != TYPE_BINARY) {
			return false;
		}
		const uint32* words = _Words(resource_offset(item), 1);
		if (words == NULL || *words != total
			|| _Words(resource_offset(item) + 1, (total + 3) / 4) == NULL) {
			return false;
		}
		types = (const uint8*)(words + 1);
		for (uint32 i = 0; i < total; i++) {
			if (types[i] >= offsetCount / 2)
				return false;
		}
	}

	if (!_LoadRule(zone, ruleTable, rules))
		return false;

	rules.fData = malloc(total * (sizeof(int64) + 1)
		+ offsetCount * sizeof(int32));
	if (rules.fData == NULL)
		return false;
	rules.fTransitions = (int64*)rules.fData;
	rules.fTypeOffsets = (int32*)(rules.fTransitions + total);
	rules.fTypes = (uint8*)(rules.fTypeOffsets + offsetCount);
	rules.fTransitionCount = total;

	int64* target = rules.fTransitions;
	for (uint32 i = 0; i < earlyCount; i += 2)
		*target++ = join_halves(early[i], early[i + 1]);
	for (uint32 i = 0; i < transitionCount; i++)
		*target++ = transitions[i];
	for (uint32 i = 0; i < lateCount; i += 2)
		*target++ = join_halves(late[i], late[i + 1]);
	memcpy(rules.fTypeOffsets, offsets, offsetCount * sizeof(int32));
	if (total > 0)
		memcpy(rules.fTypes, types, total);
	return true;
}


// #pragma mark - TimeZoneRules::Rule


enum {
	// what a rule's time is: local time, that without DST, or UTC
	RULE_TIME_WALL,
	RULE_TIME_STANDARD,
	RULE_TIME_UTC
};


enum {
	MODE_DAY,
		// the given day of the month
	MODE_WEEKDAY_FROM,
		// the first such weekday at or after the day
	MODE_WEEKDAY_UNTIL
		// the last such weekday at or before the day
};


void
TimeZoneRules::Rule::Decode(const int32* values)
{
	month = values[0];
	day = values[1];
	dayOfWeek = values[2];
	time = values[3];
	timeMode = values[4];

	if (month < 0 || month > 11 || day < -31 || day > 31 || dayOfWeek < -7
		|| dayOfWeek > 0 || time < 0 || time > kSecondsPerDay || timeMode < 0
		|| timeMode > RULE_TIME_UTC) {
		// (a positive weekday would be one more mode, that no zone uses)
		day = 0;
		return;
	}

	mode = MODE_DAY;
	if (dayOfWeek < 0) {
		dayOfWeek = -dayOfWeek;
		mode = day > 0 ? MODE_WEEKDAY_FROM : MODE_WEEKDAY_UNTIL;
		day = abs(day);
	}
}


/*!	Returns whether a time is before (< 0), at, or after the rule's in the same
	year. \a seconds are those of the day and may be less or more than a day
	has.
*/
int32
TimeZoneRules::Rule::Compare(int32 month, int32 monthLength,
	int32 previousMonthLength, int32 day, int32 dayOfWeek,
	int32 seconds) const
{
	while (seconds >= kSecondsPerDay) {
		seconds -= kSecondsPerDay;
		dayOfWeek = 1 + dayOfWeek % 7;
		if (++day > monthLength) {
			day = 1;
			month++;
		}
	}
	while (seconds < 0) {
		seconds += kSecondsPerDay;
		dayOfWeek = 1 + (dayOfWeek + 5) % 7;
		if (--day < 1) {
			day = previousMonthLength;
			month--;
		}
	}

	if (month != this->month)
		return month < this->month ? -1 : 1;

	int32 ruleDay = min_c(this->day, monthLength);
	if (mode == MODE_WEEKDAY_FROM)
		ruleDay += (49 + this->dayOfWeek - ruleDay - dayOfWeek + day) % 7;
	else if (mode == MODE_WEEKDAY_UNTIL)
		ruleDay -= (49 - this->dayOfWeek + ruleDay + dayOfWeek - day) % 7;

	if (day != ruleDay)
		return day < ruleDay ? -1 : 1;
	if (seconds != time)
		return seconds < time ? -1 : 1;
	return 0;
}


// #pragma mark - TimeZoneRules


TimeZoneRules::TimeZoneRules()
	:
	fIndex(-1),
	fData(NULL),
	fTransitionCount(0),
	fHasFinalRule(false)
{
}


TimeZoneRules::~TimeZoneRules()
{
	_Unset();
}


void
TimeZoneRules::_Unset()
{
	free(fData);
	fData = NULL;
	fIndex = -1;
}


status_t
TimeZoneRules::SetTo(const char* id)
{
	_Unset();

	// ICU would look for its data there.
	if (getenv("ICU_DATA") != NULL || getenv("ICU_TIMEZONE_FILES_DIR") != NULL)
		return B_NOT_SUPPORTED;

	ZoneInfoFile file;
	if (!file.Init() || !file.Load(id, *this)) {
		_Unset();
		return B_NOT_SUPPORTED;
	}
	return B_OK;
}


void
TimeZoneRules::Swap(TimeZoneRules& other)
{
	char copy[sizeof(TimeZoneRules)];
	memcpy(copy, (void*)this, sizeof(copy));
	memcpy((void*)this, (void*)&other, sizeof(copy));
	memcpy((void*)&other, copy, sizeof(copy));
}


/*!	The index of the offsets that are valid after \a transition, or for -1
	before the first one.
*/
inline int32
TimeZoneRules::_TypeAt(int32 transition) const
{
	return transition >= 0 ? fTypes[transition] : 0;
}


void
TimeZoneRules::GetOffset(int64 time, int32& _raw, int32& _dst) const
{
	if (fHasFinalRule && time >= fFinalStart) {
		_raw = fFinalRawOffset;
		_dst = _FinalDST(time);
		return;
	}

	// find the last transition that is not after the time
	int32 lower = -1;
	int32 upper = fTransitionCount - 1;
	while (lower < upper) {
		int32 middle = (lower + upper + 1) / 2;
		if (fTransitions[middle] <= time)
			lower = middle;
		else
			upper = middle - 1;
	}

	int32 type = _TypeAt(lower);
	_raw = fTypeOffsets[type * 2];
	_dst = fTypeOffsets[type * 2 + 1];
}


int32
TimeZoneRules::_FinalDST(int64 time) const
{
	time += fFinalRawOffset;
	int64 daysSince1970 = time / kSecondsPerDay;
	int32 seconds = time % kSecondsPerDay;
	if (seconds < 0) {
		seconds += kSecondsPerDay;
		daysSince1970--;
	}

	int32 year;
	int32 month;
	int32 day;
	day_to_date(daysSince1970, year, month, day);
	int32 dayOfWeek = (daysSince1970 + 4) % 7;
		// 1970-01-01 was a Thursday; Sunday is 1
	if (dayOfWeek < 0)
		dayOfWeek += 7;
	dayOfWeek++;
	const int32 monthLength = month_length(year, month);
	const int32 previousMonthLength = month > 0
		? month_length(year, month - 1) : 31;

	const Rule& start = fFinalStartRule;
	const Rule& end = fFinalEndRule;
	const bool started = start.Compare(month, monthLength, previousMonthLength,
		day, dayOfWeek, seconds
			- (start.timeMode == RULE_TIME_UTC ? fFinalRawOffset : 0)) >= 0;
	const bool ended = end.Compare(month, monthLength, previousMonthLength,
		day, dayOfWeek, seconds
			+ (end.timeMode == RULE_TIME_WALL ? fFinalSavings
				: end.timeMode == RULE_TIME_UTC ? -fFinalRawOffset : 0)) >= 0;

	// in the south, summer goes over the end of the year
	const bool south = start.month > end.month;
	const bool isDST = south ? started || !ended : started && !ended;
	return isDST ? fFinalSavings : 0;
}


/*!	Whether there is DST at any time of the year of \a now. */
bool
TimeZoneRules::UsesDST(int64 now) const
{
	if (fHasFinalRule && now >= fFinalStart)
		return true;

	int32 year;
	int32 month;
	int32 day;
	day_to_date(now >= 0 ? now / kSecondsPerDay
		: -((-now + kSecondsPerDay - 1) / kSecondsPerDay), year, month, day);
	const int64 start = year_start(year);
	const int64 end = year_start(year + 1);
	for (int32 i = 0; i < fTransitionCount && fTransitions[i] < end; i++) {
		if ((fTransitions[i] >= start
				&& fTypeOffsets[_TypeAt(i) * 2 + 1] != 0)
			|| (fTransitions[i] > start
				&& fTypeOffsets[_TypeAt(i - 1) * 2 + 1] != 0)) {
			return true;
		}
	}
	return false;
}


/*!	By how much the clock is changed for DST. */
int32
TimeZoneRules::DSTSavings(int64 now) const
{
	if (fHasFinalRule)
		return fFinalSavings;
	return UsesDST(now) ? 60 * 60 : 0;
}


}	// namespace Libroot
}	// namespace BPrivate
