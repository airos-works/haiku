/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	Whether the node monitor reports what is watched, and nothing else.

	The kernel tells from a few counters whether anybody may be interested in a
	change. This watches a node, a directory, and a volume, each alone, lets
	every kind of event happen to them, and checks which ones are reported;
	when nothing is watched any more, nothing must be.

	Usage: node_monitor_events_test [directory]
*/


#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <Application.h>
#include <Looper.h>
#include <MessageQueue.h>
#include <NodeMonitor.h>
#include <fs_attr.h>


static const bigtime_t kDeadline = 10 * 1000 * 1000;

static char sBase[B_PATH_NAME_LENGTH];
static int32 sCounts[16];
static int32 sSentinels = 0;
static int sErrors = 0;


class Watcher : public BLooper {
public:
	Watcher()
		:
		BLooper("watcher"),
		fSentinel(-1)
	{
	}

	void SetSentinel(ino_t node) { fSentinel = node; }

protected:
	virtual void MessageReceived(BMessage* message)
	{
		if (message->what != B_NODE_MONITOR) {
			BLooper::MessageReceived(message);
			return;
		}
		int32 opcode = 0;
		int64 node = -1;
		message->FindInt32("opcode", &opcode);
		message->FindInt64("node", &node);
		if (node == fSentinel)
			atomic_add(&sSentinels, 1);
		else if (opcode > 0 && opcode < 16)
			atomic_add(&sCounts[opcode], 1);
	}

private:
	ino_t	fSentinel;
};


static const char*
path_of(const char* name)
{
	static char paths[4][B_PATH_NAME_LENGTH];
	static int next = 0;
	char* path = paths[next++ % 4];
	snprintf(path, B_PATH_NAME_LENGTH, "%s/%s", sBase, name);
	return path;
}


static node_ref
ref_of(const char* path)
{
	struct stat st;
	node_ref ref;
	if (stat(path, &st) != 0) {
		perror(path);
		exit(1);
	}
	ref.device = st.st_dev;
	ref.node = st.st_ino;
	return ref;
}


/*!	Lets one of everything happen, and waits until its messages are there: the
	last event is one of the sentinel, which is always watched.
*/
static void
do_everything()
{
	memset(sCounts, 0, sizeof(sCounts));

	int fd = open(path_of("dir/file"), O_RDWR);
	fchmod(fd, 0600);
	fs_write_attr(fd, "test", B_INT32_TYPE, 0, &fd, sizeof(fd));
	close(fd);
	rename(path_of("dir/file"), path_of("dir/renamed"));
	rename(path_of("dir/renamed"), path_of("other/file"));
	rename(path_of("other/file"), path_of("dir/file"));
	close(open(path_of("dir/new"), O_CREAT | O_RDWR, 0644));
	unlink(path_of("dir/new"));

	const int32 sentinels = atomic_get(&sSentinels);
	static int mode = 0;
	chmod(path_of("sentinel"), 0600 + (++mode & 1) * 4);
	const bigtime_t end = system_time() + kDeadline;
	while (atomic_get(&sSentinels) == sentinels) {
		if (system_time() > end) {
			fprintf(stderr, "error: no message for the watched file\n");
			sErrors++;
			return;
		}
		snooze(1000);
	}
}


static void
expect(const char* what, int created, int removed, int moved, int stat,
	int attribute)
{
	const int expected[] = { created, removed, moved, stat, attribute };
	static const int kOpcodes[] = { B_ENTRY_CREATED, B_ENTRY_REMOVED,
		B_ENTRY_MOVED, B_STAT_CHANGED, B_ATTR_CHANGED };
	static const char* const kNames[] = { "created", "removed", "moved",
		"stat", "attribute" };

	bool ok = true;
	printf("%-22s", what);
	for (int i = 0; i < 5; i++) {
		const int count = sCounts[kOpcodes[i]];
		printf(" %s %d", kNames[i], count);
		// -1: at least one, the file system may report more
		if (expected[i] < 0 ? count < 1 : count != expected[i]) {
			printf(" (WRONG, expected %s%d)", expected[i] < 0
				? "at least " : "", abs(expected[i]));
			ok = false;
		}
	}
	printf("\n");
	if (!ok)
		sErrors++;
}


int
main(int argc, char** argv)
{
	BApplication application("application/x-vnd.Haiku-NodeMonitorEventsTest");

	snprintf(sBase, sizeof(sBase), "%s/node_monitor_events_test.%d",
		argc > 1 ? argv[1] : ".", (int)getpid());
	if (mkdir(sBase, 0755) != 0) {
		perror(sBase);
		return 1;
	}
	mkdir(path_of("dir"), 0755);
	mkdir(path_of("other"), 0755);
	close(open(path_of("dir/file"), O_CREAT | O_RDWR, 0644));
	close(open(path_of("sentinel"), O_CREAT | O_RDWR, 0644));

	Watcher* watcher = new Watcher;
	const node_ref sentinel = ref_of(path_of("sentinel"));
	const node_ref file = ref_of(path_of("dir/file"));
	const node_ref directory = ref_of(path_of("dir"));
	watcher->SetSentinel(sentinel.node);
	watcher->Run();
	watch_node(&sentinel, B_WATCH_STAT, watcher);

	do_everything();
	expect("nothing watched:", 0, 0, 0, 0, 0);

	watch_node(&file, B_WATCH_STAT, watcher);
	do_everything();
	expect("stat of the file:", 0, 0, 0, -1, 0);
	watch_node(&file, B_STOP_WATCHING, watcher);

	watch_node(&file, B_WATCH_ATTR | B_WATCH_NAME, watcher);
	do_everything();
	expect("its name, attributes:", 0, 0, 3, 0, -1);
	watch_node(&file, B_STOP_WATCHING, watcher);

	watch_node(&directory, B_WATCH_DIRECTORY, watcher);
	do_everything();
	expect("the directory:", 1, 1, 3, 0, 0);
	watch_node(&directory, B_STOP_WATCHING, watcher);

	watch_volume(file.device, B_WATCH_NAME | B_WATCH_STAT | B_WATCH_ATTR,
		watcher);
	do_everything();
	// (others may be busy on the volume)
	expect("the volume:", -1, -1, -1, -1, -1);
	stop_watching(watcher);
	watch_node(&sentinel, B_WATCH_STAT, watcher);

	do_everything();
	expect("nothing any more:", 0, 0, 0, 0, 0);

	stop_watching(watcher);
	watcher->Lock();
	watcher->Quit();

	char command[B_PATH_NAME_LENGTH + 16];
	snprintf(command, sizeof(command), "rm -rf '%s'", sBase);
	system(command);

	printf("%s\n", sErrors == 0 ? "PASSED" : "FAILED");
	return sErrors == 0 ? 0 : 1;
}
