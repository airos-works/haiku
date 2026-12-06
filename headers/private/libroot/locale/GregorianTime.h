#ifndef _LIBROOT_GREGORIAN_TIME_H
#define _LIBROOT_GREGORIAN_TIME_H


// The ICU backend's calendar is the Julian one before 1582-10-15 (and its
// day of the year counts the days 1582 had), and it computes in milliseconds
// held in a double, which are exact up to 2^53. Between these limits the
// arithmetic gives the same results as the backend; outside of them the
// backend is still asked.
static const long long kFirstGregorianYear = 1583;
static const long long kFirstGregorianTime = -12212553600LL;
	// 1583-01-01 00:00:00 UTC
static const long long kLastExactTime = 9007199254740LL;


#endif
