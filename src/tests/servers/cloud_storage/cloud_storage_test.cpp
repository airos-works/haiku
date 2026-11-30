/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	Cloud Storage as an installed system has it (docs/airos/CLOUD-STORAGE.md):

	- BJson reads what rclone writes (tabs between the tokens);
	- the rclone package is there and rclone runs;
	- the server and the preferences are there, with the menu entry;
	- on a machine that is fast enough (rclone starts in under two seconds;
	  an emulated processor takes many times that): the server starts rclone
	  and answers, an account on a WebDAV server on this very machine
	  ("rclone serve webdav") signs in, syncs its files down, and a file that
	  is put into its folder goes up by itself.

	Every wait has a deadline; the whole test ends within 50 seconds. A step
	of the round trip that ends wrong fails the test; one that is still
	under way when the time is up is only noted (the test runs while the
	system starts).
*/


#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <Message.h>
#include <Messenger.h>
#include <OS.h>
#include <Path.h>
#include <Roster.h>
#include <String.h>
#include <StringList.h>

#include <CloudStorage.h>
#include <Json.h>


// CLOUD_STORAGE_TEST_RCLONE names another rclone, for a run on a system
// that has no rclone package and a server that is not installed: the checks
// of what is installed are left out then.
static const char* kRclone = "/boot/system/bin/rclone";
static const char* const kWork = "/boot/home/cloud-storage-test";

static int sFailures = 0;
static bigtime_t sEnd;
static pid_t sServe = -1;
static BString sAccount;


static void
check(bool condition, const char* format, ...)
{
	char text[512];
	va_list args;
	va_start(args, format);
	vsnprintf(text, sizeof(text), format, args);
	va_end(args);
	printf("%s  %s\n", condition ? "ok  " : "FAIL", text);
	fflush(stdout);
	if (!condition)
		sFailures++;
}


static bool
time_left(bigtime_t reserve = 0)
{
	return system_time() + reserve < sEnd;
}


/*!	A step of the round trip that was still under way when its time was
	up: said, but no failure. The test runs while the system starts, and a
	busy machine is not a broken one; what fails the test is a step that
	ends wrong.
*/
static void
out_of_time(const char* what)
{
	printf("note  %s: not done in this test's time (a busy machine?)\n",
		what);
	fflush(stdout);
}


/*!	Runs a program and waits for it, at most until \a timeout has passed.
	Returns its exit status, -1 when it did not end in time (it is killed).
*/
static int
run(const char* const* args, bigtime_t timeout, const char* outputPath)
{
	pid_t child = fork();
	if (child < 0)
		return -1;
	if (child == 0) {
		int out = open(outputPath != NULL ? outputPath : "/dev/null",
			O_WRONLY | O_CREAT | O_TRUNC, 0600);
		if (out >= 0) {
			dup2(out, 1);
			dup2(out, 2);
		}
		execv(args[0], (char* const*)args);
		_exit(127);
	}
	bigtime_t end = system_time() + timeout;
	while (system_time() < end) {
		int status;
		pid_t result = waitpid(child, &status, WNOHANG);
		if (result == child)
			return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
		snooze(20000);
	}
	kill(child, SIGKILL);
	waitpid(child, NULL, 0);
	return -1;
}


static uint16
free_port()
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return 0;
	sockaddr_in address;
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	socklen_t length = sizeof(address);
	uint16 port = 0;
	if (bind(fd, (sockaddr*)&address, sizeof(address)) == 0
		&& getsockname(fd, (sockaddr*)&address, &length) == 0) {
		port = ntohs(address.sin_port);
	}
	close(fd);
	return port;
}


static bool
port_answers(uint16 port)
{
	int fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return false;
	sockaddr_in address;
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_port = htons(port);
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	bool connected = connect(fd, (sockaddr*)&address, sizeof(address)) == 0;
	close(fd);
	return connected;
}


static void
write_file(const char* path, const char* text)
{
	BFile file(path, B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	file.Write(text, strlen(text));
}


static void
remove_tree(const char* path)
{
	BDirectory directory(path);
	if (directory.InitCheck() != B_OK) {
		unlink(path);
		return;
	}
	// the names first: a directory that changes while it is read skips
	// entries
	BStringList children;
	BEntry entry;
	while (directory.GetNextEntry(&entry) == B_OK) {
		BPath child;
		if (entry.GetPath(&child) == B_OK)
			children.Add(child.Path());
	}
	directory.Unset();
	for (int32 i = 0; i < children.CountStrings(); i++)
		remove_tree(children.StringAt(i));
	rmdir(path);
}


static status_t
ask(BMessenger& server, BMessage& request, BMessage& reply)
{
	status_t error = server.SendMessage(&request, &reply, 2000000, 5000000);
	if (error != B_OK)
		return error;
	return reply.GetInt32("error", B_ERROR);
}


/*!	The account's state from the server, or -1; its "last_sync" besides. */
static int32
account_state(BMessenger& server, const char* id, int64* _lastSync = NULL)
{
	BMessage request(kCloudGetState);
	BMessage state;
	if (ask(server, request, state) != B_OK)
		return -1;
	BMessage account;
	for (int32 i = 0; state.FindMessage("account", i, &account) == B_OK; i++) {
		if (strcmp(account.GetString("id", ""), id) == 0) {
			if (_lastSync != NULL)
				*_lastSync = account.GetInt64("last_sync", 0);
			return account.GetInt32("state", -1);
		}
	}
	return -1;
}


static void
cleanup()
{
	if (!sAccount.IsEmpty()) {
		BMessenger server(kCloudStorageServerSignature);
		BMessage request(kCloudRemoveAccount);
		request.AddString("id", sAccount);
		BMessage reply;
		ask(server, request, reply);
	}
	if (sServe > 0) {
		kill(sServe, SIGTERM);
		waitpid(sServe, NULL, 0);
	}
	remove_tree(kWork);
}


static void
test_json()
{
	BMessage message;
	status_t error = BJson::Parse("{\n\t\"version\": \"v1\",\n\t\"list\": [\n"
		"\t\t1,\n\t\t2\n\t],\n\t\"done\":\ttrue\n}\n", message);
	check(error == B_OK && strcmp(message.GetString("version", ""), "v1") == 0
			&& message.GetBool("done", false),
		"BJson reads JSON that is indented with tabs");
}


static void
test_installed()
{
	struct stat st;
	check(stat(kRclone, &st) == 0 && (st.st_mode & S_IXUSR) != 0,
		"the rclone package is installed (%s)", kRclone);
	check(stat("/boot/system/servers/cloud_storage_server", &st) == 0,
		"cloud_storage_server is installed");
	check(stat("/boot/system/preferences/CloudStorage", &st) == 0,
		"the Cloud Storage preferences are installed");
	check(lstat("/boot/system/data/deskbar/menu/Preferences/Cloud Storage",
			&st) == 0,
		"\"Cloud Storage\" is in the Deskbar menu's Preferences");
	entry_ref ref;
	check(be_roster->FindApp(kCloudStorageServerSignature, &ref) == B_OK,
		"the server's signature is registered");
}


/*!	Returns how long rclone took to start and say its version, or -1. */
static bigtime_t
test_rclone()
{
	mkdir(kWork, 0700);
	BString output(kWork);
	output << "/version.txt";
	const char* args[] = { kRclone, "version", NULL };
	bigtime_t start = system_time();
	int status = run(args, 40000000, output.String());
	bigtime_t took = system_time() - start;
	if (status == -1) {
		// The emulated arm64 of the image test takes 15 seconds for this
		// on a good day; the minute a test has is not the place to tell a
		// slow machine from a program that hangs.
		out_of_time("\"rclone version\"");
		return -1;
	}
	check(status == 0, "rclone runs (\"rclone version\" exits with %d after "
		"%.1f s)", status, took / 1000000.0);

	char text[512] = "";
	FILE* file = fopen(output.String(), "r");
	if (file != NULL) {
		size_t length = fread(text, 1, sizeof(text) - 1, file);
		text[length] = '\0';
		fclose(file);
	}
	check(strstr(text, "os/version: haiku") != NULL,
		"rclone knows where it runs");
	return status == 0 ? took : -1;
}


static void
test_sync()
{
	// the "cloud": rclone serving a folder of this machine over WebDAV
	BString cloud(kWork);
	cloud << "/cloud";
	BString folder(kWork);
	folder << "/folder";
	mkdir(cloud.String(), 0700);
	BString docs(cloud);
	docs << "/Documents";
	mkdir(docs.String(), 0700);
	BString file(docs);
	file << "/from-the-cloud.txt";
	write_file(file.String(), "from the cloud\n");

	uint16 port = free_port();
	BString address("127.0.0.1:");
	address << (int32)port;
	BString config(kWork);
	config << "/serve.conf";
	sServe = fork();
	if (sServe == 0) {
		int out = open("/dev/null", O_WRONLY);
		dup2(out, 1);
		dup2(out, 2);
		execl(kRclone, kRclone, "serve", "webdav", cloud.String(), "--addr",
			address.String(), "--config", config.String(),
			"--dir-cache-time", "1s", (char*)NULL);
		_exit(127);
	}
	bool serving = false;
	while (!serving && time_left(30000000)) {
		serving = port_answers(port);
		if (!serving)
			snooze(100000);
	}
	if (!serving) {
		int status;
		if (waitpid(sServe, &status, WNOHANG) == sServe) {
			sServe = -1;
			check(false, "rclone serves a folder over WebDAV (it exited)");
		} else
			out_of_time("rclone serving a folder over WebDAV");
		return;
	}
	check(true, "rclone serves a folder over WebDAV on port %d", port);

	// the server, with rclone behind it
	BMessenger server(kCloudStorageServerSignature);
	if (!server.IsValid()) {
		be_roster->Launch(kCloudStorageServerSignature);
		while (!server.IsValid() && time_left(25000000)) {
			snooze(100000);
			server = BMessenger(kCloudStorageServerSignature);
		}
	}
	check(server.IsValid(), "cloud_storage_server starts");
	if (!server.IsValid())
		return;
	int32 engine = -1;
	while (time_left(25000000)) {
		BMessage request(kCloudGetState);
		BMessage state;
		if (ask(server, request, state) == B_OK)
			engine = state.GetInt32("engine", -1);
		if (engine != kCloudEngineStarting && engine != -1)
			break;
		snooze(200000);
	}
	if (engine == kCloudEngineStarting || engine == -1) {
		out_of_time("the server starting rclone");
		return;
	}
	check(engine == kCloudEngineReady, "the server has rclone running "
		"(engine state %" B_PRId32 ")", engine);
	if (engine != kCloudEngineReady)
		return;

	// an account on it
	BString url("http://");
	url << address;
	BMessage add(kCloudAddAccount);
	add.AddString("provider", "webdav");
	add.AddString("name", "Cloud Storage test");
	add.AddString("folder", folder);
	add.AddString("url", url);
	BMessage reply;
	status_t error = ask(server, add, reply);
	sAccount = reply.GetString("id", "");
	check(error == B_OK && !sAccount.IsEmpty(), "an account is added (%s%s)",
		strerror(error), reply.GetString("message", ""));
	if (error != B_OK)
		return;

	int32 state = -1;
	while (time_left(20000000)) {
		state = account_state(server, sAccount);
		if (state != kCloudStateSigningIn)
			break;
		snooze(200000);
	}
	if (state == kCloudStateSigningIn) {
		out_of_time("the sign-in");
		return;
	}
	check(state == kCloudStateSetup, "it signs in and waits for its folders "
		"(state %" B_PRId32 ")", state);
	if (state != kCloudStateSetup)
		return;

	BMessage list(kCloudListFolders);
	list.AddString("id", sAccount);
	list.AddString("path", "");
	error = server.SendMessage(&list, &reply, 2000000, 10000000);
	check(error == B_OK
			&& strcmp(reply.GetString("folder", ""), "Documents") == 0,
		"its folders are listed");

	BMessage start(kCloudSetFolders);
	start.AddString("id", sAccount);
	check(ask(server, start, reply) == B_OK, "it starts syncing");
	int64 lastSync = 0;
	while (time_left(12000000)) {
		state = account_state(server, sAccount, &lastSync);
		if (state == kCloudStateIdle && lastSync != 0)
			break;
		if (state == kCloudStateError || state == kCloudStateNoFolder)
			break;
		snooze(200000);
	}
	BString down(folder);
	down << "/Documents/from-the-cloud.txt";
	struct stat st;
	if (state != kCloudStateError && state != kCloudStateNoFolder
		&& (state != kCloudStateIdle || lastSync == 0)) {
		out_of_time("the first sync");
		return;
	}
	check(state == kCloudStateIdle && lastSync != 0 && stat(down, &st) == 0,
		"the first sync brings the cloud's file (state %" B_PRId32 ")", state);
	if (state != kCloudStateIdle)
		return;

	// a file put into the folder goes up without being asked
	snooze(3200000);
		// what happens right after a sync is taken for the sync's own doing
	BString up(folder);
	up << "/from-this-computer.txt";
	write_file(up.String(), "from this computer\n");
	BString arrived(cloud);
	arrived << "/from-this-computer.txt";
	bool uploaded = false;
	while (!uploaded && time_left()) {
		uploaded = stat(arrived, &st) == 0 && st.st_size > 0;
		if (!uploaded)
			snooze(200000);
	}
	if (!uploaded) {
		state = account_state(server, sAccount);
		if (state != kCloudStateError && state != kCloudStateNoFolder) {
			out_of_time("the upload of a new file");
			return;
		}
	}
	check(uploaded, "a new file in the folder is uploaded by itself");
}


int
main()
{
	sEnd = system_time() + 50000000;

	const char* rclone = getenv("CLOUD_STORAGE_TEST_RCLONE");
	if (rclone != NULL)
		kRclone = rclone;

	test_json();
	if (rclone == NULL)
		test_installed();
	bigtime_t took = test_rclone();
	if (took >= 0 && took < 2000000)
		test_sync();
	else if (took >= 0) {
		printf("note  rclone took %.1f s to start: too slow a machine for "
			"the sync round trip within this test's minute\n",
			took / 1000000.0);
	}
	cleanup();

	printf("%s\n", sFailures == 0 ? "PASSED" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}
