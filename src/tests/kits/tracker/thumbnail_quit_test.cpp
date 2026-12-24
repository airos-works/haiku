/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	thumbnail_quit_test <folder> [rounds]

	Starts itself again and again as a program that asks libtracker for the
	thumbnails of some pictures and quits a moment later: by deleting its
	application object, by exit(), or after StopThumbnails() as Tracker does.
	No such program may crash, or need long to quit. Some of the pictures are
	so large that decoding one takes seconds. Needs an app_server, and a folder
	on a volume with attributes.
*/


#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <Application.h>
#include <Bitmap.h>
#include <BitmapStream.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <Node.h>
#include <NodeInfo.h>
#include <OS.h>
#include <Path.h>
#include <String.h>
#include <TranslatorFormats.h>
#include <TranslatorRoster.h>

#include "Attributes.h"
#include "IconCache.h"
#include "Model.h"
#include "Thumbnails.h"


static const bigtime_t kLongestQuit = 7000000;
	// Decoders are waited for 1 s, the rest is for slow machines. When a worker
	// hangs with something that has to be waited for, it takes 10 s.
static const bigtime_t kLongestRun = 120000000;
	// with starting the program

static const char* const kModes[] = { "delete", "exit", "tracker" };


static void
crash_handler(int signal)
{
	printf("  crashed with signal %d\n", signal);
	fflush(stdout);
	_exit(3);
}


static bool
write_picture(const char* folder, const char* name, uint32 type,
	const char* mimeType, int32 width, int32 height)
{
	BPath path(folder, name);
	BEntry entry(path.Path());
	if (entry.Exists())
		return true;

	BBitmap* bitmap = new BBitmap(BRect(0, 0, width - 1, height - 1),
		B_RGB32);
	uint32 random = 1;
	for (int32 y = 0; y < height; y++) {
		uint32* row = (uint32*)((uint8*)bitmap->Bits()
			+ y * bitmap->BytesPerRow());
		for (int32 x = 0; x < width; x++) {
			random = random * 1103515245 + 12345;
			row[x] = 0xff000000 | (x * 255 / width) << 16
				| (y * 255 / height) << 8 | ((random >> 16) & 0x1f);
		}
	}
	BBitmapStream stream(bitmap);
	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	status_t status = BTranslatorRoster::Default()->Translate(&stream, NULL,
		NULL, &file, type);
	if (status != B_OK) {
		printf("no %s: %s\n", name, strerror(status));
		entry.Remove();
		return false;
	}
	BNodeInfo(&file).SetType(mimeType);
	return true;
}


static status_t
ask_for_thumbnails(void* data)
{
	BBitmap* icon = new BBitmap(BRect(0, 0, 63, 63), B_RGBA32);
	BDirectory dir((const char*)data);
	entry_ref ref;
	int32 asked = 0;
	while (dir.GetNextRef(&ref) == B_OK) {
		Model model(&ref, false, true);
		if (model.InitCheck() == B_OK
			&& GetThumbnailFromAttr(&model, icon, BSize(63, 63)) == B_BUSY) {
			asked++;
		}
	}
	delete icon;
	return asked;
}


/*!	The program that quits. It writes to \a timePipe when that began. */
static int
run_child(const char* folder, const char* mode, bigtime_t delay, int timePipe)
{
	disable_debugger(1);
	signal(SIGSEGV, crash_handler);
	signal(SIGBUS, crash_handler);
	signal(SIGABRT, crash_handler);
	signal(SIGILL, crash_handler);

	BApplication* app
		= new BApplication("application/x-vnd.airos-thumbnail-quit-test");
	IconCache::sIconCache = new IconCache();

	// as a window does, from another thread than the one that quits
	status_t asked = 0;
	wait_for_thread(spawn_thread(ask_for_thumbnails, "window",
		B_NORMAL_PRIORITY, (void*)folder), &asked);
	if (asked == 0) {
		printf("  no thumbnail was asked for\n");
		fflush(stdout);
		_exit(4);
	}

	snooze(delay);

	const bigtime_t start = system_time();
	write(timePipe, &start, sizeof(start));

	if (strcmp(mode, "exit") == 0)
		exit(0);
	if (strcmp(mode, "tracker") == 0) {
		// looked up, so that the test also runs where it does not exist
		void (*stopThumbnails)() = (void (*)())dlsym(RTLD_DEFAULT,
			"_ZN8BPrivate14StopThumbnailsEv");
		if (stopThumbnails != NULL)
			stopThumbnails();
		delete IconCache::sIconCache;
	}
	delete app;
	return 0;
}


/*!	Makes the thumbnails wanted again. */
static void
remove_thumbnails(const char* folder)
{
	BDirectory dir(folder);
	entry_ref ref;
	while (dir.GetNextRef(&ref) == B_OK) {
		BNode node(&ref);
		node.RemoveAttr(kAttrThumbnail);
		node.RemoveAttr(kAttrThumbnailCreationTime);
	}
}


int
main(int argc, char** argv)
{
	if (argc == 6 && strcmp(argv[1], "-child") == 0) {
		return run_child(argv[2], argv[3], atoll(argv[4]), atoi(argv[5]));
	}
	if (argc < 2) {
		fprintf(stderr, "usage: %s <folder> [rounds]\n", argv[0]);
		return 2;
	}
	const char* folder = argv[1];
	const int32 rounds = argc > 2 ? atoi(argv[2]) : 60;

	{
		BApplication app("application/x-vnd.airos-thumbnail-quit-test-main");
		create_directory(folder, 0755);
		for (int32 i = 0; i < 80; i++) {
			// most of the time goes into finding out what they are
			BString name;
			name.SetToFormat("tiny%d.png", (int)i);
			write_picture(folder, name, B_PNG_FORMAT, "image/png", 200, 150);
		}
		for (int32 i = 0; i < 12; i++) {
			BString name;
			name.SetToFormat("small%d.png", (int)i);
			write_picture(folder, name, B_PNG_FORMAT, "image/png", 800, 600);
			name.SetToFormat("photo%d.jpg", (int)i);
			write_picture(folder, name, B_JPEG_FORMAT, "image/jpeg", 4000,
				3000);
		}
		write_picture(folder, "large.png", B_PNG_FORMAT, "image/png", 9000,
			7000);
		write_picture(folder, "large.webp", B_WEBP_FORMAT, "image/webp", 9000,
			7000);
	}

	int32 failed = 0;
	bigtime_t longest = 0;
	uint32 random = 7;
	for (int32 i = 0; i < rounds; i++) {
		remove_thumbnails(folder);

		random = random * 1103515245 + 12345;
		const bigtime_t delay = (random >> 8) % (i % 4 == 0 ? 5000 : 400000);
		const char* mode = kModes[i % B_COUNT_OF(kModes)];
		BString delayString;
		delayString << delay;

		int timePipe[2];
		if (pipe(timePipe) != 0) {
			printf("FAILED: no pipe: %s\n", strerror(errno));
			return 1;
		}
		fcntl(timePipe[0], F_SETFL, O_NONBLOCK);
		BString pipeString;
		pipeString << timePipe[1];

		const bigtime_t start = system_time();
		const pid_t child = fork();
		if (child == 0) {
			execl(argv[0], argv[0], "-child", folder, mode,
				delayString.String(), pipeString.String(), (char*)NULL);
			_exit(5);
		}
		close(timePipe[1]);

		int status = 0;
		bool ended = false;
		while (!ended && system_time() - start < kLongestRun) {
			ended = waitpid(child, &status, WNOHANG) == child;
			if (!ended)
				snooze(5000);
		}
		const bigtime_t end = system_time();
		if (!ended) {
			kill(child, SIGKILL);
			waitpid(child, &status, 0);
		}
		bigtime_t quitStart = start;
		read(timePipe[0], &quitStart, sizeof(quitStart));
			// it stays at the start of the program if that did not come so far
		close(timePipe[0]);
		const bigtime_t needed = end - quitStart;
		if (needed > longest)
			longest = needed;

		if (!ended || !WIFEXITED(status) || WEXITSTATUS(status) != 0
			|| needed > kLongestQuit) {
			failed++;
			printf("FAILED: %s after %d ms: %s, status %#x, needed %d ms to "
				"quit\n", mode, (int)(delay / 1000),
				ended ? "ended" : "did not end", status,
				(int)(needed / 1000));
		}
	}

	printf("%d programs, %d failed, the slowest needed %d ms to quit\n",
		(int)rounds, (int)failed, (int)(longest / 1000));
	printf(failed == 0 ? "OK\n" : "FAILED\n");
	return failed == 0 ? 0 : 1;
}
