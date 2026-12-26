/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "LazyLocaleBackend.h"

#include <ctype.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <wchar.h>

#include <new>

#include <ErrnoMaintainer.h>
#include <LocaleData.h>
#include <timelocal.h>

#include "GregorianTime.h"
#include "LocaleTables.h"
#include "TimeZoneNames.h"


extern "C" struct tm* __gmtime_r_fallback(const time_t* timep, struct tm* tmp);
extern "C" time_t __mktime_fallback(struct tm* tmp);
extern "C" time_t __timegm_fallback(struct tm* tmp);
	// localtime_fallback.c


namespace BPrivate {
namespace Libroot {


// Held while an ICU backend is made or told about a changed locale. Not while
// its add-on is loaded: a thread that is initializing a library holds the
// runtime loader's lock and may want this one.
static recursive_lock sICULock = RECURSIVE_LOCK_INITIALIZER("ICU locale");
static thread_id sICUCreator = -1;
static pthread_once_t sForkHookOnce = PTHREAD_ONCE_INIT;

// Guards the time zone of every backend.
static mutex sTimeZoneLock = MUTEX_INITIALIZER("locale time zone");


static void
reinit_icu_lock()
{
	recursive_lock_init(&sICULock, "ICU locale");
	sICUCreator = -1;
	mutex_init(&sTimeZoneLock, "locale time zone");
}


static void
register_fork_hook()
{
	pthread_atfork(NULL, NULL, &reinit_icu_lock);
}


/*!	Whether the calling thread is making an ICU backend. ICU then asks for the
	program's locale to choose its default one. It has to see what it did when
	setlocale() loaded it: a program whose locale is not set yet, so that it
	takes the default from the environment.
*/
/*static*/ bool
LazyLocaleBackend::IsCreatingICU()
{
	thread_id creator = __atomic_load_n(&sICUCreator, __ATOMIC_RELAXED);
	return creator >= 0 && creator == find_thread(NULL);
}


/*!	Finds the entry for \a name, a "ll" or "ll_CC" of \a length characters, in
	a sorted table.
*/
template<typename Entry, size_t kCount>
static const Entry*
find_entry(const Entry (&table)[kCount], const char* name, size_t length)
{
	size_t lower = 0;
	size_t upper = kCount;
	while (lower < upper) {
		size_t middle = (lower + upper) / 2;
		int compare = strncmp(name, table[middle].name, length);
		if (compare == 0 && length < sizeof(table[0].name)
			&& table[middle].name[length] != '\0') {
			compare = -1;
		}
		if (compare == 0)
			return &table[middle];
		if (compare < 0)
			upper = middle;
		else
			lower = middle + 1;
	}
	return NULL;
}


/*!	Whether \a name is one of the names this backend can tell to be valid by
	itself: a language ICU knows, optionally a country, and UTF-8, which is
	also the encoding when none is given. \a _codeset is set to the
	encoding in \a name or NULL.
*/
static bool
is_known_locale(const char* name, const char*& _codeset)
{
	if (name[0] == '\0' || name[1] == '\0'
		|| find_entry(kLanguages, name, 2) == NULL) {
		return false;
	}
	name += 2;

	if (*name == '_') {
		if (name[1] < 'A' || name[1] > 'Z' || name[2] < 'A' || name[2] > 'Z')
			return false;
		name += 3;
	}

	_codeset = NULL;
	if (*name == '\0')
		return true;
	if (*name != '.' || (strcasecmp(name + 1, "UTF-8") != 0
			&& strcasecmp(name + 1, "UTF8") != 0)) {
		return false;
	}
	_codeset = name + 1;
	return true;
}


static inline bool
is_posix_name(const char* name)
{
	return strcasecmp(name, "POSIX") == 0 || strcasecmp(name, "C") == 0;
}


/*!	Whether the names of months and days in the locale \a name are those of
	the POSIX locale. (Other English ones have "Sept" or "am", for example.)
*/
static bool
has_posix_time_names(const char* name)
{
	const char* unused;
	size_t length = strcspn(name, ".");
	return is_known_locale(name, unused)
		&& ((length == 2 && strncmp(name, "en", 2) == 0)
			|| (length == 5 && strncmp(name, "en_US", 5) == 0));
}


/*!	Whether the POSIX locale can collate \a string. (As in the ICU backend: a
	byte that isn't ASCII is noticed where char is signed, a wide character
	everywhere.)
*/
static bool
is_ascii(const char* string)
{
#ifndef __CHAR_UNSIGNED__
	for (; *string != '\0'; string++) {
		if (*string < 0)
			return false;
	}
#endif
	return true;
}


static bool
is_ascii(const wchar_t* string)
{
	for (; *string != 0; string++) {
		if (*string > 127)
			return false;
	}
	return true;
}


/*!	Compares \a a and \a b as ICU does with the root locale's collation, whose
	order for ASCII most languages keep: by the characters alone first, then
	by lower and upper case. Control characters are ignored.
	Returns \c false if one of the strings is not ASCII.
*/
template<typename Char, typename UnsignedChar>
static bool
compare_ascii(const Char* _a, const Char* _b, int& result)
{
	const UnsignedChar* a = (const UnsignedChar*)_a;
	const UnsignedChar* b = (const UnsignedChar*)_b;
	int difference = 0;
	int caseDifference = 0;

	while (true) {
		// the next characters that count
		uint32 charA, charB;
		uint8 weightA = 0;
		uint8 weightB = 0;
		while ((charA = *a) != 0) {
			if (charA >= 0x80)
				return false;
			a++;
			weightA = kASCIICollationOrder[charA];
			if (weightA != 0)
				break;
		}
		while ((charB = *b) != 0) {
			if (charB >= 0x80)
				return false;
			b++;
			weightB = kASCIICollationOrder[charB];
			if (weightB != 0)
				break;
		}

		if (weightA != weightB) {
			difference = weightA < weightB ? -1 : 1;
			break;
		}
		if (weightA == 0)
			break;
		if (caseDifference == 0 && charA != charB) {
			// the same letter
			caseDifference = charA > charB ? -1 : 1;
		}
	}

	// A contraction or combining character later on could still change
	// the order of what has been compared.
	for (; *a != 0; a++) {
		if (*a >= 0x80)
			return false;
	}
	for (; *b != 0; b++) {
		if (*b >= 0x80)
			return false;
	}

	result = difference != 0 ? difference : caseDifference;
	return true;
}


// #pragma mark - LazyLocaleBackend


LazyLocaleBackend::LazyLocaleBackend()
	:
	fDataBridge(NULL),
	fICUDataBridge(NULL),
	fICU(NULL),
	fEncoding(ENCODING_ASCII),
	fPlainCollation(false),
	fLocaleConvKnown(true),
	fTimeZoneByICU(false)
{
	fTimeZoneName[0] = '\0';
	fTimeZoneID[0] = '\0';

	pthread_once(&sForkHookOnce, &register_fork_hook);

	for (int i = 0; i <= LC_LAST; i++) {
		strcpy(fNames[i], "POSIX");
		fIsPosix[i] = true;
	}
	strcpy(fTimeMessagesName, "POSIX");
	fCodeset[0] = '\0';
}


LazyLocaleBackend::~LazyLocaleBackend()
{
	DestroyICUBackend(fICU);
	delete fICUDataBridge;
}


void
LazyLocaleBackend::Initialize(LocaleDataBridge* dataBridge)
{
	fDataBridge = dataBridge;
	fLocaleConv = *dataBridge->numericDataBridge.posixLocaleConv;

	// A per-thread locale starts in POSIX even if the global locale differs.
	LocaleCtypeDataBridge& ctype = dataBridge->ctypeDataBridge;
	if (!ctype.isGlobal) {
		*ctype.addrOfClassInfoTable = ctype.posixClassInfo + 128;
		*ctype.addrOfToLowerTable = ctype.posixToLowerMap + 128;
		*ctype.addrOfToUpperTable = ctype.posixToUpperMap + 128;
		*ctype.addrOfMbCurMax = 1;
	}
}


const char*
LazyLocaleBackend::SetLocale(int category, const char* locale)
{
	if (locale == NULL)
		return _QueryLocale(category);
	if (category < LC_ALL || category > LC_LAST)
		return NULL;

	const char* codeset = NULL;
	const char* name = locale;
	bool known = true;
	if (is_posix_name(locale))
		name = "POSIX";
	else
		known = is_known_locale(locale, codeset);

	if (!known && _ICU() == NULL)
		return NULL;

	RecursiveLocker locker(sICULock);

	bool success;
	if (!known)
		success = _SetUnknown(category, name);
	else if (category != LC_ALL)
		success = _SetKnown(category, name, codeset);
	else {
		// LC_TIME takes the language of its strings from LC_MESSAGES.
		static const int kOrder[] = { LC_COLLATE, LC_CTYPE, LC_MESSAGES,
			LC_MONETARY, LC_NUMERIC, LC_TIME };
		success = true;
		for (size_t i = 0; success && i < B_COUNT_OF(kOrder); i++)
			success = _SetKnown(kOrder[i], name, codeset);
	}

	_UpdateLocaleConv();

	if (!success)
		return NULL;
	return fNames[category == LC_ALL ? LC_COLLATE : category];
}


/*!	Sets \a category to the POSIX locale or one is_known_locale() accepted. */
bool
LazyLocaleBackend::_SetKnown(int category, const char* name,
	const char* codeset)
{
	if (category == LC_CTYPE) {
		// ICU isn't told: this backend answers for these encodings.
		_SetCtype(name, codeset);
		return true;
	}

	if (LocaleBackend* icu = _ICUIfLoaded()) {
		if (icu->SetLocale(category, name) == NULL)
			return false;
	}

	strlcpy(fNames[category], name, kNameSize);
	fIsPosix[category] = strcmp(name, "POSIX") == 0;
	if (category == LC_TIME)
		strcpy(fTimeMessagesName, fNames[LC_MESSAGES]);
	else if (category == LC_COLLATE) {
		const LanguageEntry* entry = fIsPosix[LC_COLLATE]
			? NULL : find_entry(kLanguages, name, 2);
		fPlainCollation = entry != NULL && entry->plainCollation;
	}
	return true;
}


/*!	Lets the ICU backend, which has to be loaded, decide about a name that
	is_known_locale() doesn't accept.
*/
bool
LazyLocaleBackend::_SetUnknown(int category, const char* name)
{
	if (strlen(name) >= kNameSize)
		return false;

	LocaleBackend* icu = fICU;
	bool success = icu->SetLocale(category, name) != NULL;

	// With LC_ALL it can fail after some categories were set already.
	for (int i = LC_ALL + 1; i <= LC_LAST; i++) {
		if (category != LC_ALL && category != i)
			continue;
		const char* newName = icu->SetLocale(i, NULL);
		if (i == LC_CTYPE) {
			// ICU's name for it is not up to date unless it was set just now.
			if (strcmp(newName, name) == 0 && (success || category == LC_ALL))
				_SetCtype(name, NULL);
			continue;
		}
		strlcpy(fNames[i], newName, kNameSize);
		fIsPosix[i] = strcmp(newName, "POSIX") == 0;
		if (i == LC_COLLATE)
			fPlainCollation = false;
	}
	if (success && (category == LC_ALL || category == LC_TIME))
		strcpy(fTimeMessagesName, fNames[LC_MESSAGES]);
	return success;
}


/*!	Sets LC_CTYPE. \a name is valid for it, and if it isn't a known one ICU's
	LC_CTYPE was set to it.
	fEncoding is changed last: a function that runs at the same time in another
	thread may answer for either locale, but not for one that isn't there.
*/
void
LazyLocaleBackend::_SetCtype(const char* name, const char* codeset)
{
	if (strcmp(fNames[LC_CTYPE], name) == 0)
		return;

	const char* unused;
	const LocaleCtypeDataBridge& ctype = fDataBridge->ctypeDataBridge;
	const unsigned short* classInfo = ctype.posixClassInfo;
	const int* toLowerMap = ctype.posixToLowerMap;
	const int* toUpperMap = ctype.posixToUpperMap;
	unsigned short mbCurMax = 1;
	ctype_encoding encoding = ENCODING_ASCII;

	bool posix = strcmp(name, "POSIX") == 0;
	if (!posix && is_known_locale(name, unused)) {
		classInfo = gUTF8ClassInfo;
		mbCurMax = 4;
		encoding = ENCODING_UTF8;
		strlcpy(fCodeset, codeset != NULL ? codeset : "utf-8",
			sizeof(fCodeset));
	} else if (!posix) {
		const LocaleCtypeDataBridge& icu = fICUDataBridge->ctypeDataBridge;
		classInfo = *icu.addrOfClassInfoTable - 128;
		toLowerMap = *icu.addrOfToLowerTable - 128;
		toUpperMap = *icu.addrOfToUpperTable - 128;
		mbCurMax = *icu.addrOfMbCurMax;
		encoding = ENCODING_ICU;
	}

	strlcpy(fNames[LC_CTYPE], name, kNameSize);
	fIsPosix[LC_CTYPE] = posix;
	memcpy(fClassInfo, classInfo, sizeof(fClassInfo));
	memcpy(fToLowerMap, toLowerMap, sizeof(fToLowerMap));
	memcpy(fToUpperMap, toUpperMap, sizeof(fToUpperMap));
	__atomic_store_n(ctype.addrOfClassInfoTable, fClassInfo + 128,
		__ATOMIC_RELEASE);
	__atomic_store_n(ctype.addrOfToLowerTable, fToLowerMap + 128,
		__ATOMIC_RELEASE);
	__atomic_store_n(ctype.addrOfToUpperTable, fToUpperMap + 128,
		__ATOMIC_RELEASE);
	*ctype.addrOfMbCurMax = mbCurMax;
	__atomic_store_n(&fEncoding, encoding, __ATOMIC_RELEASE);
}


const char*
LazyLocaleBackend::_QueryLocale(int category)
{
	if (category > LC_ALL && category <= LC_LAST)
		return fNames[category];
	if (category != LC_ALL)
		return NULL;

	for (int i = LC_ALL + 2; i <= LC_LAST; i++) {
		if (strcmp(fNames[LC_ALL + 1], fNames[i]) != 0) {
			snprintf(fLocaleDescription, sizeof(fLocaleDescription),
				"LC_COLLATE=%s;LC_CTYPE=%s;LC_MESSAGES=%s;LC_MONETARY=%s;"
				"LC_NUMERIC=%s;LC_TIME=%s", fNames[LC_COLLATE],
				fNames[LC_CTYPE], fNames[LC_MESSAGES], fNames[LC_MONETARY],
				fNames[LC_NUMERIC], fNames[LC_TIME]);
			return fLocaleDescription;
		}
	}
	return fNames[LC_ALL + 1];
}


/*!	Fills in fLocaleConv for LC_NUMERIC and LC_MONETARY, if both are known. */
void
LazyLocaleBackend::_UpdateLocaleConv()
{
	const FormatEntry* numeric = NULL;
	const FormatEntry* monetary = NULL;
	const char* unused;
	if (!fIsPosix[LC_NUMERIC]) {
		const char* name = fNames[LC_NUMERIC];
		if (is_known_locale(name, unused))
			numeric = find_entry(kFormats, name, strcspn(name, "."));
		if (numeric == NULL) {
			fLocaleConvKnown = false;
			return;
		}
	}
	if (!fIsPosix[LC_MONETARY]) {
		const char* name = fNames[LC_MONETARY];
		if (is_known_locale(name, unused))
			monetary = find_entry(kFormats, name, strcspn(name, "."));
		if (monetary == NULL) {
			fLocaleConvKnown = false;
			return;
		}
	}

#define FORMAT_STRING(offset)	const_cast<char*>(kFormatStrings + (offset))
	struct lconv conv = *fDataBridge->numericDataBridge.posixLocaleConv;
	if (numeric != NULL) {
		const NumericFormat& format = kNumericFormats[numeric->numeric];
		conv.decimal_point = FORMAT_STRING(format.decimalPoint);
		conv.thousands_sep = FORMAT_STRING(format.thousandsSeparator);
		conv.grouping = FORMAT_STRING(format.grouping);
	}
	if (monetary != NULL) {
		const MonetaryFormat& format = kMonetaryFormats[monetary->monetary];
		conv.int_curr_symbol = FORMAT_STRING(format.intCurrencySymbol);
		conv.currency_symbol = FORMAT_STRING(format.currencySymbol);
		conv.mon_decimal_point = FORMAT_STRING(format.decimalPoint);
		conv.mon_thousands_sep = FORMAT_STRING(format.thousandsSeparator);
		conv.mon_grouping = FORMAT_STRING(format.grouping);
		conv.positive_sign = FORMAT_STRING(format.positiveSign);
		conv.negative_sign = FORMAT_STRING(format.negativeSign);
		// the rest are chars, in the order they have in the structure
		memcpy(&conv.int_frac_digits, format.values, sizeof(format.values));
	}
#undef FORMAT_STRING

	fLocaleConv = conv;
	fLocaleConvKnown = true;
}


const struct lconv*
LazyLocaleBackend::LocaleConv()
{
	if (!fLocaleConvKnown) {
		if (LocaleBackend* icu = _ICU())
			return icu->LocaleConv();
		return fDataBridge->numericDataBridge.posixLocaleConv;
	}
	return &fLocaleConv;
}


const struct lc_time_t*
LazyLocaleBackend::LCTimeInfo()
{
	if (!fIsPosix[LC_TIME]) {
		if (LocaleBackend* icu = _ICU())
			return icu->LCTimeInfo();
	}
	return fDataBridge->timeDataBridge.posixLCTimeInfo;
}


int
LazyLocaleBackend::IsWCType(wint_t wc, wctype_t charClass)
{
	return utf8_is_wctype(wc, charClass);
}


status_t
LazyLocaleBackend::ToWCTrans(wint_t wc, wctrans_t transition, wint_t& result)
{
	return utf8_to_wctrans(wc, transition, result);
}


status_t
LazyLocaleBackend::MultibyteToWchar(wchar_t* wcOut, const char* mb,
	size_t mbLength, mbstate_t* mbState, size_t& lengthOut)
{
	ctype_encoding encoding = __atomic_load_n(&fEncoding, __ATOMIC_ACQUIRE);
	if (encoding == ENCODING_ICU) {
		return fICU->MultibyteToWchar(wcOut, mb, mbLength, mbState,
			lengthOut);
	}
	return utf8_mb_to_wchar(encoding == ENCODING_ASCII, wcOut, mb, mbLength,
		mbState, lengthOut);
}


status_t
LazyLocaleBackend::MultibyteStringToWchar(wchar_t* wcDest, size_t wcDestLength,
	const char** mbSource, size_t mbSourceLength, mbstate_t* mbState,
	size_t& lengthOut)
{
	ctype_encoding encoding = __atomic_load_n(&fEncoding, __ATOMIC_ACQUIRE);
	if (encoding == ENCODING_ICU) {
		return fICU->MultibyteStringToWchar(wcDest, wcDestLength, mbSource,
			mbSourceLength, mbState, lengthOut);
	}
	return utf8_mb_string_to_wchar(encoding == ENCODING_ASCII, wcDest,
		wcDestLength, mbSource, mbSourceLength, mbState, lengthOut);
}


status_t
LazyLocaleBackend::WcharToMultibyte(char* mbOut, wchar_t wc,
	mbstate_t* mbState, size_t& lengthOut)
{
	ctype_encoding encoding = __atomic_load_n(&fEncoding, __ATOMIC_ACQUIRE);
	if (encoding == ENCODING_ICU)
		return fICU->WcharToMultibyte(mbOut, wc, mbState, lengthOut);
	return utf8_wchar_to_mb(encoding == ENCODING_ASCII, mbOut, wc, mbState,
		lengthOut);
}


status_t
LazyLocaleBackend::WcharStringToMultibyte(char* mbDest, size_t mbDestLength,
	const wchar_t** wcSource, size_t wcSourceLength, mbstate_t* mbState,
	size_t& lengthOut)
{
	ctype_encoding encoding = __atomic_load_n(&fEncoding, __ATOMIC_ACQUIRE);
	if (encoding == ENCODING_ICU) {
		return fICU->WcharStringToMultibyte(mbDest, mbDestLength, wcSource,
			wcSourceLength, mbState, lengthOut);
	}
	return utf8_wchar_string_to_mb(encoding == ENCODING_ASCII, mbDest,
		mbDestLength, wcSource, wcSourceLength, mbState, lengthOut);
}


const char*
LazyLocaleBackend::GetLanginfo(int index)
{
	switch (index) {
		case CODESET:
			if (fIsPosix[LC_CTYPE])
				return fDataBridge->posixLanginfo[index];
			if (fEncoding == ENCODING_UTF8)
				return fCodeset;
			return fICU->GetLanginfo(index);

		case ERA:
		case ERA_D_FMT:
		case ERA_D_T_FMT:
		case ERA_T_FMT:
		case ALT_DIGITS:
			return fDataBridge->posixLanginfo[index];

		case RADIXCHAR:
		case THOUSEP:
			if (fIsPosix[LC_NUMERIC])
				return fDataBridge->posixLanginfo[index];
			if (fLocaleConvKnown) {
				return index == RADIXCHAR
					? fLocaleConv.decimal_point : fLocaleConv.thousands_sep;
			}
			break;

		case CRNCYSTR:
			if (fIsPosix[LC_MONETARY])
				return fDataBridge->posixLanginfo[index];
			if (fLocaleConvKnown)
				return fLocaleConv.currency_symbol;
			break;

		case YESEXPR:
		case NOEXPR:
			if (fIsPosix[LC_MESSAGES])
				return fDataBridge->posixLanginfo[index];
			break;

		default:
			// the time strings, or unknown
			if (fIsPosix[LC_TIME] && index >= D_T_FMT && index <= ABMON_12)
				return fDataBridge->posixLanginfo[index];
			// sort asks for the names of the months at every start.
			if (index >= DAY_1 && index <= ABMON_12
				&& has_posix_time_names(fNames[LC_TIME])) {
				return fDataBridge->posixLanginfo[index];
			}
			break;
	}

	if (LocaleBackend* icu = _ICU())
		return icu->GetLanginfo(index);
	return fDataBridge->posixLanginfo[index];
}


status_t
LazyLocaleBackend::Strcoll(const char* a, const char* b, int& result)
{
	if (fIsPosix[LC_COLLATE]) {
		result = strcmp(a, b);
		return is_ascii(a) && is_ascii(b) ? B_OK : B_BAD_VALUE;
	}

	if (fPlainCollation && compare_ascii<char, uint8>(a, b, result))
		return B_OK;

	if (LocaleBackend* icu = _ICU())
		return icu->Strcoll(a, b, result);
	result = strcmp(a, b);
	return B_OK;
}


status_t
LazyLocaleBackend::Strxfrm(char* out, const char* in, size_t outSize,
	size_t& requiredSize)
{
	if (fIsPosix[LC_COLLATE]) {
		requiredSize = in != NULL ? strlcpy(out, in, outSize) : 0;
		return in == NULL || is_ascii(in) ? B_OK : B_BAD_VALUE;
	}

	if (LocaleBackend* icu = _ICU())
		return icu->Strxfrm(out, in, outSize, requiredSize);
	requiredSize = in != NULL ? strlcpy(out, in, outSize) : 0;
	return B_OK;
}


status_t
LazyLocaleBackend::Wcscoll(const wchar_t* a, const wchar_t* b, int& result)
{
	if (fIsPosix[LC_COLLATE]) {
		result = wcscmp(a, b);
		return is_ascii(a) && is_ascii(b) ? B_OK : B_BAD_VALUE;
	}

	if (fPlainCollation && compare_ascii<wchar_t, uint32>(a, b, result))
		return B_OK;

	if (LocaleBackend* icu = _ICU())
		return icu->Wcscoll(a, b, result);
	result = wcscmp(a, b);
	return B_OK;
}


status_t
LazyLocaleBackend::Wcsxfrm(wchar_t* out, const wchar_t* in, size_t outSize,
	size_t& requiredSize)
{
	if (fIsPosix[LC_COLLATE]) {
		requiredSize = in != NULL ? wcslcpy(out, in, outSize) : 0;
		return in == NULL || is_ascii(in) ? B_OK : B_BAD_VALUE;
	}

	if (LocaleBackend* icu = _ICU())
		return icu->Wcsxfrm(out, in, outSize, requiredSize);
	requiredSize = in != NULL ? wcslcpy(out, in, outSize) : 0;
	return B_OK;
}


/*!	Sets the time zone to the one ICU knows as \a timeZoneID, unless \a tz, the
	content of the TZ variable, says something else.
	Returns \c B_WOULD_BLOCK, if ICU is needed for it and not loaded. Then
	PrepareICU() has to be called first: not here, as the caller has a lock.
*/
status_t
LazyLocaleBackend::TZSet(const char* timeZoneID, const char* tz)
{
	if (!__atomic_load_n(&fTimeZoneByICU, __ATOMIC_ACQUIRE)) {
		MutexLocker locker(sTimeZoneLock);
		if (_SetTimeZone(timeZoneID, tz) == B_OK)
			return B_OK;
		if (_ICUIfLoaded() == NULL) {
			// If ICU can't be loaded either (after a chroot(), say), local time
			// is UTC, but not that of the zone before.
			TimeZoneRules none;
			fTimeZone.Swap(none);
			return B_WOULD_BLOCK;
		}

		// From now on ICU does it all: what it does with a zone can depend on
		// the one before. That the new one is another has just been checked.
		// Make sure that ICU, which may still have an older one, thinks so,
		// too: it compares with the zone's ID and with its name.
		static const char kNoZone[] = "\1";
		fICU->TZSet(kNoZone, NULL);
		strcpy(fICUDataBridge->timeConversionDataBridge.addrOfTZName[0],
			kNoZone);
		__atomic_store_n(&fTimeZoneByICU, true, __ATOMIC_RELEASE);
	}

	return fICU->TZSet(timeZoneID, tz);
}


/*!	Does what ICUTimeConversion::TZSet() does, for a zone ICU has a name for and
	a locale whose names for it are known. Otherwise changes nothing and returns
	an error. The lock must be held.
*/
status_t
LazyLocaleBackend::_SetTimeZone(const char* timeZoneID, const char* tz)
{
	TimeConversionDataBridge& bridge = fDataBridge->timeConversionDataBridge;
	const char* id = timeZoneID;
	if (tz != NULL)
		id = *tz == ':' ? tz + 1 : tz;
	const bool isPlainName = tz != NULL && *tz != ':';
	if (strlen(id) >= kTimeZoneIDSize)
		return B_NOT_SUPPORTED;

	if (fTimeZone.IsSet()) {
		if (!isPlainName && strcasecmp(fTimeZoneID, id) == 0)
			return B_OK;
		if (isPlainName && strcasecmp(id, bridge.addrOfTZName[0]) == 0) {
			// The name of the current zone, not of another one. (The
			// first name is TZ itself, if it was set this way.)
			strcpy(fTimeZoneID, id);
			return B_OK;
		}
	}

	if (isPlainName) {
		// A name with an offset after it isn't one of a zone. ("GMT+0" is
		// one as well: ICU can decide.)
		const char* end = tz;
		while (isalpha(*end))
			end++;
		if (*end == '-' || *end == '+')
			return B_NOT_SUPPORTED;
	}

	const int64 now = time(NULL);
	TimeZoneNames names(fNames[LC_TIME], now);
	if (names.NameFor(0, 0, false) == NULL)
		return B_NOT_SUPPORTED;

	TimeZoneRules rules;
	status_t status = rules.SetTo(id);
	if (status != B_OK)
		return status;

	int32 offset;
	int32 dstOffset;
	rules.GetOffset(now, offset, dstOffset);
	const char* standardName = names.NameFor(rules.Index(), offset, false);
	const char* dstName = names.NameFor(rules.Index(),
		offset + rules.DSTSavings(now), true);
	if (standardName == NULL || dstName == NULL)
		return B_NOT_SUPPORTED;
	if (isPlainName)
		standardName = tz;

	fTimeZone.Swap(rules);
	strcpy(fTimeZoneName, id);
	strcpy(fTimeZoneID, id);

	*bridge.addrOfTimezone = -(offset + dstOffset);
	*bridge.addrOfDaylight = fTimeZone.UsesDST(now);
	strlcpy(bridge.addrOfTZName[0], standardName, bridge.kTZNameLength);
	strlcpy(bridge.addrOfTZName[1], dstName, bridge.kTZNameLength);
	return B_OK;
}


/*!	Returns the ICU backend for a conversion from or to local time, with the
	time zone that is set.
*/
LocaleBackend*
LazyLocaleBackend::_ICUForLocalTime()
{
	LocaleBackend* icu = _ICU();
	if (icu == NULL)
		return NULL;

	MutexLocker locker(sTimeZoneLock);
	if (fTimeZoneName[0] == '\0'
		|| __atomic_load_n(&fTimeZoneByICU, __ATOMIC_ACQUIRE)) {
		return icu;
	}

	// The names stay what they are, also if the locale was changed after the
	// time zone was set: ICU would now give those of the new locale.
	const TimeConversionDataBridge& bridge
		= fDataBridge->timeConversionDataBridge;
	const int isDaylight = *bridge.addrOfDaylight;
	const long offset = *bridge.addrOfTimezone;
	char names[2][TimeConversionDataBridge::kTZNameLength];
	strcpy(names[0], bridge.addrOfTZName[0]);
	strcpy(names[1], bridge.addrOfTZName[1]);

	icu->TZSet(fTimeZoneName, NULL);

	TimeConversionDataBridge& icuBridge
		= fICUDataBridge->timeConversionDataBridge;
	*icuBridge.addrOfDaylight = isDaylight;
	*icuBridge.addrOfTimezone = offset;
	strcpy(icuBridge.addrOfTZName[0], names[0]);
	strcpy(icuBridge.addrOfTZName[1], names[1]);
	return icu;
}


status_t
LazyLocaleBackend::Localtime(const time_t* inTime, struct tm* tmOut)
{
	if (*inTime >= kFirstGregorianTime && *inTime <= kLastExactTime
		&& !__atomic_load_n(&fTimeZoneByICU, __ATOMIC_ACQUIRE)) {
		// (within these limits ICU's calendar does the same arithmetic, see
		// ICUTimeConversion::Localtime())
		MutexLocker locker(sTimeZoneLock);
		if (fTimeZone.IsSet()) {
			int32 offset;
			int32 dstOffset;
			fTimeZone.GetOffset(*inTime, offset, dstOffset);
			offset += dstOffset;
			const int64 local = (int64)*inTime + offset;
			const time_t adjusted = (time_t)local;
			if (adjusted == local && local >= kFirstGregorianTime
				&& local <= kLastExactTime
				&& __gmtime_r_fallback(&adjusted, tmOut) != NULL) {
				tmOut->tm_gmtoff = offset;
				tmOut->tm_isdst = dstOffset != 0;
				tmOut->tm_zone = fDataBridge->timeConversionDataBridge
					.addrOfTZName[tmOut->tm_isdst];
				return B_OK;
			}
		}
	}

	if (LocaleBackend* icu = _ICUForLocalTime())
		return icu->Localtime(inTime, tmOut);

	// Without ICU there are no time zones.
	__gmtime_r_fallback(inTime, tmOut);
	return B_OK;
}


status_t
LazyLocaleBackend::Gmtime(const time_t* inTime, struct tm* tmOut)
{
	if (LocaleBackend* icu = _ICU())
		return icu->Gmtime(inTime, tmOut);
	__gmtime_r_fallback(inTime, tmOut);
	return B_OK;
}


status_t
LazyLocaleBackend::Mktime(struct tm* inOutTm, time_t& timeOut)
{
	if (LocaleBackend* icu = _ICUForLocalTime())
		return icu->Mktime(inOutTm, timeOut);

	// Without ICU, as in a program that has called chroot() since, the zone may
	// still be known. The offset is that at about the same time.
	timeOut = __mktime_fallback(inOutTm);
	MutexLocker locker(sTimeZoneLock);
	if (!fTimeZone.IsSet())
		return B_OK;
	const time_t local = timeOut;
	for (int i = 0; i < 2; i++) {
		int32 offset;
		int32 dstOffset;
		fTimeZone.GetOffset(timeOut, offset, dstOffset);
		timeOut = local - offset - dstOffset;
	}
	locker.Unlock();
	return Localtime(&timeOut, inOutTm);
}


status_t
LazyLocaleBackend::Timegm(struct tm* inOutTm, time_t& timeOut)
{
	if (LocaleBackend* icu = _ICU())
		return icu->Timegm(inOutTm, timeOut);
	timeOut = __timegm_fallback(inOutTm);
	return B_OK;
}


/*!	The ICU backend, loaded and in the state it would have if it had been told
	about every SetLocale() so far. NULL, if it can't be loaded.
*/
LocaleBackend*
LazyLocaleBackend::_ICU()
{
	LocaleBackend* icu = _ICUIfLoaded();
	if (icu != NULL)
		return icu;

	ErrnoMaintainer errnoMaintainer;

	if (!LoadICUFunctions())
		return NULL;

	RecursiveLocker locker(sICULock);
	if (fICU == NULL && recursive_lock_get_recursion(&sICULock) == 1)
		__atomic_store_n(&fICU, _CreateICU(), __ATOMIC_RELEASE);
	return fICU;
}


LocaleBackend*
LazyLocaleBackend::_CreateICU()
{
	// It has tables of its own for LC_CTYPE, but sets the C library's time
	// zone variables.
	if (fICUDataBridge == NULL) {
		fICUDataBridge = new(std::nothrow) LocaleDataBridge(false,
			fDataBridge->ctypeDataBridge.isGlobal);
		if (fICUDataBridge == NULL)
			return NULL;
	}

	__atomic_store_n(&sICUCreator, find_thread(NULL), __ATOMIC_RELAXED);
	LocaleBackend* icu = CreateICUBackend();
	__atomic_store_n(&sICUCreator, -1, __ATOMIC_RELAXED);
	if (icu == NULL)
		return NULL;
	icu->Initialize(fICUDataBridge);

	icu->SetLocale(LC_MESSAGES, fTimeMessagesName);
	icu->SetLocale(LC_TIME, fNames[LC_TIME]);
	icu->SetLocale(LC_MESSAGES, fNames[LC_MESSAGES]);
	icu->SetLocale(LC_COLLATE, fNames[LC_COLLATE]);
	icu->SetLocale(LC_MONETARY, fNames[LC_MONETARY]);
	icu->SetLocale(LC_NUMERIC, fNames[LC_NUMERIC]);
	return icu;
}


}	// namespace Libroot
}	// namespace BPrivate
