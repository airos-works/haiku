/*
 * Distributed under the terms of the MIT License.
 */

// Standalone libbe benchmarks. See docs/airos/LIBBE-PERFORMANCE.md.
// Build on Haiku with g++ -O2 libbe_perf.cpp -o libbe_perf -lbe.

#include <DataIO.h>
#include <image.h>
#include <Looper.h>
#include <Message.h>
#include <Messenger.h>
#include <OS.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


struct Reader {
	const BMessage*	message;
	sem_id			ready;
	sem_id			start;
	int				mode;
	bigtime_t		finish;
};


static const int kIterations = 240000;
static const int kMaxReaders = 8;


static int32
read_message(void* cookie)
{
	Reader& reader = *(Reader*)cookie;
	if (release_sem(reader.ready) != B_OK || acquire_sem(reader.start) != B_OK)
		return B_ERROR;

	for (int i = 0; i < kIterations; i++) {
		int index = 0;
		if (reader.mode == 1)
			index = 7;
		else if (reader.mode == 2)
			index = i % 16;
		bool other = reader.mode == 3 && (i & 1);
		const char* value;
		if (reader.message->FindString(other ? "other" : "key", index, &value)
				!= B_OK || value[0] != (other ? 'z' : 'a' + index)) {
			return B_ERROR;
		}
	}
	reader.finish = system_time();
	return B_OK;
}


static void
measure_readers()
{
	BMessage message;
	for (int i = 0; i < 16; i++) {
		char value[] = "a string value";
		value[0] += i;
		if (message.AddString("key", value) != B_OK)
			exit(1);
	}
	if (message.AddString("other", "z") != B_OK)
		exit(1);

	const char* modes[] = { "first", "eighth", "sequential", "alternating" };
	sem_id ready = create_sem(0, "readers ready");
	sem_id start = create_sem(0, "readers start");
	if (ready < 0 || start < 0)
		exit(1);

	for (int mode = 0; mode < 4; mode++) {
		for (int count = 1; count <= kMaxReaders; count *= 2) {
			Reader readers[kMaxReaders];
			thread_id threads[kMaxReaders];
			for (int i = 0; i < count; i++) {
				readers[i] = { &message, ready, start, mode, 0 };
				threads[i] = spawn_thread(read_message, "message reader",
					B_NORMAL_PRIORITY, &readers[i]);
				if (threads[i] < 0 || resume_thread(threads[i]) != B_OK)
					exit(1);
			}

			if (acquire_sem_etc(ready, count, B_RELATIVE_TIMEOUT, 5000000)
					!= B_OK) {
				exit(1);
			}

			bigtime_t begin = system_time();
			if (release_sem_etc(start, count, 0) != B_OK)
				exit(1);
			bigtime_t end = begin;
			for (int i = 0; i < count; i++) {
				status_t status;
				if (wait_for_thread(threads[i], &status) != B_OK || status != B_OK)
					exit(1);
				if (readers[i].finish > end)
					end = readers[i].finish;
			}
			printf("READ %s %d %d %" B_PRIdBIGTIME "\n", modes[mode], count,
				count * kIterations, end - begin);
		}
	}

	delete_sem(ready);
	delete_sem(start);
}


static uint32
resident_bytes(const void* buffer)
{
	area_info info;
	if (get_area_info(area_for(const_cast<void*>(buffer)), &info) != B_OK)
		exit(1);
	return info.ram_size;
}


static void
measure_buffers()
{
	const size_t kMiB = 1024 * 1024;
	for (size_t size = 4 * kMiB; size <= 64 * kMiB; size *= 4) {
		BMallocIO buffer;
		bigtime_t start = system_time();
		if (buffer.SetSize(size) != B_OK || buffer.BufferLength() != size)
			exit(1);
		bigtime_t allocation = system_time() - start;
		const char* bytes = (const char*)buffer.Buffer();
		uint32 initial = resident_bytes(bytes);

		char data[64];
		memset(data, 0x52, sizeof(data));
		const size_t stride = size / 32;
		start = system_time();
		for (size_t i = 0; i < size; i += stride) {
			if (buffer.WriteAt(i, data, sizeof(data)) != sizeof(data))
				exit(1);
		}
		bigtime_t writes = system_time() - start;
		uint32 partial = resident_bytes(bytes);

		start = system_time();
		for (size_t i = 0; i < size; i += stride) {
			if (memcmp(bytes + i, data, sizeof(data)) != 0)
				exit(1);
			for (size_t j = sizeof(data); j < stride; j++) {
				if (bytes[i + j] != 0)
					exit(1);
			}
		}
		bigtime_t scan = system_time() - start;
		printf("SPARSE %zu %" B_PRIu32 " %" B_PRIu32 " %" B_PRIdBIGTIME
			" %" B_PRIdBIGTIME " %" B_PRIdBIGTIME "\n", size, initial,
			partial, allocation, writes, scan);
	}

	BMallocIO resized;
	if (resized.SetSize(120) != B_OK)
		exit(1);
	bigtime_t start = system_time();
	for (int i = 0; i < 100000; i++) {
		if (resized.SetSize(120 + i % 64) != B_OK)
			exit(1);
	}
	printf("RESIZE %" B_PRIdBIGTIME "\n", system_time() - start);

	static char chunk[kMiB];
	memset(chunk, 0x42, kMiB);
	for (size_t size = kMiB; size <= 64 * kMiB; size *= 8) {
		BMallocIO buffer;
		start = system_time();
		if (buffer.SetSize(size) != B_OK)
			exit(1);
		for (size_t i = 0; i < size; i += kMiB) {
			if (buffer.WriteAt(i, chunk, kMiB) != kMiB)
				exit(1);
		}
		printf("DENSE %zu %" B_PRIdBIGTIME "\n", size, system_time() - start);
		for (size_t i = 0; i < size; i += kMiB) {
			if (memcmp((const char*)buffer.Buffer() + i, chunk, kMiB) != 0)
				exit(1);
		}
	}
}


static void
measure_reuse()
{
	BMessage source(42);
	if (source.AddInt32("id", 123) != B_OK
		|| source.AddString("name", "example") != B_OK) {
		exit(1);
	}
	char flat[512];
	if (source.Flatten(flat, sizeof(flat)) != B_OK)
		exit(1);

	const char* modes[] = { "reset", "refill", "assign", "unflatten", "fresh" };
	for (int mode = 0; mode < 5; mode++) {
		BMessage target(42);
		bigtime_t start = system_time();
		for (int i = 0; i < kIterations; i++) {
			switch (mode) {
				case 0:
					if (target.MakeEmpty() != B_OK)
						exit(1);
					break;
				case 1:
					if (target.MakeEmpty() != B_OK
						|| target.AddInt32("id", 123) != B_OK
						|| target.AddString("name", "example") != B_OK) {
						exit(1);
					}
					break;
				case 2:
					target = source;
					break;
				case 3:
					if (target.Unflatten(flat) != B_OK)
						exit(1);
					break;
				case 4:
				{
					BMessage fresh;
					if (fresh.Unflatten(flat) != B_OK || fresh.what != 42)
						exit(1);
					break;
				}
			}
		}
		bigtime_t elapsed = system_time() - start;
		if (target.what != 42)
			exit(1);
		if (mode == 0 || mode == 4) {
			if (!target.IsEmpty())
				exit(1);
		} else if (target.GetInt32("id", 0) != 123
			|| strcmp(target.GetString("name", ""), "example") != 0) {
			exit(1);
		}
		printf("REUSE %s %d %" B_PRIdBIGTIME "\n", modes[mode], kIterations,
			elapsed);
	}
}


class EchoLooper : public BLooper {
public:
	EchoLooper()
		:
		BLooper("libbe performance test")
	{
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case 'none':
				break;
			case 'wipe':
				if (message->MakeEmpty() != B_OK)
					exit(1);
				break;
			case 'copy':
				*message = BMessage('test');
				break;
			case 'flat':
			{
				BMessage other('test');
				char flat[256];
				if (other.Flatten(flat, sizeof(flat)) != B_OK
					|| message->Unflatten(flat) != B_OK) {
					exit(1);
				}
				break;
			}
			case 'ping':
			{
				BMessage reply('pong');
				if (reply.AddInt32("id", message->GetInt32("id", -1)) != B_OK
					|| reply.AddString("name", message->GetString("name", "")) != B_OK
					|| message->SendReply(&reply) != B_OK) {
					exit(1);
				}
				break;
			}
			default:
				BLooper::MessageReceived(message);
		}
	}
};


static void
measure_round_trips()
{
	EchoLooper* echo = new EchoLooper();
	if (echo->Run() < B_OK)
		exit(1);
	BMessenger messenger(NULL, echo);
	BMessage reply;

	// A waiting sender must get B_NO_REPLY even when the receiver replaces
	// the message before returning to the looper.
	const uint32 codes[] = { 'none', 'wipe', 'copy', 'flat' };
	for (uint32 code : codes) {
		BMessage request(code);
		if (messenger.SendMessage(&request, &reply, 2000000, 2000000) != B_OK
			|| reply.what != B_NO_REPLY || !reply.IsReply()) {
			exit(1);
		}
	}

	BMessage request('ping');
	if (request.AddInt32("id", 0) != B_OK
		|| request.AddString("name", "example") != B_OK) {
		exit(1);
	}
	const int kRequests = 12000;
	bigtime_t start = system_time();
	for (int i = 0; i < kRequests; i++) {
		if (request.ReplaceInt32("id", i) != B_OK
			|| messenger.SendMessage(&request, &reply, 2000000, 2000000) != B_OK
			|| reply.what != 'pong' || !reply.IsReply()
			|| reply.GetInt32("id", -1) != i
			|| strcmp(reply.GetString("name", ""), "example") != 0) {
			exit(1);
		}
	}
	printf("PING %d %" B_PRIdBIGTIME "\n", kRequests, system_time() - start);

	if (!echo->Lock())
		exit(1);
	echo->Quit();
}


int
main(int argc, char** argv)
{
	image_info info;
	int32 cookie = 0;
	while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
		if (strstr(info.name, "/libbe.so") != NULL)
			printf("LIBRARY %s\n", info.name);
	}

	if (argc == 1) {
		measure_readers();
		measure_buffers();
		measure_reuse();
		measure_round_trips();
	} else if (argc == 2 && strcmp(argv[1], "reuse") == 0)
		measure_reuse();
	else if (argc == 2 && strcmp(argv[1], "ping") == 0)
		measure_round_trips();
	else {
		fprintf(stderr, "usage: %s [reuse|ping]\n", argv[0]);
		return 1;
	}

	puts("PASS");
	return 0;
}
