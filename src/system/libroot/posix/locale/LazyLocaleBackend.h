/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _LAZY_LOCALE_BACKEND_H
#define _LAZY_LOCALE_BACKEND_H


#include <locks.h>

#include "LocaleBackend.h"
#include "TimeZoneRules.h"


namespace BPrivate {
namespace Libroot {


/*!	The locale backend programs get. It knows by itself what nearly every
	program asks for: locale names, the character functions and conversions of
	UTF-8 locales, number formats, how ASCII strings sort in most languages, and
	the local time in the time zones that have a name.
	Everything else is ICU's: its add-on (libroot-addon-icu.so) is loaded when
	it is asked for the first time. Loading it at the first setlocale() took
	longer than most command line programs run.
*/
class LazyLocaleBackend : public LocaleBackend {
public:
								LazyLocaleBackend();
	virtual						~LazyLocaleBackend();

	virtual void				Initialize(LocaleDataBridge* dataBridge);

	virtual	const char*			SetLocale(int category, const char* locale);
	virtual	const struct lconv*	LocaleConv();
	virtual	const struct lc_time_t*	LCTimeInfo();

	virtual	int					IsWCType(wint_t wc, wctype_t charClass);
	virtual	status_t			ToWCTrans(wint_t wc, wctrans_t transition,
									wint_t& result);

	virtual status_t			MultibyteToWchar(wchar_t* wcOut, const char* mb,
									size_t mbLength, mbstate_t* mbState,
									size_t& lengthOut);
	virtual status_t			MultibyteStringToWchar(wchar_t* wcDest,
									size_t wcDestLength, const char** mbSource,
									size_t mbSourceLength, mbstate_t* mbState,
									size_t& lengthOut);
	virtual status_t			WcharToMultibyte(char* mbOut, wchar_t wc,
									mbstate_t* mbState, size_t& lengthOut);
	virtual status_t			WcharStringToMultibyte(char* mbDest,
									size_t mbDestLength,
									const wchar_t** wcSource,
									size_t wcSourceLength, mbstate_t* mbState,
									size_t& lengthOut);

	virtual	const char*			GetLanginfo(int index);

	virtual	status_t			Strcoll(const char* a, const char* b, int& out);
	virtual status_t			Strxfrm(char* out, const char* in,
									size_t outSize, size_t& requiredSize);
	virtual	status_t			Wcscoll(const wchar_t* a, const wchar_t* b,
									int& out);
	virtual status_t			Wcsxfrm(wchar_t* out, const wchar_t* in,
									size_t outSize, size_t& requiredSize);

	virtual status_t			TZSet(const char* timeZoneID, const char* tz);
	virtual	status_t			Localtime(const time_t* inTime,
									struct tm* tmOut);
	virtual status_t			Gmtime(const time_t* inTime, struct tm* tmOut);
	virtual status_t			Mktime(struct tm* inOutTm, time_t& timeOut);
	virtual status_t			Timegm(struct tm* inOutTm, time_t& timeOut);

			void				PrepareICU()
									{ _ICU(); }
	static	bool				IsCreatingICU();

private:
	static	const size_t		kNameSize = 128;
	static	const size_t		kTimeZoneIDSize = 128;
									// as the ICU backend has them

			enum ctype_encoding {
				ENCODING_ASCII,
				ENCODING_UTF8,
				ENCODING_ICU
			};

			const char*			_QueryLocale(int category);
			bool				_SetKnown(int category, const char* name,
									const char* codeset);
			bool				_SetUnknown(int category, const char* name);
			void				_SetCtype(const char* name,
									const char* codeset);
			void				_UpdateLocaleConv();

			LocaleBackend*		_ICU();
			LocaleBackend*		_ICUIfLoaded() const
									{ return __atomic_load_n(&fICU,
										__ATOMIC_ACQUIRE); }
			LocaleBackend*		_CreateICU();

			status_t			_SetTimeZone(const char* timeZoneID,
									const char* tz);
			LocaleBackend*		_ICUForLocalTime();

private:
			LocaleDataBridge*	fDataBridge;
			LocaleDataBridge*	fICUDataBridge;
			LocaleBackend*		fICU;

			char				fNames[LC_LAST + 1][kNameSize];
			char				fTimeMessagesName[kNameSize];
									// LC_MESSAGES when LC_TIME was last set:
									// the language of the time strings
			char				fLocaleDescription[1024];
			bool				fIsPosix[LC_LAST + 1];

			ctype_encoding		fEncoding;
			char				fCodeset[16];
			unsigned short		fClassInfo[384];
			int					fToLowerMap[384];
			int					fToUpperMap[384];
									// The tables of LC_CTYPE, changed in
									// place: threads keep pointers to them.
			bool				fPlainCollation;
									// ASCII sorts as in the root locale
			bool				fLocaleConvKnown;
			struct lconv		fLocaleConv;

			TimeZoneRules		fTimeZone;
			char				fTimeZoneName[kTimeZoneIDSize];
									// ICU's name of fTimeZone
			char				fTimeZoneID[kTimeZoneIDSize];
									// what was asked for last
			bool				fTimeZoneByICU;
									// the zone is one only ICU can handle
};


// UTF8Ctype.cpp
extern const unsigned short gUTF8ClassInfo[384];

int utf8_is_wctype(wint_t wc, wctype_t charClass);
status_t utf8_to_wctrans(wint_t wc, wctrans_t transition, wint_t& result);
status_t utf8_mb_to_wchar(bool ascii, wchar_t* wcOut, const char* mb,
	size_t mbLength, mbstate_t* mbState, size_t& lengthOut);
status_t utf8_mb_string_to_wchar(bool ascii, wchar_t* wcDest,
	size_t wcDestLength, const char** mbSource, size_t mbSourceLength,
	mbstate_t* mbState, size_t& lengthOut);
status_t utf8_wchar_to_mb(bool ascii, char* mbOut, wchar_t wc,
	mbstate_t* mbState, size_t& lengthOut);
status_t utf8_wchar_string_to_mb(bool ascii, char* mbDest, size_t mbDestLength,
	const wchar_t** wcSource, size_t wcSourceLength, mbstate_t* mbState,
	size_t& lengthOut);


}	// namespace Libroot
}	// namespace BPrivate


#endif	// _LAZY_LOCALE_BACKEND_H
