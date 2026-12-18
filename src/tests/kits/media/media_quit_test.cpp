/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	media_quit_test: a program that records and then quits must end
	cleanly, whatever it still holds of the Media Kit when it quits.
	Needs running media services and a sound card with an input.

	Each case runs in a child program, several times. A child records from
	the default audio input with a BMediaRecorder, waits until buffers come
	in and then quits, leaving behind:
	- clean      nothing: it stopped, disconnected and deleted the recorder
	- stopped    a recorder that was stopped but not deleted (its node and
	             the time source object it uses stay alive)
	- live       a recorder that still records
	- timesource only time source objects for the system time source and
	             the default one, no recording at all
	The child quits through BApplication (the media roster is quit by the
	application as one of its loopers), or, with "noapp", without a
	BApplication (the roster is quit when libmedia is unloaded).

	A crash that depends on memory being reused shows reliably with the
	debug heap: LD_PRELOAD=libroot_debug.so MALLOC_DEBUG=g media_quit_test

	The child catches SIGSEGV, SIGBUS and SIGILL and exits with kCrashed,
	so a crash in the roster's teardown counts as a failure instead of
	waiting in a crash alert. A child that has not ended after
	kChildDeadline hangs, and is killed.

	media_quit_test [<runs>]                 all cases, <runs> times each
	media_quit_test child <case> [noapp]     one child
*/


#include <Application.h>
#include <MediaRecorder.h>
#include <MediaRoster.h>
#include <OS.h>
#include <TimeSource.h>

#include <image.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>


extern char** environ;

static const bigtime_t kChildDeadline = 20 * 1000000LL;
static const bigtime_t kBufferDeadline = 5 * 1000000LL;

enum {
	kEnded = 0,
	kSetupFailed = 2,
	kCrashed = 3,
	kHung = 4
};

static const char* const kCases[] = {"clean", "stopped", "live",
	"timesource"};
static const int kCaseCount = sizeof(kCases) / sizeof(kCases[0]);

static int32 sRecorded;


// #pragma mark - the child


static void
crashed(int signal)
{
	thread_info info;
	char line[128];
	if (get_thread_info(find_thread(NULL), &info) != B_OK)
		strcpy(info.name, "?");
	int length = snprintf(line, sizeof(line),
		"  child: signal %d in thread \"%s\"\n", signal, info.name);
	write(STDOUT_FILENO, line, length);
	_exit(kCrashed);
}


static void
record(void* cookie, bigtime_t timestamp, void* data, size_t size,
	const media_format& format)
{
	atomic_add(&sRecorded, 1);
}


static bool
wait_for_buffers(int32 count)
{
	bigtime_t end = system_time() + kBufferDeadline;
	while (atomic_get(&sRecorded) < count) {
		if (system_time() > end)
			return false;
		snooze(20000);
	}
	return true;
}


static status_t
start_recorder(BMediaRecorder** _recorder)
{
	BMediaRecorder* recorder = new BMediaRecorder("media quit test",
		B_MEDIA_RAW_AUDIO);
	status_t status = recorder->InitCheck();
	if (status == B_OK)
		status = recorder->SetHooks(record, NULL, NULL);
	media_node input;
	if (status == B_OK)
		status = BMediaRoster::Roster()->GetAudioInput(&input);
	if (status == B_OK) {
		media_format format;
		format.type = B_MEDIA_RAW_AUDIO;
		format.u.raw_audio = media_raw_audio_format::wildcard;
		recorder->SetAcceptedFormat(format);
		status = recorder->Connect(input, NULL, &format);
	}
	if (status == B_OK)
		status = recorder->Start();
	if (status == B_OK && !wait_for_buffers(5))
		status = B_TIMED_OUT;

	*_recorder = recorder;
	return status;
}


/*!	Does what the case says and leaves behind what it says, then returns
	for the caller to quit.
*/
static status_t
run_case(const char* name)
{
	if (strcmp(name, "timesource") == 0) {
		// the system time source and the sound card's, as a player or
		// recorder uses them
		BMediaRoster* roster = BMediaRoster::Roster();
		media_node nodes[2];
		status_t status = roster->GetSystemTimeSource(&nodes[0]);
		if (status == B_OK)
			status = roster->GetTimeSource(&nodes[1]);
		for (int i = 0; status == B_OK && i < 2; i++) {
			if (roster->MakeTimeSourceFor(nodes[i]) == NULL)
				status = B_ERROR;
			// keep it
		}
		return status;
	}

	BMediaRecorder* recorder = NULL;
	status_t status = start_recorder(&recorder);
	if (status != B_OK) {
		fprintf(stderr, "  child: cannot record: %s\n", strerror(status));
		return status;
	}

	if (strcmp(name, "clean") == 0) {
		recorder->Stop();
		recorder->Disconnect();
		delete recorder;
	} else if (strcmp(name, "stopped") == 0) {
		recorder->Stop();
	}
	// "live" keeps it recording
	return B_OK;
}


class ChildApplication : public BApplication {
public:
	ChildApplication(const char* name)
		:
		BApplication("application/x-vnd.test-media-quit-child"),
		fName(name),
		fStatus(B_OK)
	{
	}

	virtual void ReadyToRun()
	{
		fStatus = run_case(fName);
		PostMessage(B_QUIT_REQUESTED);
	}

	status_t Status() const
	{
		return fStatus;
	}

private:
	const char*	fName;
	status_t	fStatus;
};


static int
child(const char* name, bool withApplication)
{
	signal(SIGSEGV, crashed);
	signal(SIGBUS, crashed);
	signal(SIGILL, crashed);

	if (!withApplication) {
		// the roster is quit when libmedia goes away, after main()
		return run_case(name) == B_OK ? kEnded : kSetupFailed;
	}

	status_t status;
	{
		ChildApplication application(name);
		application.Run();
		status = application.Status();
		// ~BApplication quits the roster
	}
	// A program does more after its application object is gone (Summit,
	// for one, tears down its engine): what it left of the Media Kit must
	// keep working in the meantime.
	snooze(1000000);
	return status == B_OK ? kEnded : kSetupFailed;
}


// #pragma mark - the test


static int
run_child(const char* path, const char* name, bool withApplication)
{
	const char* args[5];
	int argCount = 0;
	args[argCount++] = path;
	args[argCount++] = "child";
	args[argCount++] = name;
	if (!withApplication)
		args[argCount++] = "noapp";
	args[argCount] = NULL;

	thread_id team = load_image(argCount, args, (const char**)environ);
	if (team < 0) {
		fprintf(stderr, "cannot start %s: %s\n", path, strerror(team));
		return kSetupFailed;
	}
	resume_thread(team);

	bigtime_t end = system_time() + kChildDeadline;
	while (system_time() < end) {
		int status;
		pid_t result = waitpid(team, &status, WNOHANG);
		if (result == team) {
			if (WIFEXITED(status))
				return WEXITSTATUS(status);
			printf("  child: killed by signal %d\n", WTERMSIG(status));
			return kCrashed;
		}
		if (result < 0)
			return kSetupFailed;
		snooze(50000);
	}

	kill_team(team);
	waitpid(team, NULL, 0);
	return kHung;
}


int
main(int argc, char** argv)
{
	if (argc >= 3 && strcmp(argv[1], "child") == 0)
		return child(argv[2], argc < 4 || strcmp(argv[3], "noapp") != 0);

	int runs = argc >= 2 ? atoi(argv[1]) : 5;
	if (runs < 1)
		runs = 1;

	int failures = 0;
	for (int withApplication = 1; withApplication >= 0; withApplication--) {
		for (int i = 0; i < kCaseCount; i++) {
			int ended = 0;
			int crashes = 0;
			int hangs = 0;
			int setupFailures = 0;
			for (int run = 0; run < runs; run++) {
				switch (run_child(argv[0], kCases[i], withApplication)) {
					case kEnded:
						ended++;
						break;
					case kCrashed:
						crashes++;
						break;
					case kHung:
						hangs++;
						break;
					default:
						setupFailures++;
						break;
				}
			}
			bool ok = ended == runs;
			printf("%s: %-10s %-6s %d of %d ended, %d crashed, %d hung, "
				"%d could not record\n", ok ? "ok  " : "FAIL", kCases[i],
				withApplication ? "app" : "noapp", ended, runs, crashes, hangs,
				setupFailures);
			fflush(stdout);
			if (!ok)
				failures++;
		}
	}

	printf("%s\n", failures == 0 ? "all cases passed"
		: "some cases failed");
	return failures == 0 ? 0 : 1;
}
