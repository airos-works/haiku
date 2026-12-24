/*
 * Copyright 2026 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Plays sines through the audio mixer's resamplers, with the sample counts the
	mixer would use, and compares the result with the ideal sine. Exits with 0
	if the default resampler is as good as it should be.
*/


#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>

#include <MediaDefs.h>
#include <OS.h>

#include <Interpolate.h>
#include <Resampler.h>
#include <SincResampler.h>


typedef media_raw_audio_format raw;

static int32 sChecks = 0;
static int32 sFailures = 0;


static void
check(bool ok, const char* what, double value, double limit)
{
	sChecks++;
	if (!ok) {
		sFailures++;
		printf("FAILED: %s: %g, limit %g\n", what, value, limit);
	}
}


struct result {
	double	gain;	// dB
	double	noise;	// distortion and noise against the sine, dB
};


template<typename Type> static void
make_sine(std::vector<Type>& samples, double frequency, double rate,
	double amplitude, double middle)
{
	for (size_t i = 0; i < samples.size(); i++) {
		double value = middle + amplitude * sin(2 * M_PI * frequency * i / rate);
		samples[i] = (Type)(sizeof(Type) == sizeof(float) && amplitude <= 1
			? value : floor(value + 0.5));
	}
}


/*!	Resamples as MixerInput::BufferReceived() does: buffer by buffer, with the
	count of output samples rounded down and the rest carried over.
*/
static void
resample(Resampler& resampler, const void* input, size_t sampleSize,
	int32 count, double inputRate, double outputRate, int32 bufferFrames,
	std::vector<float>& output)
{
	double fractional = 0;
	const char* source = (const char*)input;
	while (count > 0) {
		int32 inCount = min_c(count, bufferFrames);
		double frames = inCount * outputRate / inputRate;
		int32 outCount = (int32)frames;
		fractional += frames - outCount;
		if (fractional >= 1) {
			fractional -= 1;
			outCount++;
		}

		size_t position = output.size();
		output.resize(position + outCount);
		resampler.Resample(source, sampleSize, inCount, output.data() + position,
			sizeof(float), outCount, 1);
		source += inCount * sampleSize;
		count -= inCount;
	}
}


static result
analyze(const std::vector<float>& output, double frequency, double rate)
{
	// least squares fit of a sine of this frequency; the first samples are
	// the filter's start
	size_t first = 4096;
	double ss = 0, sc = 0, cc = 0, ys = 0, yc = 0;
	for (size_t i = first; i < output.size(); i++) {
		double s = sin(2 * M_PI * frequency * i / rate);
		double c = cos(2 * M_PI * frequency * i / rate);
		ss += s * s;
		sc += s * c;
		cc += c * c;
		ys += output[i] * s;
		yc += output[i] * c;
	}
	double det = ss * cc - sc * sc;
	double a = (ys * cc - yc * sc) / det;
	double b = (yc * ss - ys * sc) / det;

	double noise = 0;
	for (size_t i = first; i < output.size(); i++) {
		double difference = output[i]
			- a * sin(2 * M_PI * frequency * i / rate)
			- b * cos(2 * M_PI * frequency * i / rate);
		noise += difference * difference;
	}
	noise = sqrt(noise / (output.size() - first));
	double amplitude = sqrt(a * a + b * b);

	result value;
	value.gain = 20 * log10(amplitude / 0.5 + 1e-12);
	value.noise = 20 * log10(noise * sqrt(2) / 0.5 + 1e-12);
	return value;
}


static result
measure(bool sinc, double inputRate, double outputRate, double frequency,
	int32 bufferFrames)
{
	std::vector<float> input((size_t)(inputRate * 0.7));
	make_sine(input, frequency, inputRate, 0.5, 0);

	Resampler* resampler = sinc
		? (Resampler*)new SincResampler(raw::B_AUDIO_FLOAT, inputRate,
			outputRate)
		: (Resampler*)new Interpolate(raw::B_AUDIO_FLOAT, raw::B_AUDIO_FLOAT);
	std::vector<float> output;
	resample(*resampler, input.data(), sizeof(float), input.size(), inputRate,
		outputRate, bufferFrames, output);
	delete resampler;

	return analyze(output, frequency, outputRate);
}


static void
test_quality()
{
	static const struct {
		double	input;
		double	output;
	} kRates[] = {
		{ 44100, 48000 }, { 48000, 44100 }, { 44100, 96000 }, { 44100, 192000 },
		{ 96000, 48000 }, { 192000, 48000 }, { 22050, 48000 }, { 8000, 48000 },
		{ 11025, 44100 }, { 32000, 48000 }, { 88200, 48000 }, { 44056, 48000 },
		{ (float)47952.05, 48000 }, { 8000, 192000 }, { 192000, 8000 }
	};

	printf("gain and distortion + noise in dB, linear and sinc:\n");
	for (size_t i = 0; i < B_COUNT_OF(kRates); i++) {
		const double low = min_c(kRates[i].input, kRates[i].output);
		// parts of half the lower rate
		static const double kPart[] = { 0.0453, 0.2268, 0.4535, 0.6803, 0.9 };
		for (size_t j = 0; j < B_COUNT_OF(kPart); j++) {
			double frequency = floor(low / 2 * kPart[j]) + 0.37;
			// 20 ms, and a count that does not come out even
			result linear = measure(false, kRates[i].input, kRates[i].output,
				frequency, (int32)(kRates[i].input / 50));
			result sinc = measure(true, kRates[i].input, kRates[i].output,
				frequency, (int32)(kRates[i].input / 50));
			result odd = measure(true, kRates[i].input, kRates[i].output,
				frequency, 1024);
			printf("  %8g -> %6g Hz, %8.1f Hz: %6.2f %7.1f, %6.3f %7.1f, "
				"%6.3f %7.1f\n", kRates[i].input, kRates[i].output, frequency,
				linear.gain, linear.noise, sinc.gain, sinc.noise, odd.gain,
				odd.noise);

			char what[100];
			snprintf(what, sizeof(what), "%g -> %g Hz, noise at %g Hz",
				kRates[i].input, kRates[i].output, frequency);
			check(sinc.noise < -85, what, sinc.noise, -85);
			check(odd.noise < -85, what, odd.noise, -85);
			snprintf(what, sizeof(what), "%g -> %g Hz, gain at %g Hz",
				kRates[i].input, kRates[i].output, frequency);
			check(fabs(sinc.gain) < 0.05, what, sinc.gain, 0.05);
		}
	}
}


/*!	What the lower rate can't hold must vanish, not come back as another tone.
*/
static void
test_aliases()
{
	static const struct {
		double	input;
		double	output;
		double	frequency;
	} kTones[] = {
		{ 96000, 48000, 26200 }, { 96000, 48000, 40000 },
		{ 192000, 48000, 70000 }, { 48000, 32000, 17600 },
		{ 88200, 44100, 30000 }
	};
	for (size_t i = 0; i < B_COUNT_OF(kTones); i++) {
		std::vector<float> input((size_t)(kTones[i].input / 2));
		make_sine(input, kTones[i].frequency, kTones[i].input, 0.5, 0);
		double level[2];
		for (int32 sinc = 0; sinc < 2; sinc++) {
			Resampler* resampler = sinc != 0
				? (Resampler*)new SincResampler(raw::B_AUDIO_FLOAT,
					kTones[i].input, kTones[i].output)
				: (Resampler*)new Interpolate(raw::B_AUDIO_FLOAT,
					raw::B_AUDIO_FLOAT);
			std::vector<float> output;
			resample(*resampler, input.data(), sizeof(float), input.size(),
				kTones[i].input, kTones[i].output, 960, output);
			delete resampler;
			double sum = 0;
			for (size_t j = 4096; j < output.size(); j++)
				sum += output[j] * output[j];
			level[sinc] = 20 * log10(sqrt(2 * sum / (output.size() - 4096)) / 0.5
				+ 1e-12);
		}
		printf("  %g -> %g Hz, alias of %g Hz: linear %.1f dB, sinc %.1f dB\n",
			kTones[i].input, kTones[i].output, kTones[i].frequency, level[0],
			level[1]);
		check(level[1] < -80, "alias", level[1], -80);
	}
}


template<typename Type> static void
test_format(uint32 format, double amplitude, double middle, double limit,
	const char* name)
{
	std::vector<Type> input(30000);
	make_sine(input, 997, 44100, amplitude, middle);
	SincResampler resampler(format, 44100, 48000);
	std::vector<float> output;
	resample(resampler, input.data(), sizeof(Type), input.size(), 44100, 48000,
		882, output);
	result value = analyze(output, 997, 48000);
	printf("  %s: gain %.3f dB, noise %.1f dB\n", name, value.gain, value.noise);
	check(value.noise < limit, name, value.noise, limit);
	check(fabs(value.gain) < 0.1, name, value.gain, 0.1);
}


static void
test_counts()
{
	// The size of the buffers must not make a difference.
	std::vector<float> input(44100);
	for (size_t i = 0; i < input.size(); i++)
		input[i] = rand() / (RAND_MAX / 1.6) - 0.8;

	std::vector<float> reference;
	SincResampler first(raw::B_AUDIO_FLOAT, 44100, 48000);
	resample(first, input.data(), sizeof(float), input.size(), 44100, 48000,
		882, reference);
	static const int32 kSizes[] = { 1, 7, 100, 441, 1024, 4096, 44100 };
	for (size_t i = 0; i < B_COUNT_OF(kSizes); i++) {
		SincResampler second(raw::B_AUDIO_FLOAT, 44100, 48000);
		std::vector<float> output;
		resample(second, input.data(), sizeof(float), input.size(), 44100,
			48000, kSizes[i], output);
		size_t count = min_c(output.size(), reference.size());
		check(count + 1 >= reference.size(), "length", count, reference.size());
		int32 different = 0;
		for (size_t j = 0; j < count; j++) {
			if (output[j] != reference[j])
				different++;
		}
		check(different == 0, "samples that depend on the buffer size",
			different, 0);
	}

	// Counts that do not fit the rates: nothing may be written outside of the
	// output, nor read outside of the input, and it has to stay a sine.
	static const double kRates[] = { 8000, 44100, 44056, 48000, 192000 };
	for (int32 round = 0; round < 2000; round++) {
		double inputRate = kRates[rand() % B_COUNT_OF(kRates)];
		double outputRate = kRates[rand() % B_COUNT_OF(kRates)];
		if (inputRate == outputRate)
			continue;
		SincResampler resampler(raw::B_AUDIO_FLOAT, inputRate, outputRate);
		for (int32 i = 0; i < 20; i++) {
			int32 inCount = rand() % 3 == 0 ? rand() % 4 : rand() % 1000;
			int32 outCount = inCount * outputRate / inputRate + rand() % 5 - 2;
			if (rand() % 10 == 0)
				outCount = rand() % 2000;
			outCount = max_c(outCount, 0);

			// malloc() so that a tool can see reads outside
			float* source = (float*)malloc(max_c(inCount, 1) * sizeof(float));
			for (int32 j = 0; j < inCount; j++)
				source[j] = 0.5;
			std::vector<float> dest(outCount + 2, 77.0f);
			resampler.Resample(source, sizeof(float), inCount, &dest[1],
				sizeof(float), outCount, 1);
			free(source);
			bool inside = dest[0] == 77.0f && dest[outCount + 1] == 77.0f;
			check(inside, "written outside", 0, 0);
			for (int32 j = 1; j <= outCount; j++) {
				if (!(fabs(dest[j]) < 0.65)) {
					check(false, "value", dest[j], 0.65);
					break;
				}
			}
		}
	}

	// one sample more or less now and then, as for a buffer that is late
	SincResampler resampler(raw::B_AUDIO_FLOAT, 44100, 48000);
	std::vector<float> sine(882 * 500);
	make_sine(sine, 200, 44100, 0.5, 0);
	float last = 0;
	double largest = 0;
	for (int32 i = 0; i < 500; i++) {
		int32 count = 960 + (i % 7 == 3 ? 1 : i % 11 == 5 ? -1 : 0);
		std::vector<float> dest(count);
		resampler.Resample(&sine[i * 882], sizeof(float), 882, &dest[0],
			sizeof(float), count, 1);
		for (int32 j = 0; j < count; j++) {
			largest = max_c(largest, fabs(dest[j] - last));
			last = dest[j];
		}
	}
	// the sine's own steepest step is 0.0131
	check(largest < 0.0145, "step in a sine with corrected counts", largest,
		0.0145);
}


/*!	A stream that starts again after a pause, and sources that contain more than
	numbers one can hear.
*/
static void
test_reset()
{
	std::vector<float> loud(882, 0.5f);
	std::vector<float> input(882);
	make_sine(input, 997, 44100, 0.5, 0);

	for (int32 sinc = 0; sinc < 2; sinc++) {
		std::vector<float> output[2];
		for (int32 used = 0; used < 2; used++) {
			Resampler* resampler = sinc != 0
				? (Resampler*)new SincResampler(raw::B_AUDIO_FLOAT, 44100, 48000)
				: (Resampler*)new Interpolate(raw::B_AUDIO_FLOAT,
					raw::B_AUDIO_FLOAT);
			if (used != 0) {
				std::vector<float> ignored;
				resample(*resampler, loud.data(), sizeof(float), loud.size(),
					44100, 48000, 500, ignored);
				resampler->Reset();
			}
			resample(*resampler, input.data(), sizeof(float), input.size(),
				44100, 48000, 882, output[used]);
			delete resampler;
		}
		check(output[0] == output[1], "the same after Reset()", 0, 0);
	}

	SincResampler resampler(raw::B_AUDIO_FLOAT, 44100, 48000);
	input[10] = NAN;
	input[20] = INFINITY;
	std::vector<float> output;
	resample(resampler, input.data(), sizeof(float), input.size(), 44100, 48000,
		882, output);
	int32 bad = 0;
	for (size_t i = 0; i < output.size(); i++) {
		if (!(fabs(output[i]) < 1))
			bad++;
	}
	check(bad == 0, "output from a source with NaN and infinity", bad, 0);

	SincResampler quiet(raw::B_AUDIO_FLOAT, 44100, 48000);
	std::vector<float> denormal(882, 1e-39f);
	output.clear();
	resample(quiet, denormal.data(), sizeof(float), denormal.size(), 44100,
		48000, 882, output);
	bad = 0;
	for (size_t i = 0; i < output.size(); i++) {
		if (output[i] != 0)
			bad++;
	}
	check(bad == 0, "output from denormal numbers", bad, 0);
}


static void
print_cost()
{
	static const double kRates[][2] = { { 44100, 48000 }, { 48000, 44100 },
		{ 96000, 48000 }, { 44100, 192000 } };
	std::vector<int16> input(882);
	make_sine(input, 1000, 44100, 16000, 0);
	for (size_t i = 0; i < B_COUNT_OF(kRates); i++) {
		for (int32 sinc = 0; sinc < 2; sinc++) {
			Resampler* resampler = sinc != 0
				? (Resampler*)new SincResampler(raw::B_AUDIO_SHORT, kRates[i][0],
					kRates[i][1])
				: (Resampler*)new Interpolate(raw::B_AUDIO_SHORT,
					raw::B_AUDIO_FLOAT);
			std::vector<float> output;
			output.reserve(16384);
			const int32 rounds = 2000;
			bigtime_t start = system_time();
			for (int32 j = 0; j < rounds; j++) {
				output.clear();
				resample(*resampler, input.data(), sizeof(int16), 882,
					kRates[i][0], kRates[i][1], 882, output);
			}
			double seconds = rounds * 882 / kRates[i][0];
			printf("  %g -> %g Hz, %s: %.3f ms for a second of stereo\n",
				kRates[i][0], kRates[i][1], sinc != 0 ? "sinc  " : "linear",
				2 * (system_time() - start) / 1000.0 / seconds);
			delete resampler;
		}
	}
	bigtime_t start = system_time();
	SincResampler first(raw::B_AUDIO_FLOAT, 44100, 48000);
	bigtime_t second = system_time();
	SincResampler worst(raw::B_AUDIO_FLOAT, 192000, 44056);
	printf("  making the filter: 44.1 -> 48 kHz %g ms, 192 -> 44.056 kHz %g ms\n",
		(second - start) / 1000.0, (system_time() - second) / 1000.0);
	printf("  delay at 44.1 kHz: %.2f ms\n", first.Delay() / 44.1);
}


int
main()
{
	test_quality();
	test_aliases();
	test_format<int16>(raw::B_AUDIO_SHORT, 16383.5, 0, -80, "16 bit");
	test_format<int32>(raw::B_AUDIO_INT, 1073741823.0, 0, -85, "32 bit");
	test_format<int8>(raw::B_AUDIO_CHAR, 63.5, 0, -40, "8 bit");
	test_format<uint8>(raw::B_AUDIO_UCHAR, 63.75, 128, -40, "8 bit unsigned");
	test_counts();
	test_reset();
	print_cost();

	printf("%d checks, %d failures\n", (int)sChecks, (int)sFailures);
	return sFailures == 0 ? 0 : 1;
}
