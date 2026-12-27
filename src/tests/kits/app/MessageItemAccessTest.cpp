/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	BMessage remembers where it found the last item of a field, so that a loop
	over all items does not walk them from the first one each time. This checks
	that all items are found where they should be while the message is changed at
	random, in copies and flattened messages too, and when several threads
	read the same message. Then it measures such a loop.

	Exit status 0 when all items were right, 1 otherwise.
*/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <vector>

#include <Message.h>
#include <OS.h>
#include <String.h>


static const int32 kFieldCount = 5;
static const char* const kFields[kFieldCount] = {
	"a", "names", "ref", "some longer name", "z"
};

typedef std::vector<BString> Items;

static int32 sChecks;
static int32 sFailures;


static status_t
watchdog(void*)
{
	snooze(120000000);
	printf("FAIL: still running after two minutes\n");
	fflush(stdout);
	_exit(1);
	return B_OK;
}


static void
check(bool condition, const char* what)
{
	atomic_add(&sChecks, 1);
	if (!condition && atomic_add(&sFailures, 1) < 10)
		printf("FAIL: %s\n", what);
}


static BString
random_string()
{
	BString string;
	int32 length = rand() % 3 == 0 ? rand() % 100 : rand() % 12;
	string.Append((char)('a' + rand() % 26), length);
	return string;
}


static void
check_item(const BMessage& message, const Items& items, int32 field,
	int32 index)
{
	const char* string = NULL;
	status_t status = message.FindString(kFields[field], index, &string);
	if (index >= (int32)items.size())
		check(status != B_OK, "found an item that does not exist");
	else
		check(status == B_OK && items[index] == string, "wrong item");
}


static void
check_all(const BMessage& message, const Items* items, bool backwards)
{
	for (int32 field = 0; field < kFieldCount; field++) {
		type_code type;
		int32 count = 0;
		message.GetInfo(kFields[field], &type, &count);
		check(count == (int32)items[field].size(), "wrong number of items");
		for (int32 i = 0; i <= count; i++) {
			check_item(message, items[field], field,
				backwards ? count - i : i);
		}
	}
}


static void
check_first_item_changes()
{
	BMessage message;
	message.AddString("key", "a");
	message.AddString("key", "second");
	message.AddString("key", "third");

	// Prime the hint with a later item, then change the size of item zero.
	const char* value;
	check(message.FindString("key", 2, &value) == B_OK
		&& strcmp(value, "third") == 0, "prime last item");
	check(message.FindString("key", 0, &value) == B_OK
		&& strcmp(value, "a") == 0, "read first item");
	check(message.ReplaceString("key", 0, "a longer string") == B_OK,
		"replace first item");
	check(message.FindString("key", 1, &value) == B_OK
		&& strcmp(value, "second") == 0, "after replacing first item");
	check(message.RemoveData("key", 0) == B_OK, "remove first item");
	check(message.FindString("key", 1, &value) == B_OK
		&& strcmp(value, "third") == 0, "after removing first item");
}


static void
check_random_changes()
{
	for (int32 round = 0; round < 60; round++) {
		BMessage message('test');
		Items items[kFieldCount];
		message.AddInt32("number", 42);

		for (int32 step = 0; step < 400; step++) {
			const int32 field = rand() % kFieldCount;
			const char* name = kFields[field];
			Items& list = items[field];
			const int32 count = list.size();
			const int32 index = count > 0 ? rand() % count : 0;

			switch (rand() % 12) {
				case 0: case 1: case 2: case 3:
				{
					BString string = random_string();
					message.AddString(name, string);
					list.push_back(string);
					break;
				}
				case 4: case 5:
					if (count == 0)
						break;
					message.RemoveData(name, index);
					list.erase(list.begin() + index);
					break;
				case 6: case 7:
				{
					if (count == 0)
						break;
					BString string = random_string();
					message.ReplaceString(name, index, string);
					list[index] = string;
					break;
				}
				case 8:
					if (rand() % 10 == 0) {
						message.RemoveName(name);
						list.clear();
					}
					break;
				case 9:
				{
					BMessage copy(message);
					check_all(copy, items, false);
					message = copy;
					break;
				}
				case 10:
				{
					ssize_t size = message.FlattenedSize();
					char* buffer = new char[size];
					message.Flatten(buffer, size);
					BMessage other;
					other.AddString("a", "b");
					other.FindString("a");
					other.Unflatten(buffer);
					check_all(other, items, true);
					message.Unflatten(buffer);
					delete[] buffer;
					break;
				}
				case 11:
					if (rand() % 100 == 0) {
						message.MakeEmpty();
						for (int32 i = 0; i < kFieldCount; i++)
							items[i].clear();
					}
					break;
			}

			for (int32 i = 0; i < 6; i++) {
				const int32 other = rand() % kFieldCount;
				check_item(message, items[other], other,
					rand() % (items[other].size() + 1));
			}
			if (step % 16 == 0)
				check_all(message, items, rand() % 2 == 0);
		}
	}
}


struct Shared {
	BMessage	message;
	Items		items[kFieldCount];
};


static status_t
reader(void* cookie)
{
	Shared* shared = (Shared*)cookie;
	unsigned int seed = find_thread(NULL);
	for (int32 i = 0; i < 300; i++) {
		check_all(shared->message, shared->items, i % 2 == 0);
		for (int32 k = 0; k < 200; k++) {
			const int32 field = rand_r(&seed) % kFieldCount;
			check_item(shared->message, shared->items[field], field,
				rand_r(&seed) % 60);
		}
	}
	return B_OK;
}


static void
check_threads()
{
	Shared shared;
	for (int32 field = 0; field < kFieldCount; field++) {
		for (int32 i = 0; i < 50; i++) {
			BString string = random_string();
			shared.items[field].push_back(string);
			shared.message.AddString(kFields[field], string);
		}
	}

	thread_id threads[4];
	for (int32 i = 0; i < 4; i++) {
		threads[i] = spawn_thread(&reader, "reader", B_NORMAL_PRIORITY,
			&shared);
		resume_thread(threads[i]);
	}
	for (int32 i = 0; i < 4; i++)
		wait_for_thread(threads[i], NULL);
}


static void
measure()
{
	for (int32 count = 1000; count <= 64000; count *= 4) {
		BMessage message;
		for (int32 i = 0; i < count; i++)
			message.AddString("name", "a file name of usual length.txt");

		const int32 reads = count > 4000 ? 4000 : count;
		bigtime_t start = system_time();
		const char* string;
		for (int32 i = count - reads; i < count; i++)
			message.FindString("name", i, &string);
		printf("%6" B_PRId32 " strings, reading the last %" B_PRId32
			" in order: %8.3f us each\n", count, reads,
			(system_time() - start) / (double)reads);
	}
}


int
main()
{
	disable_debugger(1);
	resume_thread(spawn_thread(&watchdog, "watchdog", B_NORMAL_PRIORITY,
		NULL));
	srand(20);

	check_first_item_changes();
	check_random_changes();
	check_threads();
	printf("%" B_PRId32 " checks, %" B_PRId32 " failures\n", sChecks,
		sFailures);
	measure();
	printf("%s\n", sFailures == 0 ? "PASS" : "FAIL");
	return sFailures == 0 ? 0 : 1;
}
