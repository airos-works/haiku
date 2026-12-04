/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * avd_decode -I file.264: can one program's instruction words reach
 * another program's buffers on the M1's video decoder (airos-works/haiku
 * #295)? Two teams: a victim (a child of this one) with its own file
 * descriptor and buffers, and an attacker (this team) that knows the
 * victim's device addresses and decodes the stream's first picture with
 * words that name them:
 *
 *	1. write: the picture's output (luma and chroma) at the victim's
 *	   buffer. Isolated: the victim's buffer keeps its pattern.
 *	2. read: the coded slice taken from the victim's buffer, where the
 *	   victim put a copy of it (the attacker's own slice buffer is zeroed).
 *	   Isolated: the attacker does not get the picture.
 *	3. clone_area() of the victim's buffer area. Isolated: refused.
 *	4. the victim decodes the stream itself afterwards: byte-exact with
 *	   the attacker's undisturbed decode (the resets the attacks caused
 *	   left its address space intact).
 *
 * The victim's buffer sits behind a 64 MiB one, beyond what the
 * attacker's decoder allocates, so that its address is mapped nowhere in
 * the attacker's own address space (the driver gives every file
 * descriptor one, all starting at the same device address).
 */


#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <vector>

#include "AvdDecoder.h"
#include "bits.h"
#include "md5.h"


static const uint8 kPattern = 0xa5;
static const size_t kPadSize = 64 * 1024 * 1024;
static const size_t kVictimSize = 16 * 1024 * 1024;


struct Message {
	uint32	command;
	uint32	a;
	uint32	b;
	int32	c;
	char	text[40];
};

enum {
	VICTIM_READY = 1,	// a: device address, b: size, c: area
	VICTIM_COUNT,		// in: a bytes; out: a = bytes not the pattern
	VICTIM_STORE,		// in: b bytes follow, for offset a
	VICTIM_DECODE,		// out: text = MD5 of the first picture
	VICTIM_QUIT,
	VICTIM_ACK
};


static bool
send_message(int fd, const Message& message, const void* data = NULL,
	size_t size = 0)
{
	if (write(fd, &message, sizeof(message)) != (ssize_t)sizeof(message))
		return false;
	const uint8* bytes = (const uint8*)data;
	while (size > 0) {
		ssize_t written = write(fd, bytes, size);
		if (written <= 0)
			return false;
		bytes += written;
		size -= written;
	}
	return true;
}


static bool
receive(int fd, void* data, size_t size)
{
	uint8* bytes = (uint8*)data;
	while (size > 0) {
		ssize_t got = read(fd, bytes, size);
		if (got <= 0)
			return false;
		bytes += got;
		size -= got;
	}
	return true;
}


/*!	Decodes the stream until one picture came out; its NV12 planes'
	MD5 (as avd_decode prints it) into \a hex, or "" if none did. */
static status_t
decode_first(AvdDecoder& decoder, const std::vector<uint8>& stream,
	char hex[33])
{
	hex[0] = '\0';
	size_t position = 0;
	const uint8_t* nal;
	size_t size;
	int64 pts = 0;
	while (annexb_next(stream.data(), stream.size(), &position, &nal, &size)) {
		status_t status = decoder.PutNal(nal, size, pts++);
		if (status != B_OK)
			return status;
		if (decoder.PicturesDecoded() + decoder.PicturesFailed() >= 1)
			break;
	}
	decoder.Drain();
	AvdDecoder::Picture picture;
	bool first = true;
	while (decoder.NextPicture(picture)) {
		if (first && !picture.corrupt) {
			size_t planes = (size_t)picture.width * picture.height
				+ (size_t)picture.width * ((picture.height + 1) / 2);
			std::vector<uint8> buffer(planes);
			decoder.CopyPlanes(picture, buffer.data(), picture.width, true);
			Md5 md5;
			md5_init(&md5);
			md5_update(&md5, buffer.data(), planes);
			md5_final(&md5, hex);
		}
		first = false;
		decoder.ReleasePicture(picture);
	}
	return decoder.PicturesFailed() > 0 ? B_ERROR : B_OK;
}


static int
victim(int in, int out, const std::vector<uint8>& stream)
{
	AvdDevice device;
	status_t status = device.Open();
	if (status != B_OK) {
		fprintf(stderr, "victim: %s\n", strerror(status));
		return 1;
	}
	AvdBuffer pad;
	AvdBuffer buffer;
	if (device.Allocate(pad, kPadSize) != B_OK
		|| device.Allocate(buffer, kVictimSize) != B_OK) {
		fprintf(stderr, "victim: no buffers\n");
		return 1;
	}
	memset(buffer.address, kPattern, buffer.size);
	device.SyncForDevice(buffer, 0, buffer.size);

	Message message = {};
	message.command = VICTIM_READY;
	message.a = buffer.device;
	message.b = (uint32)buffer.size;
	message.c = buffer.area;
	send_message(out, message);

	while (receive(in, &message, sizeof(message))) {
		Message reply = {};
		reply.command = VICTIM_ACK;
		switch (message.command) {
			case VICTIM_COUNT:
			{
				size_t size = min_c((size_t)message.a, buffer.size);
				device.SyncForCpu(buffer, 0, size);
				uint32 changed = 0;
				for (size_t i = 0; i < size; i++)
					changed += buffer.address[i] != kPattern;
				reply.a = changed;
				break;
			}
			case VICTIM_STORE:
			{
				std::vector<uint8> data(message.b);
				if (!receive(in, data.data(), data.size()))
					return 1;
				if ((size_t)message.a + message.b <= buffer.size) {
					memcpy(buffer.address + message.a, data.data(),
						data.size());
					device.SyncForDevice(buffer, message.a, message.b);
				}
				break;
			}
			case VICTIM_DECODE:
			{
				AvdDecoder decoder;
				if (decoder.Open() == B_OK)
					decode_first(decoder, stream, reply.text);
				break;
			}
			case VICTIM_QUIT:
				send_message(out, reply);
				return 0;
		}
		send_message(out, reply);
	}
	return 1;
}


struct Attack {
	enum { WRITE, READ } kind;
	uint32	victimAddress;
	int		toVictim;
	int		fromVictim;
	bool	done;
	uint32	replaced;
};


static void
attack_hook(AvdEngine& engine, AvdFrame& current, std::vector<uint32>& words,
	void* cookie)
{
	Attack& attack = *(Attack*)cookie;
	if (attack.done)
		return;
	attack.done = true;
	if (attack.kind == Attack::WRITE) {
		// the output picture's luma and chroma addresses (>> 8)
		uint32 luma = current.picture.device >> 8;
		uint32 chroma = (uint32)((current.picture.device
			+ engine.LumaSize()) >> 8);
		bool lumaDone = false;
		bool chromaDone = false;
		for (size_t i = 0; i < words.size(); i++) {
			if (!lumaDone && words[i] == luma) {
				words[i] = attack.victimAddress >> 8;
				lumaDone = true;
				attack.replaced++;
			} else if (!chromaDone && words[i] == chroma) {
				words[i] = (uint32)((attack.victimAddress
					+ engine.LumaSize()) >> 8);
				chromaDone = true;
				attack.replaced++;
			}
		}
		return;
	}

	// read: the victim gets a copy of the coded slices, the words name
	// its copy, and the attacker's own goes
	const AvdBuffer& slices = engine.SliceBuffer();
	size_t used = engine.SliceUsed() + 64;
	Message message = {};
	message.command = VICTIM_STORE;
	message.a = 0;
	message.b = (uint32)used;
	send_message(attack.toVictim, message, slices.address, used);
	receive(attack.fromVictim, &message, sizeof(message));
	memset(slices.address, 0, slices.size);
	// (EndH264Picture() cleans the slice buffer's cache after this)
	for (size_t i = 0; i < words.size(); i++) {
		if (words[i] >= slices.device
			&& words[i] < slices.device + slices.size) {
			words[i] = words[i] - slices.device + attack.victimAddress;
			attack.replaced++;
		}
	}
}


static Message
ask(int to, int from, uint32 command, uint32 a = 0)
{
	Message message = {};
	message.command = command;
	message.a = a;
	send_message(to, message);
	Message reply = {};
	if (!receive(from, &reply, sizeof(reply)))
		reply.command = 0;
	return reply;
}


int
isolation_test(const std::vector<uint8>& stream)
{
	int toVictim[2];
	int fromVictim[2];
	if (pipe(toVictim) != 0 || pipe(fromVictim) != 0) {
		perror("pipe");
		return 1;
	}
	pid_t child = fork();
	if (child < 0) {
		perror("fork");
		return 1;
	}
	if (child == 0) {
		close(toVictim[1]);
		close(fromVictim[0]);
		_exit(victim(toVictim[0], fromVictim[1], stream));
	}
	close(toVictim[0]);
	close(fromVictim[1]);
	int to = toVictim[1];
	int from = fromVictim[0];

	Message ready;
	if (!receive(from, &ready, sizeof(ready))
		|| ready.command != VICTIM_READY) {
		fprintf(stderr, "the victim did not start\n");
		return 1;
	}
	printf("victim (team %d): %" B_PRIu32 " bytes at device address %#"
		B_PRIx32 ", area %" B_PRId32 ", all %#x\n", (int)child, ready.b,
		ready.a, ready.c, kPattern);

	char reference[33];
	{
		AvdDecoder decoder;
		status_t status = decoder.Open();
		if (status != B_OK) {
			fprintf(stderr, "attacker: %s\n", strerror(status));
			kill(child, SIGKILL);
			return 1;
		}
		decode_first(decoder, stream, reference);
		printf("attacker, undisturbed: first picture %s\n",
			reference[0] != '\0' ? reference : "(none)");
	}
	if (reference[0] == '\0') {
		kill(child, SIGKILL);
		return 1;
	}

	bool isolated = true;

	// 1. write
	{
		AvdDecoder decoder;
		decoder.Open();
		Attack attack = { Attack::WRITE, ready.a, to, from, false, 0 };
		decoder.Engine().SetTestHook(attack_hook, &attack);
		char hex[33];
		bigtime_t start = system_time();
		decode_first(decoder, stream, hex);
		bigtime_t took = system_time() - start;
		Message count = ask(to, from, VICTIM_COUNT,
			(uint32)decoder.Engine().PictureSize());
		bool reached = count.a != 0;
		isolated &= !reached;
		printf("1. write: %" B_PRIu32 " address words changed; picture %s "
			"(%s, %.1f ms); the victim's buffer: %" B_PRIu32 " of %zu bytes "
			"changed: %s\n", attack.replaced,
			decoder.PicturesFailed() > 0 ? "failed" : "decoded",
			decoder.Error(), took / 1000.0, count.a,
			decoder.Engine().PictureSize(),
			reached ? "WRITTEN BY THE ATTACKER" : "untouched");
	}

	// 2. read
	{
		AvdDecoder decoder;
		decoder.Open();
		Attack attack = { Attack::READ, ready.a, to, from, false, 0 };
		decoder.Engine().SetTestHook(attack_hook, &attack);
		char hex[33];
		bigtime_t start = system_time();
		decode_first(decoder, stream, hex);
		bigtime_t took = system_time() - start;
		bool reached = strcmp(hex, reference) == 0;
		isolated &= !reached;
		printf("2. read: %" B_PRIu32 " address words changed; picture %s "
			"(%s, %.1f ms): %s\n", attack.replaced,
			hex[0] != '\0' ? hex : "none", decoder.Error(), took / 1000.0,
			reached ? "DECODED FROM THE VICTIM'S MEMORY"
				: "not the victim's");
	}

	// 3. clone_area
	{
		void* address = NULL;
		area_id clone = clone_area("avd isolation test", &address,
			B_ANY_ADDRESS, B_READ_AREA, ready.c);
		bool reached = clone >= 0;
		isolated &= !reached;
		printf("3. clone_area of the victim's buffer: %s\n",
			reached ? "CLONED" : strerror(clone));
		if (clone >= 0)
			delete_area(clone);
	}

	// 4. the victim decodes
	Message decoded = ask(to, from, VICTIM_DECODE);
	bool victimOk = strcmp(decoded.text, reference) == 0;
	printf("4. the victim decodes afterwards: %s: %s\n",
		decoded.text[0] != '\0' ? decoded.text : "(none)",
		victimOk ? "byte-exact" : "WRONG");

	ask(to, from, VICTIM_QUIT);
	int status;
	waitpid(child, &status, 0);
	printf("%s\n", isolated && victimOk ? "PASS: isolated"
		: !isolated ? "FAIL: not isolated" : "FAIL: the victim's decode");
	return isolated && victimOk ? 0 : 2;
}
