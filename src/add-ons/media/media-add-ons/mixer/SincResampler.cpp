/*
 * Copyright 2026 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "SincResampler.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <new>

#include <Autolock.h>
#include <Locker.h>
#include <MediaDefs.h>

#include "MixerDebug.h"


// The length of the filter in samples of the lower one of the two rates, and
// the shape of its Kaiser window. Together: what the filter lets through ends
// at 91 % of the lower rate's half (20 kHz at 44.1 kHz), and aliases and images
// are 90 dB down from 109 % on. The delay is half the length, 0.7 ms.
static const int32 kTapCount = 64;
static const double kWindowBeta = 9.0;
static const int32 kWindowTermCount = 20;
	// of a power series: the rest is below the precision of a float

static const int32 kMinRowCount = 256;
static const int32 kMaxRowCount = 1024;

// How far, in source samples, the position may be ahead of or behind the
// sample counts of the calls before it is corrected. The mixer rounds the
// counts to whole samples, and splits a buffer in two.
static const int32 kTolerance = 2;

// Making a filter takes milliseconds, and the mixer waits for it. So that not
// every short sound has to make its own, some stay when they are not in use.
static const int32 kMaxUnusedFilters = 4;


typedef float float4 __attribute__((vector_size(16), aligned(4), may_alias));


/*!	The coefficients for a pair of rates, shared by all resamplers that need
	them. Row i holds the filter for a window that starts i / rowCount source
	samples before the output sample's; there is one row more, for
	interpolating between two of them.
*/
struct SincFilter {
	int64				rateSource;
	int64				rateDest;
		// without their common divisor

	int32				tapCount;
	int32				rowCount;
	int32				rowsPerPhase;
		// 0, if there are too many phases for a row each
	float*				rows;

	int32				references;
	SincFilter*			next;

	const float* Row(int32 row) const
	{
		return rows + (size_t)row * tapCount;
	}
};


static BLocker sFilterLock("mixer resampling filters");
static SincFilter* sFilters;


/*!	Computes a row of coefficients. All sound waits while the mixer makes a
	filter, thus the shortcuts: the sine of each tap's angle comes from the one
	before, and the window is computed for four taps at a time.

	The Kaiser window is I0(beta * sqrt(1 - r^2)) / I0(beta), with r from -1 to
	1 over its length. \a window has the power series of I0 in 1 - r^2.
*/
static void
fill_row(float* row, int32 tapCount, double cutoff, double offset,
	const float* window)
{
	const double half = tapCount / 2.0;
	const double angleStep = M_PI * cutoff;
	const double stepSin = sin(angleStep);
	const double stepCos = cos(angleStep);
	double angleSin = sin(angleStep * (1 - half - offset));
	double angleCos = cos(angleStep * (1 - half - offset));
	double sum = 0;

	for (int32 i = 0; i < tapCount; i += 4) {
		float sinc[4];
		float square[4];
		for (int32 j = 0; j < 4; j++) {
			// the tap's distance from the output sample
			double x = i + j - (half - 1) - offset;
			double angle = angleStep * x;
			sinc[j] = fabs(x) >= half ? 0
				: fabs(angle) < 1e-9 ? 1 : angleSin / angle;
			square[j] = 1 - (x / half) * (x / half);

			const double nextSin = angleSin * stepCos + angleCos * stepSin;
			angleCos = angleCos * stepCos - angleSin * stepSin;
			angleSin = nextSin;
		}

		const float4 squares = *(const float4*)square;
		float4 value = {};
		for (int32 k = kWindowTermCount - 1; k >= 0; k--)
			value = value * squares + window[k];
		value *= *(const float4*)sinc;
		*(float4*)(row + i) = value;
		sum += (double)value[0] + value[1] + value[2] + value[3];
	}

	// constant input has to give constant output
	for (int32 i = 0; i < tapCount; i++)
		row[i] /= sum;
}


static SincFilter*
acquire_filter(int64 rateSource, int64 rateDest)
{
	int64 a = rateSource;
	int64 b = rateDest;
	while (b != 0) {
		int64 rest = a % b;
		a = b;
		b = rest;
	}
	rateSource /= a;
	rateDest /= a;

	BAutolock locker(sFilterLock);

	for (SincFilter* filter = sFilters; filter != NULL; filter = filter->next) {
		if (filter->rateSource == rateSource && filter->rateDest == rateDest) {
			filter->references++;
			return filter;
		}
	}

	// To a lower rate, the filter has to cut off below the source's highest
	// frequency, and be longer by the same factor.
	const double cutoff = rateDest < rateSource
		? double(rateDest) / rateSource : 1.0;
	if (cutoff < 1.0 / 64)
		return NULL;

	SincFilter* filter = new(std::nothrow) SincFilter;
	if (filter == NULL)
		return NULL;

	filter->rateSource = rateSource;
	filter->rateDest = rateDest;
	filter->tapCount = ((int32)ceil(kTapCount / cutoff) + 15) & ~15;
	filter->rowsPerPhase = 0;
	filter->rowCount = 512;
	if (rateDest <= kMaxRowCount) {
		filter->rowsPerPhase = (kMinRowCount + rateDest - 1) / rateDest;
		filter->rowCount = filter->rowsPerPhase * rateDest;
	}

	filter->rows = (float*)malloc(sizeof(float) * filter->tapCount
		* (filter->rowCount + 1));
	if (filter->rows == NULL) {
		delete filter;
		return NULL;
	}

	// I0(x) is the sum of (x^2 / 4)^k / (k!)^2; the scale does not matter
	float window[kWindowTermCount];
	double term = 1;
	for (int32 k = 0; k < kWindowTermCount; k++) {
		window[k] = term;
		term *= kWindowBeta * kWindowBeta / 4 / ((k + 1) * (k + 1));
	}

	for (int32 row = 0; row <= filter->rowCount; row++) {
		fill_row(filter->rows + (size_t)row * filter->tapCount,
			filter->tapCount, cutoff, double(row) / filter->rowCount,
			window);
	}

	filter->references = 1;
	filter->next = sFilters;
	sFilters = filter;
	return filter;
}


static void
release_filter(SincFilter* filter)
{
	if (filter == NULL)
		return;

	BAutolock locker(sFilterLock);
	if (--filter->references > 0)
		return;

	// the newest are first in the list
	int32 unused = 0;
	SincFilter** link = &sFilters;
	while (*link != NULL) {
		SincFilter* current = *link;
		if (current->references == 0 && ++unused > kMaxUnusedFilters) {
			*link = current->next;
			free(current->rows);
			delete current;
		} else
			link = &current->next;
	}
}


/*!	The compiler makes SSE or NEON code of this. \a count is a multiple of 16. */
static inline float
filter_sample(const float* samples, const float* row, int32 count)
{
	float4 sum0 = {};
	float4 sum1 = {};
	float4 sum2 = {};
	float4 sum3 = {};
	for (int32 i = 0; i < count; i += 16) {
		sum0 += *(const float4*)(samples + i) * *(const float4*)(row + i);
		sum1 += *(const float4*)(samples + i + 4)
			* *(const float4*)(row + i + 4);
		sum2 += *(const float4*)(samples + i + 8)
			* *(const float4*)(row + i + 8);
		sum3 += *(const float4*)(samples + i + 12)
			* *(const float4*)(row + i + 12);
	}
	sum0 += sum1 + sum2 + sum3;
	return sum0[0] + sum0[1] + sum0[2] + sum0[3];
}


template<typename Type> static void
convert_samples(float* dest, const void* _source, int32 sampleOffset,
	int32 count, float middle, float scale)
{
	const char* source = (const char*)_source;
	for (int32 i = 0; i < count; i++) {
		dest[i] = (*(const Type*)source - middle) * scale;
		source += sampleOffset;
	}
}


/*!	Leaves out what can't be heard, 300 dB below full scale, and what is not a
	number. Effects and synthesizers fade out into denormal numbers, with which
	many CPUs take more than thirty times as long for a sum.
*/
static void
copy_float_samples(float* dest, const void* _source, int32 sampleOffset,
	int32 count)
{
	const char* source = (const char*)_source;
	for (int32 i = 0; i < count; i++) {
		const float value = *(const float*)source;
		const float size = fabsf(value);
		dest[i] = size > 1e-15f && size < 1e15f ? value : 0.0f;
		source += sampleOffset;
	}
}


// #pragma mark - SincResampler


SincResampler::SincResampler(uint32 sourceFormat, float sourceRate,
	float destRate)
	:
	Resampler(),
	fSourceFormat(sourceFormat),
	fFilter(NULL),
	fSamples(NULL),
	fSampleCount(0),
	fSampleCapacity(0),
	fIndex(0),
	fPhase(0)
{
	fFunc = &SincResampler::_Resample;

	// A rate may have a fraction. This is exact for a float from 8192 on.
	int64 rateSource = llrint(sourceRate * 1024.0);
	int64 rateDest = llrint(destRate * 1024.0);
	if (rateSource <= 0 || rateDest <= 0)
		return;

	fFilter = acquire_filter(rateSource, rateDest);
	if (fFilter == NULL)
		return;

	fSampleCapacity = fFilter->tapCount + kTolerance + 4096;
	fSamples = (float*)malloc(fSampleCapacity * sizeof(float));
	if (fSamples == NULL) {
		release_filter(fFilter);
		fFilter = NULL;
		return;
	}
	Reset();
}


SincResampler::~SincResampler()
{
	release_filter(fFilter);
	free(fSamples);
}


status_t
SincResampler::InitCheck() const
{
	return fFilter != NULL ? B_OK : B_NO_INIT;
}


void
SincResampler::Reset()
{
	if (fFilter == NULL)
		return;

	// Start with silence, for the first outputs to look back at.
	fSampleCount = fFilter->tapCount + kTolerance;
	memset(fSamples, 0, fSampleCount * sizeof(float));
	fIndex = 0;
	fPhase = 0;
}


int32
SincResampler::Delay() const
{
	return fFilter != NULL ? fFilter->tapCount / 2 + 1 + kTolerance : 0;
}


/*static*/ void
SincResampler::_Resample(Resampler* object, const void* source,
	int32 sourceSampleOffset, int32 sourceSampleCount, void* dest,
	int32 destSampleOffset, int32 destSampleCount, float gain)
{
	static_cast<SincResampler*>(object)->_Resample(source, sourceSampleOffset,
		sourceSampleCount, dest, destSampleOffset, destSampleCount, gain);
}


void
SincResampler::_Resample(const void* source, int32 sourceSampleOffset,
	int32 sourceSampleCount, void* _dest, int32 destSampleOffset,
	int32 destSampleCount, float gain)
{
	char* dest = (char*)_dest;

	if (!_Append(source, sourceSampleOffset, sourceSampleCount)) {
		for (int32 i = 0; i < destSampleCount; i++) {
			*(float*)dest = 0;
			dest += destSampleOffset;
		}
		return;
	}

	const int32 tapCount = fFilter->tapCount;
	const int64 rateSource = fFilter->rateSource;
	const int64 rateDest = fFilter->rateDest;

	// How far this call gets, and how far it should get: the window that
	// follows the last output then starts so that the samples left over are
	// enough for it. The position may be up to an output sample behind that,
	// as the count of outputs is rounded down.
	const double step = double(rateSource) / rateDest;
	const double start = fIndex + double(fPhase) / rateDest;
	const double end = start + destSampleCount * step;
	const double targetEnd = fSampleCount - tapCount - kTolerance;

	if (end <= targetEnd + kTolerance
		&& end >= targetEnd - step - kTolerance
		&& fFilter->rowsPerPhase > 0) {
		// the usual case
		int32 index = fIndex;
		int32 phase = (int32)fPhase;
		const int32 indexStep = (int32)(rateSource / rateDest);
		const int32 phaseStep = (int32)(rateSource % rateDest);

		for (int32 i = 0; i < destSampleCount; i++) {
			*(float*)dest = gain * filter_sample(fSamples + index,
				fFilter->Row(phase * fFilter->rowsPerPhase), tapCount);
			dest += destSampleOffset;

			index += indexStep;
			phase += phaseStep;
			if (phase >= rateDest) {
				phase -= rateDest;
				index++;
			}
		}

		fIndex = index;
		fPhase = phase;
	} else {
		// Either there are too many phases to have a row for each, or the
		// counts do not fit the rates: the mixer makes a buffer that comes a
		// bit late or early longer or shorter by a sample. Then stretch this
		// call's output accordingly.
		bool stretch = end > targetEnd + kTolerance
			|| end < targetEnd - step - kTolerance;
		double actualStep = step;
		if (stretch) {
			actualStep = destSampleCount > 0
				? (targetEnd - start) / destSampleCount : 0;
			if (actualStep < 0)
				actualStep = 0;
		}

		for (int32 i = 0; i < destSampleCount; i++) {
			double position = start + i * actualStep;
			int32 index = (int32)position;
			double rowPosition = (position - index) * fFilter->rowCount;
			int32 row = (int32)rowPosition;
			if (row >= fFilter->rowCount)
				row = fFilter->rowCount - 1;
			float fraction = rowPosition - row;

			float before = filter_sample(fSamples + index, fFilter->Row(row),
				tapCount);
			float after = filter_sample(fSamples + index, fFilter->Row(row + 1),
				tapCount);
			*(float*)dest = gain * (before + (after - before) * fraction);
			dest += destSampleOffset;
		}

		if (stretch) {
			double position = targetEnd > start ? targetEnd : start;
			fIndex = (int32)position;
			fPhase = (int64)((position - fIndex) * rateDest);
		} else {
			int64 phase = fPhase + destSampleCount * rateSource;
			fIndex += phase / rateDest;
			fPhase = phase % rateDest;
		}
	}

	// keep what the next call needs
	if (fIndex > fSampleCount)
		fIndex = fSampleCount;
	fSampleCount -= fIndex;
	memmove(fSamples, fSamples + fIndex, fSampleCount * sizeof(float));
	fIndex = 0;
}


bool
SincResampler::_Append(const void* source, int32 sampleOffset,
	int32 sampleCount)
{
	if (fFilter == NULL || sampleCount < 0)
		return false;

	if (fSampleCount + sampleCount > fSampleCapacity) {
		int32 capacity = fSampleCount + sampleCount + 1024;
		float* samples = (float*)realloc(fSamples, capacity * sizeof(float));
		if (samples == NULL)
			return false;
		fSamples = samples;
		fSampleCapacity = capacity;
	}

	float* dest = fSamples + fSampleCount;
	switch (fSourceFormat) {
		case media_raw_audio_format::B_AUDIO_FLOAT:
			copy_float_samples(dest, source, sampleOffset, sampleCount);
			break;
		case media_raw_audio_format::B_AUDIO_INT:
			convert_samples<int32>(dest, source, sampleOffset, sampleCount, 0,
				1.0f / INT32_MAX);
			break;
		case media_raw_audio_format::B_AUDIO_SHORT:
			convert_samples<int16>(dest, source, sampleOffset, sampleCount, 0,
				1.0f / INT16_MAX);
			break;
		case media_raw_audio_format::B_AUDIO_CHAR:
			convert_samples<int8>(dest, source, sampleOffset, sampleCount, 0,
				1.0f / INT8_MAX);
			break;
		case media_raw_audio_format::B_AUDIO_UCHAR:
			convert_samples<uint8>(dest, source, sampleOffset, sampleCount, 128,
				2.0f / UINT8_MAX);
			break;
		default:
			ERROR("SincResampler: unknown source format 0x%x\n", fSourceFormat);
			return false;
	}

	fSampleCount += sampleCount;
	return true;
}
