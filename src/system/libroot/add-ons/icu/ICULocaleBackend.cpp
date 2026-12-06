/*
 * Copyright 2010-2011, Oliver Tappe, zooey@hirschkaefer.de.
 * Distributed under the terms of the MIT License.
 */


#include "ICULocaleBackend.h"

#include <new>

#include <langinfo.h>
#include <locale.h>
#include <string.h>
#include <strings.h>

#include <ErrnoMaintainer.h>
#include <locks.h>


U_NAMESPACE_USE


namespace BPrivate {
namespace Libroot {


extern "C" LocaleBackend*
CreateInstance()
{
	return new(std::nothrow) ICULocaleBackend();
}


extern "C" void
DestroyInstance(LocaleBackend* instance)
{
	delete instance;
}


static mutex sCategoryLock = MUTEX_INITIALIZER("ICU locale categories");
static pthread_once_t sForkOnce = PTHREAD_ONCE_INIT;


static void
reset_category_lock()
{
	mutex_init(&sCategoryLock, "ICU locale categories");
}


static void
register_fork_hook()
{
	pthread_atfork(NULL, NULL, reset_category_lock);
}


ICULocaleBackend::ICULocaleBackend()
	:
	fThreadLocalStorageKey(_CreateThreadLocalStorageKey()),
	fDataBridge(NULL),
	fTimeConversion(fCategories[LC_TIME].locale, fCategories[LC_MESSAGES].locale)
{
	pthread_once(&sForkOnce, register_fork_hook);
	Locale posix = Locale::createFromName("en_US_POSIX");
	fTimeStringsLocale = posix;
	for (int i = 1; i <= LC_LAST; i++) {
		fCategories[i].locale = posix;
		strcpy(fCategories[i].name, "POSIX");
		fCategories[i].data = NULL;
		fCategories[i].pending = NULL;
	}
}


ICULocaleBackend::~ICULocaleBackend()
{
	for (int i = 1; i <= LC_LAST; i++) {
		delete fCategories[i].data;
		delete fCategories[i].pending;
	}
	pthread_key_delete(fThreadLocalStorageKey);
}


void
ICULocaleBackend::Initialize(LocaleDataBridge* dataBridge)
{
	fDataBridge = dataBridge;
	fTimeConversion.Initialize(&dataBridge->timeConversionDataBridge);
	fLocaleConv = *dataBridge->numericDataBridge.posixLocaleConv;
	fLCTimeInfo = *dataBridge->timeDataBridge.posixLCTimeInfo;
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
ICULocaleBackend::SetLocale(int category, const char* posixLocaleName)
{
	ErrnoMaintainer errnoMaintainer;

	if (posixLocaleName == NULL)
		return _QueryLocale(category);

	if (category < LC_ALL || category > LC_LAST)
		return NULL;
	bool posix = strcasecmp(posixLocaleName, "POSIX") == 0
		|| strcasecmp(posixLocaleName, "C") == 0;
	bool validateEncoding = false;
	const char* name = posix ? "POSIX" : posixLocaleName;
	Locale locale = Locale::createCanonical(posix ? "en_US_POSIX" : name);
	if (!posix) {
		const char* language = locale.getISO3Language();
		if (language == NULL || language[0] == '\0'
			|| strlen(name) >= sizeof(fCategories[0].name))
			return NULL;
		// Keep setlocale's validation even for a category that hasn't
		// needed its formatter or collator yet.
		const char* dot = strchr(name, '.');
		if (dot != NULL) {
			char charset[UCNV_MAX_CONVERTER_NAME_LENGTH];
			size_t length = strcspn(dot + 1, "@");
			if (length >= sizeof(charset))
				return NULL;
			if (length != 0) {
				memcpy(charset, dot + 1, length);
				charset[length] = '\0';
				UErrorCode error = U_ZERO_ERROR;
				UConverter* converter = ucnv_open(charset, &error);
				if (U_FAILURE(error))
					return NULL;
				// A legacy encoding may not represent a localized
				// string. Report this during setlocale(), as before.
				validateEncoding = ucnv_getType(converter) != UCNV_UTF8;
				ucnv_close(converter);
			}
		}
	}

	if (category != LC_ALL) {
		return _SetCategory(category, locale, name, validateEncoding) == B_OK
			? fCategories[category].name : NULL;
	}

	// LC_TIME can use the selected LC_MESSAGES language for its strings.
	static const int order[] = { LC_COLLATE, LC_CTYPE, LC_MESSAGES,
		LC_MONETARY, LC_NUMERIC, LC_TIME };
	for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
		if (_SetCategory(order[i], locale, name, validateEncoding) != B_OK)
			return NULL;
	}
	return fCategories[LC_COLLATE].name;
}


status_t
ICULocaleBackend::_SetCategory(int index, const Locale& locale, const char* name,
	bool validateEncoding)
{
	Category& category = fCategories[index];
	bool updateStrings = index == LC_TIME
		&& fTimeStringsLocale != fCategories[LC_MESSAGES].locale;
	if (strcmp(category.name, name) == 0 && !updateStrings)
		return B_OK;
	if (updateStrings)
		fTimeStringsLocale = fCategories[LC_MESSAGES].locale;

	// Ctype's tables and MB_CUR_MAX are read directly from libroot,
	// without a backend call on which to initialize them.
	bool initialize = index == LC_CTYPE || validateEncoding;
	ICUCategoryData* data = initialize ? _LoadCategory(index) : category.data;
	if (data != NULL) {
		status_t status = strcmp(name, "POSIX") == 0
			? data->SetToPosix() : data->SetTo(locale, name);
		if (status != B_OK)
			return status;
	} else if (initialize)
		return B_NO_MEMORY;

	category.locale = locale;
	strlcpy(category.name, name, sizeof(category.name));
	return B_OK;
}


ICUCategoryData*
ICULocaleBackend::_LoadCategory(int index)
{
	Category& category = fCategories[index];
	ICUCategoryData* data = __atomic_load_n(&category.data, __ATOMIC_ACQUIRE);
	if (data != NULL)
		return data;

	mutex_lock(&sCategoryLock);
	data = category.data;
	if (data == NULL && category.pending == NULL) {
		switch (index) {
			case LC_COLLATE:
				data = new(std::nothrow) ICUCollateData(fThreadLocalStorageKey);
				break;
			case LC_CTYPE:
			{
				ICUCtypeData* value = new(std::nothrow) ICUCtypeData(
					fThreadLocalStorageKey);
				if (value != NULL)
					value->Initialize(&fDataBridge->ctypeDataBridge);
				data = value;
				break;
			}
			case LC_MESSAGES:
			{
				ICUMessagesData* value = new(std::nothrow) ICUMessagesData(
					fThreadLocalStorageKey);
				if (value != NULL)
					value->Initialize(&fDataBridge->messagesDataBridge);
				data = value;
				break;
			}
			case LC_MONETARY:
			{
				ICUMonetaryData* value = new(std::nothrow) ICUMonetaryData(
					fThreadLocalStorageKey, fLocaleConv);
				if (value != NULL)
					value->Initialize(&fDataBridge->monetaryDataBridge);
				data = value;
				break;
			}
			case LC_NUMERIC:
			{
				ICUNumericData* value = new(std::nothrow) ICUNumericData(
					fThreadLocalStorageKey, fLocaleConv);
				if (value != NULL)
					value->Initialize(&fDataBridge->numericDataBridge);
				data = value;
				break;
			}
			case LC_TIME:
			{
				ICUTimeData* value = new(std::nothrow) ICUTimeData(
					fThreadLocalStorageKey, fLCTimeInfo, fTimeStringsLocale);
				if (value != NULL)
					value->Initialize(&fDataBridge->timeDataBridge);
				data = value;
				break;
			}
		}
		category.pending = data;
	}
	if (category.pending != NULL) {
		// Keep ownership even on failure: the bridge can point into this
		// object. Retry initialization on the next request.
		data = category.pending;
		status_t status = data->SetToPosix();
		if (status == B_OK && strcmp(category.name, "POSIX") != 0)
			status = data->SetTo(category.locale, category.name);
		if (status == B_OK) {
			category.pending = NULL;
			__atomic_store_n(&category.data, data, __ATOMIC_RELEASE);
		} else {
			data->SetToPosix();
			data = NULL;
		}
	}
	mutex_unlock(&sCategoryLock);
	return data;
}


const struct lconv*
ICULocaleBackend::LocaleConv()
{
	if (strcmp(fCategories[LC_MONETARY].name, "POSIX") != 0)
		_LoadCategory(LC_MONETARY);
	if (strcmp(fCategories[LC_NUMERIC].name, "POSIX") != 0)
		_LoadCategory(LC_NUMERIC);
	return &fLocaleConv;
}


const struct lc_time_t*
ICULocaleBackend::LCTimeInfo()
{
	if (strcmp(fCategories[LC_TIME].name, "POSIX") != 0)
		_LoadCategory(LC_TIME);
	return &fLCTimeInfo;
}


int
ICULocaleBackend::IsWCType(wint_t wc, wctype_t charClass)
{
	ErrnoMaintainer errnoMaintainer;

	ICUCtypeData* data = (ICUCtypeData*)_LoadCategory(LC_CTYPE);
	if (data == NULL)
		return 0;
	return data->IsWCType(wc, charClass);
}


status_t
ICULocaleBackend::ToWCTrans(wint_t wc, wctrans_t transition, wint_t& result)
{
	ErrnoMaintainer errnoMaintainer;

	ICUCtypeData* data = (ICUCtypeData*)_LoadCategory(LC_CTYPE);
	if (data == NULL)
		return B_NO_MEMORY;
	return data->ToWCTrans(wc, transition, result);
}


status_t
ICULocaleBackend::MultibyteToWchar(wchar_t* wcOut, const char* mb,
	size_t mbLength, mbstate_t* mbState, size_t& lengthOut)
{
	ErrnoMaintainer errnoMaintainer;

	ICUCtypeData* data = (ICUCtypeData*)_LoadCategory(LC_CTYPE);
	if (data == NULL)
		return B_NO_MEMORY;
	return data->MultibyteToWchar(wcOut, mb, mbLength, mbState, lengthOut);
}


status_t
ICULocaleBackend::MultibyteStringToWchar(wchar_t* wcDest, size_t wcDestLength,
	const char** mbSource, size_t mbSourceLength, mbstate_t* mbState,
	size_t& lengthOut)
{
	ErrnoMaintainer errnoMaintainer;

	ICUCtypeData* data = (ICUCtypeData*)_LoadCategory(LC_CTYPE);
	if (data == NULL)
		return B_NO_MEMORY;
	return data->MultibyteStringToWchar(wcDest, wcDestLength, mbSource,
		mbSourceLength, mbState, lengthOut);
}


status_t
ICULocaleBackend::WcharToMultibyte(char* mbOut, wchar_t wc, mbstate_t* mbState,
	size_t& lengthOut)
{
	ErrnoMaintainer errnoMaintainer;

	ICUCtypeData* data = (ICUCtypeData*)_LoadCategory(LC_CTYPE);
	if (data == NULL)
		return B_NO_MEMORY;
	return data->WcharToMultibyte(mbOut, wc, mbState, lengthOut);
}


status_t
ICULocaleBackend::WcharStringToMultibyte(char* mbDest, size_t mbDestLength,
	const wchar_t** wcSource, size_t wcSourceLength, mbstate_t* mbState,
	size_t& lengthOut)
{
	ErrnoMaintainer errnoMaintainer;

	ICUCtypeData* data = (ICUCtypeData*)_LoadCategory(LC_CTYPE);
	if (data == NULL)
		return B_NO_MEMORY;
	return data->WcharStringToMultibyte(mbDest, mbDestLength, wcSource,
		wcSourceLength, mbState, lengthOut);
}


const char*
ICULocaleBackend::GetLanginfo(int index)
{
	ErrnoMaintainer errnoMaintainer;

	int category;
	switch(index) {
		case CODESET:
			category = LC_CTYPE;
			break;

		case D_T_FMT:
		case D_FMT:
		case T_FMT:
		case T_FMT_AMPM:
		case AM_STR:
		case PM_STR:
		case DAY_1:
		case DAY_2:
		case DAY_3:
		case DAY_4:
		case DAY_5:
		case DAY_6:
		case DAY_7:
		case ABDAY_1:
		case ABDAY_2:
		case ABDAY_3:
		case ABDAY_4:
		case ABDAY_5:
		case ABDAY_6:
		case ABDAY_7:
		case MON_1:
		case MON_2:
		case MON_3:
		case MON_4:
		case MON_5:
		case MON_6:
		case MON_7:
		case MON_8:
		case MON_9:
		case MON_10:
		case MON_11:
		case MON_12:
		case ABMON_1:
		case ABMON_2:
		case ABMON_3:
		case ABMON_4:
		case ABMON_5:
		case ABMON_6:
		case ABMON_7:
		case ABMON_8:
		case ABMON_9:
		case ABMON_10:
		case ABMON_11:
		case ABMON_12:
			category = LC_TIME;
			break;

		case ERA:
		case ERA_D_FMT:
		case ERA_D_T_FMT:
		case ERA_T_FMT:
		case ALT_DIGITS:
			return fDataBridge->posixLanginfo[index];

		case RADIXCHAR:
		case THOUSEP:
			category = LC_NUMERIC;
			break;

		case YESEXPR:
		case NOEXPR:
			category = LC_MESSAGES;
			break;

		case CRNCYSTR:
			category = LC_MONETARY;
			break;

		default:
			return "";
	}
	if (strcmp(fCategories[category].name, "POSIX") == 0)
		return fDataBridge->posixLanginfo[index];
	ICUCategoryData* data = _LoadCategory(category);
	return data != NULL ? data->GetLanginfo(index) : fDataBridge->posixLanginfo[index];
}


status_t
ICULocaleBackend::Strcoll(const char* a, const char* b, int& result)
{
	ErrnoMaintainer errnoMaintainer;

	ICUCollateData* data = (ICUCollateData*)_LoadCategory(LC_COLLATE);
	if (data == NULL)
		return B_NO_MEMORY;
	return data->Strcoll(a, b, result);
}


status_t
ICULocaleBackend::Strxfrm(char* out, const char* in,
	size_t outSize, size_t& requiredSize)
{
	ErrnoMaintainer errnoMaintainer;

	ICUCollateData* data = (ICUCollateData*)_LoadCategory(LC_COLLATE);
	if (data == NULL)
		return B_NO_MEMORY;
	return data->Strxfrm(out, in, outSize, requiredSize);
}


status_t
ICULocaleBackend::Wcscoll(const wchar_t* a, const wchar_t* b, int& result)
{
	ErrnoMaintainer errnoMaintainer;

	ICUCollateData* data = (ICUCollateData*)_LoadCategory(LC_COLLATE);
	if (data == NULL)
		return B_NO_MEMORY;
	return data->Wcscoll(a, b, result);
}


status_t
ICULocaleBackend::Wcsxfrm(wchar_t* out, const wchar_t* in, size_t outSize,
	size_t& requiredSize)
{
	ErrnoMaintainer errnoMaintainer;

	ICUCollateData* data = (ICUCollateData*)_LoadCategory(LC_COLLATE);
	if (data == NULL)
		return B_NO_MEMORY;
	return data->Wcsxfrm(out, in, outSize, requiredSize);
}


status_t
ICULocaleBackend::TZSet(const char* timeZoneID, const char* tz)
{
	ErrnoMaintainer errnoMaintainer;

	return fTimeConversion.TZSet(timeZoneID, tz);
}


status_t
ICULocaleBackend::Localtime(const time_t* inTime, struct tm* tmOut)
{
	ErrnoMaintainer errnoMaintainer;

	return fTimeConversion.Localtime(inTime, tmOut);
}


status_t
ICULocaleBackend::Gmtime(const time_t* inTime, struct tm* tmOut)
{
	ErrnoMaintainer errnoMaintainer;

	return fTimeConversion.Gmtime(inTime, tmOut);
}


status_t
ICULocaleBackend::Mktime(struct tm* inOutTm, time_t& timeOut)
{
	ErrnoMaintainer errnoMaintainer;

	return fTimeConversion.Mktime(inOutTm, timeOut);
}


status_t
ICULocaleBackend::Timegm(struct tm* inOutTm, time_t& timeOut)
{
	ErrnoMaintainer errnoMaintainer;

	return fTimeConversion.Timegm(inOutTm, timeOut);
}


const char*
ICULocaleBackend::_QueryLocale(int category)
{
	if (category > LC_ALL && category <= LC_LAST)
		return fCategories[category].name;
	if (category != LC_ALL)
		return NULL;

	const char* first = fCategories[1].name;
	for (int i = 2; i <= LC_LAST; i++) {
		if (strcmp(first, fCategories[i].name) != 0) {
			snprintf(fLocaleDescription, sizeof(fLocaleDescription),
				"LC_COLLATE=%s;LC_CTYPE=%s;LC_MESSAGES=%s;LC_MONETARY=%s;"
				"LC_NUMERIC=%s;LC_TIME=%s", fCategories[LC_COLLATE].name,
				fCategories[LC_CTYPE].name, fCategories[LC_MESSAGES].name,
				fCategories[LC_MONETARY].name, fCategories[LC_NUMERIC].name,
				fCategories[LC_TIME].name);
			return fLocaleDescription;
		}
	}
	return first;
}


pthread_key_t
ICULocaleBackend::_CreateThreadLocalStorageKey()
{
	pthread_key_t key;

	pthread_key_create(&key, ICULocaleBackend::_DestroyThreadLocalStorageValue);

	return key;
}


void
ICULocaleBackend::_DestroyThreadLocalStorageValue(void* value)
{
	ICUThreadLocalStorageValue* tlsValue
		= static_cast<ICUThreadLocalStorageValue*>(value);

	delete tlsValue;
}


}	// namespace Libroot
}	// namespace BPrivate
