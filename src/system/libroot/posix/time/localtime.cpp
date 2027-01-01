/*
 * Copyright 2010, Oliver Tappe, zooey@hirschkaefer.de.
 * Distributed under the terms of the MIT License.
 */


#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <syscalls.h>

#include <StorageDefs.h>

#include <errno_private.h>
#include <libroot_private.h>
#include <locks.h>
#include "LocaleBackend.h"
#include "GregorianTime.h"


using BPrivate::Libroot::GetCurrentLocaleBackend;
using BPrivate::Libroot::LocaleBackend;


static char sStandardTZName[64] 		= { "GMT" };
static char sDaylightSavingTZName[64]	= { "GMT" };


char* tzname[2] = {
	sStandardTZName,
	sDaylightSavingTZName
};
long timezone = 0;
int daylight = 0;


// These three functions are used as a fallback when the locale backend could not
// be loaded, or for the POSIX locale. They are implemented in localtime_fallback.c.
extern "C" struct tm* __gmtime_r_fallback(const time_t* timep, struct tm* tmp);
extern "C" time_t __mktime_fallback(struct tm* tmp);
extern "C" time_t __timegm_fallback(struct tm* tmp);


// musl's arithmetic, in posix/musl/time
extern "C" int __secs_to_tm(long long t, struct tm* tm);
extern "C" long long __tm_to_secs(const struct tm* tm);


// The system's time zone, as the kernel had it when its generation was
// sTimeZoneGeneration. Asking for it at every conversion was a syscall.
static mutex sTimeZoneLock = MUTEX_INITIALIZER("time zone");
static char sTimeZoneID[B_FILE_NAME_LENGTH] = { "GMT" };
static int32 sTimeZoneGeneration;
static bool sTimeZoneKnown;


extern "C" void
__reinit_time_zone_after_fork()
{
	mutex_init(&sTimeZoneLock, "time zone");
	sTimeZoneKnown = false;
}


/*!	Brings the locale backend's time zone up to date: the system's, unless
	the TZ environment variable names another. The system's is asked from
	the kernel only when it has been changed (or when \a force is \c true).
*/
static void
update_time_zone(bool force)
{
	if (GetCurrentLocaleBackend() == NULL && LocaleBackend::LoadBackend() != B_OK)
		return;

	// Loading ICU and reading its time zone data can reach cancellation
	// points. Restore cancellation only after releasing the locale locks.
	int oldState = PTHREAD_CANCEL_DISABLE;
	pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &oldState);

	LocaleBackend* backend = GetCurrentLocaleBackend();
	mutex_lock(&sTimeZoneLock);

	int32 generation = __get_time_zone_generation();
	if (force || !sTimeZoneKnown || generation != sTimeZoneGeneration) {
		// (the generation is read first: a change during the syscall makes
		// the next call ask again)
		strlcpy(sTimeZoneID, "GMT", sizeof(sTimeZoneID));
		_kern_get_timezone(NULL, sTimeZoneID, sizeof(sTimeZoneID));
		sTimeZoneGeneration = generation;
		sTimeZoneKnown = true;
	}

	if (backend->TZSet(sTimeZoneID, getenv("TZ")) == B_WOULD_BLOCK) {
		// It needs ICU. Loading that has to be done without the lock: a
		// library that is being initialized may call localtime(), too, and its
		// thread has the runtime loader's lock.
		mutex_unlock(&sTimeZoneLock);
		LocaleBackend::PrepareICU(backend);
		mutex_lock(&sTimeZoneLock);
		backend->TZSet(sTimeZoneID, getenv("TZ"));
	}

	mutex_unlock(&sTimeZoneLock);
	pthread_setcancelstate(oldState, NULL);
}


extern "C" void
tzset(void)
{
	update_time_zone(true);
}


extern "C" struct tm*
localtime(const time_t* inTime)
{
	static tm tm;

	return localtime_r(inTime, &tm);
}


extern "C" struct tm*
localtime_r(const time_t* inTime, struct tm* tmOut)
{
	if (inTime == NULL) {
		__set_errno(EINVAL);
		return NULL;
	}

	update_time_zone(false);

	LocaleBackend* backend = GetCurrentLocaleBackend();

	if (backend != NULL) {
		status_t status = backend->Localtime(inTime, tmOut);

		if (status != B_OK)
			__set_errno(EOVERFLOW);

		return tmOut;
	}

	// without a locale backend, there are no timezones, so we fall back to
	// using a basic gmtime_r implementation.
	return __gmtime_r_fallback(inTime, tmOut);
}


extern "C" struct tm*
gmtime(const time_t* inTime)
{
	static tm tm;

	return gmtime_r(inTime, &tm);
}


extern "C" struct tm*
gmtime_r(const time_t* inTime, struct tm* tmOut)
{
	if (inTime == NULL) {
		__set_errno(EINVAL);
		return NULL;
	}

	// UTC needs neither a time zone nor a locale: arithmetic is enough, and
	// 50 times faster than an ICU calendar
	if (*inTime >= kFirstGregorianTime && *inTime <= kLastExactTime) {
		__secs_to_tm(*inTime, tmOut);
		tmOut->tm_isdst = 0;
		tmOut->tm_gmtoff = 0;
		tmOut->tm_zone = (char*)"GMT";
		return tmOut;
	}

	if (GetCurrentLocaleBackend() == NULL)
		LocaleBackend::LoadBackend();

	LocaleBackend* backend = GetCurrentLocaleBackend();

	if (backend != NULL) {
		status_t status = backend->Gmtime(inTime, tmOut);

		if (status != B_OK)
			__set_errno(EOVERFLOW);

		return tmOut;
	}

	// without a locale backend, we fall back to using a basic gmtime_r
	// implementation.
	return __gmtime_r_fallback(inTime, tmOut);
}


extern "C" time_t
mktime(struct tm* inTm)
{
	if (inTm == NULL) {
		__set_errno(EINVAL);
		return -1;
	}

	update_time_zone(false);

	LocaleBackend* backend = GetCurrentLocaleBackend();

	if (backend != NULL) {
		time_t timeOut;
		status_t status = backend->Mktime(inTm, timeOut);

		if (status != B_OK) {
			__set_errno(EOVERFLOW);
			return -1;
		}

		return timeOut;
	}

	// without a locale backend, we fall back to using a basic gmtime_r
	// implementation.
	return __mktime_fallback(inTm);
}


extern "C" time_t
timegm(struct tm* inTm)
{
	if (inTm == NULL) {
		__set_errno(EINVAL);
		return -1;
	}

	// the arithmetic, where it gives what the backend's calendar gives (see
	// gmtime_r())
	long long year = (long long)inTm->tm_year + 1900 + inTm->tm_mon / 12
		- (inTm->tm_mon % 12 < 0 ? 1 : 0);
	if (year >= kFirstGregorianYear) {
		long long seconds = __tm_to_secs(inTm);
		if (seconds >= kFirstGregorianTime && seconds <= kLastExactTime) {
			__secs_to_tm(seconds, inTm);
			inTm->tm_isdst = 0;
			inTm->tm_gmtoff = 0;
			inTm->tm_zone = (char*)"GMT";
			return (time_t)seconds;
		}
	}

	if (GetCurrentLocaleBackend() == NULL)
		LocaleBackend::LoadBackend();

	LocaleBackend* backend = GetCurrentLocaleBackend();

	if (backend != NULL) {
		time_t timeOut;
		status_t status = backend->Timegm(inTm, timeOut);

		if (status != B_OK) {
			__set_errno(EOVERFLOW);
			return -1;
		}

		return timeOut;
	}

	// without a locale backend, we fall back to using a basic timegm
	// implementation.
	return __timegm_fallback(inTm);
}
