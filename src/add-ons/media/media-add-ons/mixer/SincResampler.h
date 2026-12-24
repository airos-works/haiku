/*
 * Copyright 2026 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _SINC_RESAMPLER_H
#define _SINC_RESAMPLER_H


#include "Resampler.h"


struct SincFilter;


/*!	Band-limited resampling to B_AUDIO_FLOAT with a windowed sinc filter.

	Unlike the other resamplers it knows the two sample rates, and keeps the
	exact position between two calls: the sample counts of a call only say how
	much there is to read and to write.
*/
class SincResampler : public Resampler {
public:
								SincResampler(uint32 sourceFormat,
									float sourceRate, float destRate);
	virtual						~SincResampler();

			status_t			InitCheck() const;

	virtual	void				Reset();

			// how much later a sample comes out, in source samples
			int32				Delay() const;

private:
	static	void				_Resample(Resampler* object, const void* source,
									int32 sourceSampleOffset,
									int32 sourceSampleCount, void* dest,
									int32 destSampleOffset,
									int32 destSampleCount, float gain);
			void				_Resample(const void* source,
									int32 sourceSampleOffset,
									int32 sourceSampleCount, void* dest,
									int32 destSampleOffset,
									int32 destSampleCount, float gain);
			bool				_Append(const void* source,
									int32 sampleOffset, int32 sampleCount);

private:
			uint32				fSourceFormat;
			SincFilter*			fFilter;

			// what the next outputs still need of the source
			float*				fSamples;
			int32				fSampleCount;
			int32				fSampleCapacity;

			// Where the next output's window starts in fSamples:
			// fIndex + fPhase / fFilter->rateDest
			int32				fIndex;
			int64				fPhase;
};


#endif // _SINC_RESAMPLER_H
