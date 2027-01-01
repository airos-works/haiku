/*
 * Distributed under the terms of the MIT License.
 */


/*! Run with the media server and an audio mixer. Play only silence.
	Check the negotiated sizes. Callback counts are for measurement,
	since actual timing depends on the device and host load.
*/


#include <stdio.h>
#include <string.h>

#include <Application.h>
#include <SoundPlayer.h>


static void
fill_buffer(void* cookie, void* buffer, size_t size,
	const media_raw_audio_format& format)
{
	memset(buffer, 0, size);
	atomic_add((int32*)cookie, 1);
}


static bool
check(BSoundPlayer& player, int32& callbacks, const char* label, size_t expected)
{
	if (player.InitCheck() != B_OK) {
		fprintf(stderr, "%s could not connect: %s\n", label,
			strerror(player.InitCheck()));
		return false;
	}
	media_raw_audio_format format = player.Format();
	if (format.buffer_size != expected) {
		fprintf(stderr, "%s expected %zu bytes, got %zu\n", label, expected,
			format.buffer_size);
		return false;
	}

	player.SetHasData(true);
	if (player.Start() != B_OK)
		return false;
	snooze(2000000);
	player.Stop();
	printf("%s negotiated %zu bytes, %" B_PRId32 " callbacks in 2 s\n",
		label, format.buffer_size, atomic_get(&callbacks));
	return atomic_get(&callbacks) > 0;
}


int
main()
{
	BApplication app("application/x-vnd.Haiku-soundplayer-buffering-test");
	media_raw_audio_format format = media_raw_audio_format::wildcard;
	format.frame_rate = 48000;
	format.channel_count = 2;
	format.format = media_raw_audio_format::B_AUDIO_FLOAT;
	const size_t frameSize = 2 * sizeof(float);

	{
		int32 count = 0;
		BSoundPlayer player(&format, "Default", fill_buffer, NULL, &count);
		if (!check(player, count, "Default", 480 * frameSize))
			return 1;
	}
	{
		int32 count = 0;
		BSoundPlayer player(BSoundPlayer::B_STREAMING, &format, "Streaming",
			fill_buffer, NULL, &count);
		if (!check(player, count, "Streaming", 960 * frameSize))
			return 1;
	}
	{
		int32 count = 0;
		format.buffer_size = 512 * frameSize;
		BSoundPlayer player(BSoundPlayer::B_STREAMING, &format, "Explicit",
			fill_buffer, NULL, &count);
		if (!check(player, count, "Explicit", format.buffer_size))
			return 1;
	}
	return 0;
}
