/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	mixer_stall_test [rounds]: plays a sound that tells its own time, records
	what the system mixer makes of it from its monitor output, and holds up the
	mixer's thread for 0.7 s a few times. A recorded piece may be silent, but it
	must not have the sound of another time. Needs a connected sound card whose
	volume is not turned down.
*/


#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>
#include <vector>

#include <Application.h>
#include <MediaRecorder.h>
#include <MediaRoster.h>
#include <OS.h>
#include <SoundPlayer.h>


// The sound is a stair: another level every 10 ms, all over again after 0.9 s.
static const int32 kLevels = 90;
static const double kLevelSeconds = 0.01;
static const double kPeriod = kLevels * kLevelSeconds;
static const float kLowest = 0.05;
static const float kStep = 0.01;

static const char* kMixThreadName = "Yeah baby, very shagadelic";


struct Piece {
	bigtime_t	time;
	float		value;
};

static std::vector<Piece> sPieces;
static int64 sFramesPlayed;
static bool sWrongFormat;


static void
play_stair(void* cookie, void* data, size_t size,
	const media_raw_audio_format& format)
{
	float* samples = (float*)data;
	const size_t frames = size / sizeof(float) / format.channel_count;
	for (size_t i = 0; i < frames; i++) {
		const int64 level = (int64)(sFramesPlayed++
			/ (format.frame_rate * kLevelSeconds));
		for (uint32 c = 0; c < format.channel_count; c++)
			*samples++ = kLowest + kStep * (level % kLevels);
	}
}


static void
record(void* cookie, bigtime_t timestamp, void* data, size_t size,
	const media_format& format)
{
	const media_multi_audio_format& audio = format.u.raw_audio;
	if (audio.format != media_raw_audio_format::B_AUDIO_FLOAT
		|| audio.channel_count == 0) {
		sWrongFormat = true;
		return;
	}

	// one sample for each ms is enough
	const float* samples = (const float*)data;
	const size_t frames = size / sizeof(float) / audio.channel_count;
	const size_t step = std::max((size_t)(audio.frame_rate / 1000), (size_t)1);
	for (size_t i = 0; i < frames && sPieces.size() < sPieces.capacity();
			i += step) {
		Piece piece;
		piece.time = timestamp + (bigtime_t)(i * 1000000.0 / audio.frame_rate);
		piece.value = samples[i * audio.channel_count];
		sPieces.push_back(piece);
	}
}


static thread_id
find_mix_thread()
{
	team_info team;
	int32 teamCookie = 0;
	while (get_next_team_info(&teamCookie, &team) == B_OK) {
		thread_info thread;
		int32 threadCookie = 0;
		while (get_next_thread_info(team.team, &threadCookie, &thread)
				== B_OK) {
			if (strcmp(thread.name, kMixThreadName) == 0)
				return thread.thread;
		}
	}
	return B_ENTRY_NOT_FOUND;
}


static double
wrap(double seconds)
{
	seconds = fmod(seconds, kPeriod);
	if (seconds > kPeriod / 2)
		seconds -= kPeriod;
	else if (seconds < -kPeriod / 2)
		seconds += kPeriod;
	return seconds;
}


/*!	When the sound began, by what is recorded in this piece. */
static double
start_of(const Piece& piece, float gain)
{
	const double level = (piece.value / gain - kLowest) / kStep;
	return piece.time / 1000000.0 - (level + 0.5) * kLevelSeconds;
}


static status_t
watchdog(void* rounds)
{
	// each takes 3 seconds
	snooze(100000000 + (addr_t)rounds * 5000000);
	printf("FAILED: timed out\n");
	fflush(stdout);
	const thread_id thread = find_mix_thread();
	if (thread >= 0)
		resume_thread(thread);
	_exit(1);
	return B_OK;
}


int
main(int argc, char** argv)
{
	disable_debugger(1);
	const int32 rounds = argc > 1 ? max_c(1, atoi(argv[1])) : 5;
	resume_thread(spawn_thread(watchdog, "watchdog", B_NORMAL_PRIORITY,
		(void*)(addr_t)rounds));

	BApplication app("application/x-vnd.Haiku-mixer-stall-test");
	BMediaRoster* roster = BMediaRoster::Roster();
	media_node mixer;
	if (roster == NULL || roster->GetAudioMixer(&mixer) != B_OK) {
		printf("SKIPPED: no audio mixer\n");
		return 0;
	}

	media_output outputs[4];
	media_output monitor;
	int32 count = 0;
	roster->GetAllOutputsFor(mixer, outputs, 4, &count);
	for (int32 i = 0; i < count; i++) {
		if (strcmp(outputs[i].name, "Mixer Monitor") == 0)
			monitor = outputs[i];
	}

	sPieces.reserve(100000);
	BMediaRecorder recorder("mixer stall test", B_MEDIA_RAW_AUDIO);
	media_format format;
	format.type = B_MEDIA_RAW_AUDIO;
	format.u.raw_audio = media_raw_audio_format::wildcard;
	recorder.SetAcceptedFormat(format);
	recorder.SetHooks(record, NULL, NULL);
	status_t status = recorder.Connect(mixer, &monitor, &format);
	if (status != B_OK) {
		printf("FAILED: recorder: %s\n", strerror(status));
		return 1;
	}

	media_raw_audio_format playFormat = media_raw_audio_format::wildcard;
	playFormat.format = media_raw_audio_format::B_AUDIO_FLOAT;
	playFormat.channel_count = 2;
	playFormat.frame_rate = 48000;
	playFormat.byte_order = B_MEDIA_HOST_ENDIAN;
	BSoundPlayer player(&playFormat, "mixer stall test", play_stair);
	status = player.InitCheck();
	if (status != B_OK) {
		printf("FAILED: BSoundPlayer: %s\n", strerror(status));
		return 1;
	}

	recorder.Start();
	player.Start();
	player.SetHasData(true);
	snooze(2000000);

	// it only runs when it has something to do
	const thread_id mixThread = find_mix_thread();
	if (mixThread < 0) {
		printf("SKIPPED: the mixer does not run\n");
		return 0;
	}

	for (int32 i = 0; i < rounds; i++) {
		suspend_thread(mixThread);
		snooze(700000);
		resume_thread(mixThread);
		snooze(2300000);
	}

	// first: what the mixer plays when no more sound comes is not tested here
	recorder.Stop();
	recorder.Disconnect();
	player.Stop();

	if (sWrongFormat) {
		printf("FAILED: not recorded as float\n");
		return 1;
	}

	// The volume
	float highest = 0;
	for (size_t i = 0; i < sPieces.size(); i++)
		highest = std::max(highest, sPieces[i].value);
	const float gain = highest / (kLowest + kStep * (kLevels - 1));
	if (gain < 0.001) {
		printf("FAILED: only silence was recorded (%zu ms)\n", sPieces.size());
		return 1;
	}

	// When the sound began, from the majority. All of it, as a player whose
	// buffers came late keeps its time.
	std::vector<double> starts;
	const double first = start_of(sPieces[0], gain);
	for (size_t i = 0; i < sPieces.size(); i++) {
		if (sPieces[i].value > kLowest * gain / 2)
			starts.push_back(wrap(start_of(sPieces[i], gain) - first));
	}
	std::sort(starts.begin(), starts.end());
	const double start = first + starts[starts.size() / 2];

	int32 silent = 0;
	int32 wrong = 0;
	int32 backwards = 0;
	for (size_t i = 0; i < sPieces.size(); i++) {
		if (i > 0 && sPieces[i].time <= sPieces[i - 1].time)
			backwards++;
		if (sPieces[i].value <= kLowest * gain / 2) {
			silent++;
			continue;
		}
		const double off = wrap(start_of(sPieces[i], gain) - start);
		if (fabs(off) > 2.5 * kLevelSeconds) {
			if (wrong++ % 20 == 0) {
				printf("at %.3f s: sound that is %.0f ms off\n",
					(sPieces[i].time - sPieces[0].time) / 1000000.0,
					off * -1000);
			}
		}
	}

	printf("%zu ms recorded, gain %.2f, %d stalls: %d ms silent, %d ms with "
		"the sound of another time, %d times backwards\n", sPieces.size(),
		gain, (int)rounds, (int)silent, (int)wrong, (int)backwards);
	const bool ok = wrong == 0 && backwards == 0
		&& (int32)sPieces.size() > rounds * 2000;
	printf(ok ? "OK\n" : "FAILED\n");
	return ok ? 0 : 1;
}
