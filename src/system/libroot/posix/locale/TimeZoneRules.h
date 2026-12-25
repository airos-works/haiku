/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _LIBROOT_TIME_ZONE_RULES_H
#define _LIBROOT_TIME_ZONE_RULES_H


#include <SupportDefs.h>


namespace BPrivate {
namespace Libroot {


/*!	The offsets of one time zone from UTC, taken from ICU's data file without
	ICU. All times are in seconds since 1970, all offsets in seconds.
*/
class TimeZoneRules {
public:
								TimeZoneRules();
								~TimeZoneRules();

			status_t			SetTo(const char* id);
									// ICU's name of a zone; other forms are
									// not found
			void				Swap(TimeZoneRules& other);
			bool				IsSet() const
									{ return fData != NULL; }

			void				GetOffset(int64 time, int32& _raw,
									int32& _dst) const;
			bool				UsesDST(int64 now) const;
			int32				DSTSavings(int64 now) const;

			int32				Index() const
									{ return fIndex; }
									// in ICU's list of zones

private:
			friend class ZoneInfoFile;

			struct Rule {
				int32			month;
				int32			dayOfWeek;
				int32			day;
				int32			time;
				int32			timeMode;
				int32			mode;

				void			Decode(const int32* values);
				int32			Compare(int32 month, int32 monthLength,
									int32 previousMonthLength, int32 day,
									int32 dayOfWeek, int32 seconds) const;
			};

			void				_Unset();
			int32				_TypeAt(int32 transition) const;
			int32				_FinalDST(int64 time) const;

private:
			int32				fIndex;
			void*				fData;
									// holds the arrays
			int64*				fTransitions;
			int32*				fTypeOffsets;
									// pairs of raw offset and DST
			uint8*				fTypes;
									// index of the pair that is valid from
									// a transition on
			int32				fTransitionCount;

			bool				fHasFinalRule;
			int64				fFinalStart;
			int32				fFinalRawOffset;
			int32				fFinalSavings;
			Rule				fFinalStartRule;
			Rule				fFinalEndRule;
};


}	// namespace Libroot
}	// namespace BPrivate


#endif	// _LIBROOT_TIME_ZONE_RULES_H
