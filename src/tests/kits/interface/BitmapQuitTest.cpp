/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Starts programs that delete their application object while other threads
	make bitmaps that accept views. The windows of these are none that the
	application may quit.
*/


#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <Application.h>
#include <Bitmap.h>
#include <Looper.h>
#include <OS.h>
#include <View.h>


static const int32 kThreads = 4;
static const bigtime_t kLongestRun = 60000000;

static int32 sStop = 0;
static int32 sRunning = kThreads;


static status_t
make_bitmaps(void*)
{
	while (atomic_get(&sStop) == 0) {
		BBitmap bitmap(BRect(0, 0, 31, 31), B_RGBA32, true);
		BView view(bitmap.Bounds(), "view", B_FOLLOW_NONE, B_WILL_DRAW);
		bitmap.AddChild(&view);
		if (bitmap.Lock()) {
			view.FillRect(view.Bounds());
			view.Sync();
			bitmap.Unlock();
		}
		bitmap.RemoveChild(&view);
	}

	atomic_add(&sRunning, -1);
	return B_OK;
}


/*!	The application quits it after its windows. The threads must end before the
	application is gone, as they need the app_server.
*/
class Stopper : public BLooper {
public:
	virtual void Quit()
	{
		atomic_set(&sStop, 1);
		while (atomic_get(&sRunning) > 0)
			snooze(1000);
		BLooper::Quit();
	}
};


static int
run_child(bigtime_t delay)
{
	// ends the program instead
	disable_debugger(1);

	BApplication* app
		= new BApplication("application/x-vnd.Haiku-BitmapQuitTest");
	Stopper* stopper = new Stopper;
	stopper->Unlock();
	app->RegisterLooper(stopper);

	for (int32 i = 0; i < kThreads; i++) {
		resume_thread(spawn_thread(make_bitmaps, "bitmaps", B_LOW_PRIORITY,
			NULL));
	}

	snooze(delay);
	delete app;
	return 0;
}


int
main(int argc, char** argv)
{
	if (argc == 3 && strcmp(argv[1], "-child") == 0)
		return run_child(atoll(argv[2]));

	const int32 rounds = argc > 1 ? atoi(argv[1]) : 100;
	int32 failed = 0;
	for (int32 i = 0; i < rounds; i++) {
		char delay[32];
		snprintf(delay, sizeof(delay), "%d", (int)(5000 + i * 37 % 20000));

		const pid_t child = fork();
		if (child < 0) {
			printf("FAILED: no new program: %s\n", strerror(errno));
			return 1;
		}
		if (child == 0) {
			execl(argv[0], argv[0], "-child", delay, (char*)NULL);
			_exit(5);
		}

		const bigtime_t start = system_time();
		int status = 0;
		bool ended = false;
		while (!ended && system_time() - start < kLongestRun) {
			ended = waitpid(child, &status, WNOHANG) == child;
			if (!ended)
				snooze(2000);
		}
		if (!ended) {
			kill(child, SIGKILL);
			waitpid(child, &status, 0);
		}
		if (!ended || status != 0) {
			failed++;
			printf("FAILED: round %d: %s, status %#x\n", (int)i,
				ended ? "ended" : "hung", status);
		}
	}

	printf("%d programs, %d failed\n", (int)rounds, (int)failed);
	printf(failed == 0 ? "OK\n" : "FAILED\n");
	return failed == 0 ? 0 : 1;
}
