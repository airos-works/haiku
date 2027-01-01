/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	posix_spawn() has two ways to start a program: the kernel does all of it
	(_kern_spawn_team()), or, where that is not possible, fork() and exec().
	Runs the same cases, and random lists of file actions, through both, and
	compares what the new program gets and what the caller gets.

	A team that may not use load_image() (restrict_team()) always gets the
	second way.

	Usage: posix_spawn_compare_test [number of random lists [first]]
*/


#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <string>
#include <vector>

#include <OS.h>
#include <image.h>
#include <team_restrictions.h>


static const int kReportFD = 90;
static const int kFirstFD = 3;
static const int kEndFD = 14;
static const char* const kFiles[] = {"one", "two", "three", "dir", "dir/four",
	"new", "dir/new"};
static const int kFileCount = sizeof(kFiles) / sizeof(kFiles[0]);

static char sProgram[B_PATH_NAME_LENGTH];
static char sBase[B_PATH_NAME_LENGTH];
static std::string sOutput;
static int sFailures;


static void
add(std::string& text, const char* format, ...)
{
	static char buffer[8192];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);
	text += buffer;
}


//	#pragma mark - what the new program sees


static const char*
file_name(const struct stat& st)
{
	for (int i = 0; i < kFileCount; i++) {
		char path[B_PATH_NAME_LENGTH];
		snprintf(path, sizeof(path), "%s/%s", sBase, kFiles[i]);
		struct stat other;
		if (stat(path, &other) == 0 && other.st_ino == st.st_ino
			&& other.st_dev == st.st_dev) {
			return kFiles[i];
		}
	}
	return S_ISDIR(st.st_mode) ? "a directory" : "something";
}


static int
report(int argc, char** argv)
{
	std::string text;
	strlcpy(sBase, argv[2], sizeof(sBase));

	for (int fd = kFirstFD; fd < kEndFD; fd++) {
		struct stat st;
		if (fstat(fd, &st) != 0)
			continue;
		add(text, "%d:%s/%x/%" B_PRIdOFF "/%o ", fd, file_name(st),
			fcntl(fd, F_GETFL) & (O_RWMASK | O_APPEND | O_NONBLOCK),
			st.st_size, (int)(st.st_mode & 0777));
	}

	sigset_t mask;
	sigprocmask(SIG_BLOCK, NULL, &mask);
	add(text, "mask %" B_PRIx64 " ignored", (uint64)mask);
	for (int i = 1; i < 32; i++) {
		struct sigaction action;
		if (sigaction(i, NULL, &action) == 0 && action.sa_handler != SIG_DFL)
			add(text, " %d%s", i, action.sa_handler == SIG_IGN ? "" : "!");
	}

	const pid_t parent = getppid();
	add(text, " group %s session %s", getpgrp() == getpid() ? "own"
			: getpgrp() == getpgid(parent) ? "parent" : "other",
		getsid(0) == getpid() ? "own" : getsid(0) == getsid(parent) ? "parent"
			: "other");

	char directory[B_PATH_NAME_LENGTH];
	if (getcwd(directory, sizeof(directory)) == NULL)
		strcpy(directory, "?");
	add(text, " in %s", strncmp(directory, sBase, strlen(sBase)) == 0
		? directory + strlen(sBase) : directory);
	const mode_t mode = umask(0);
	const char* variable = getenv("SPAWN_TEST");
	add(text, " umask %o variable %s args", (int)mode,
		variable != NULL ? variable : "-");
	for (int i = 0; i < argc; i++) {
		if (i != 2)
			add(text, " %s", i == 0 && argv[0][0] == '/' ? "/..." : argv[i]);
	}

	thread_info info;
	get_thread_info(find_thread(NULL), &info);
	add(text, " priority %" B_PRId32 " name %s", info.priority, info.name);

	write(kReportFD, text.data(), text.size());
	return 23;
}


//	#pragma mark - cases


struct Case {
	const char*						name;
	std::string						path;
	bool							search;
	bool							hasEnvironment;
	std::vector<const char*>		environment;
	std::vector<const char*>		args;
	posix_spawn_file_actions_t		actions;
	posix_spawnattr_t				attributes;
	short							flags;
	sigset_t						set;

	Case(const char* _name)
		:
		name(_name),
		path(sProgram),
		search(false),
		hasEnvironment(false),
		flags(0)
	{
		posix_spawn_file_actions_init(&actions);
		posix_spawnattr_init(&attributes);
		sigemptyset(&set);
	}

	~Case()
	{
		posix_spawn_file_actions_destroy(&actions);
		posix_spawnattr_destroy(&attributes);
	}

	void Open(int fd, const char* file, int mode, int permissions = 0666)
	{
		posix_spawn_file_actions_addopen(&actions, fd, file, mode, permissions);
	}
	void Close(int fd)
		{ posix_spawn_file_actions_addclose(&actions, fd); }
	void Dup2(int from, int to)
		{ posix_spawn_file_actions_adddup2(&actions, from, to); }
	void ChDir(const char* directory)
		{ posix_spawn_file_actions_addchdir(&actions, directory); }
	void FChDir(int fd)
		{ posix_spawn_file_actions_addfchdir(&actions, fd); }

	void Run();
};


static void
restore_files()
{
	chdir(sBase);
	unlink("new");
	unlink("dir/new");
	unlink("dir/dir");
	unlink("dir/one");
	unlink("dir/two");
	unlink("dir/three");
	for (int i = 0; i < 5; i++) {
		if (i == 3)
			continue;
		int fd = open(kFiles[i], O_CREAT | O_TRUNC | O_WRONLY, 0644);
		write(fd, "0123456789", 10);
		close(fd);
	}
}


void
Case::Run()
{
	restore_files();

	// 3 is one, 4 is two and closed on exec, 5 is dir, the others are not open
	for (int fd = kFirstFD; fd < kEndFD; fd++)
		close(fd);
	int fds[2];
	pipe(fds);
	fcntl(fds[0], F_DUPFD_CLOEXEC, kReportFD + 1);
	dup2(fds[1], kReportFD);
	close(fds[0]);
	close(fds[1]);
	open("one", O_RDWR);
	open("two", O_RDONLY | O_CLOEXEC);
	open("dir", O_RDONLY);

	args.insert(args.begin(), "--report");
	args.insert(args.begin() + 1, sBase);
	if (!search)
		args.insert(args.begin(), sProgram);
	else
		args.insert(args.begin(), "name");
	args.push_back(NULL);
	environment.push_back(NULL);

	posix_spawnattr_setflags(&attributes, flags);
	if ((flags & POSIX_SPAWN_SETSIGMASK) != 0)
		posix_spawnattr_setsigmask(&attributes, &set);
	if ((flags & POSIX_SPAWN_SETSIGDEF) != 0)
		posix_spawnattr_setsigdefault(&attributes, &set);

	pid_t child = -5;
	int error = (search ? posix_spawnp : posix_spawn)(&child, path.c_str(),
		&actions, &attributes, (char**)&args[0],
		hasEnvironment ? (char**)&environment[0] : environ);
	close(kReportFD);

	std::string text;
	char buffer[4096];
	ssize_t bytes;
	while ((bytes = read(kReportFD + 1, buffer, sizeof(buffer))) != 0) {
		if (bytes > 0)
			text.append(buffer, bytes);
		else if (errno != EINTR)
			break;
	}
	close(kReportFD + 1);

	add(sOutput, "%s: %s", name, strerror(error));
	if (error == 0) {
		int status = -1;
		pid_t result;
		while ((result = waitpid(-1, &status, 0)) < 0 && errno == EINTR)
			;
		add(sOutput, ", %s, status %x", result == child ? "waited" : "LOST",
			status);
	}
	int status;
	if (waitpid(-1, &status, WNOHANG) != -1 || errno != ECHILD)
		sOutput += ", STILL HAS A CHILD";

	struct stat st;
	for (int i = 5; i < kFileCount; i++) {
		char file[B_PATH_NAME_LENGTH];
		snprintf(file, sizeof(file), "%s/%s", sBase, kFiles[i]);
		if (stat(file, &st) == 0)
			add(sOutput, ", %s was made (%o)", kFiles[i], (int)st.st_mode);
	}

	add(sOutput, " | %s\n", text.c_str());
}


static void
write_script(const char* name, const char* firstLine)
{
	int fd = open(name, O_CREAT | O_TRUNC | O_WRONLY, 0755);
	std::string text(firstLine);
	add(text, "exec %s script \"$@\"\n", sProgram);
	write(fd, text.data(), text.size());
	close(fd);
}


static void
run_cases()
{
	#define CASE(name) for (Case c(name), *p = &c; p != NULL; c.Run(), p = NULL)

	// every case needs an action or attribute, as without any the second way
	// is load_image()
	CASE("nothing to do") c.flags = POSIX_SPAWN_SETSIGMASK;
	CASE("open") c.Open(8, "two", O_RDONLY);
	CASE("open over open file") c.Open(3, "two", O_RDONLY);
	CASE("open on closed-on-exec") c.Open(4, "one", O_RDWR | O_APPEND);
	CASE("open with close-on-exec") c.Open(8, "two", O_RDONLY | O_CLOEXEC);
	CASE("open creates") c.Open(8, "new", O_CREAT | O_WRONLY, 0666);
	CASE("open creates exclusively") c.Open(8, "one", O_CREAT | O_EXCL | O_RDWR);
	CASE("open truncates") c.Open(8, "one", O_TRUNC | O_WRONLY);
	CASE("open missing") c.Open(8, "missing", O_RDONLY);
	CASE("open a directory to write") c.Open(8, "dir", O_WRONLY);
	CASE("open empty path") c.Open(8, "", O_RDONLY);
	CASE("open too long path")
		c.Open(8, std::string(3000, 'x').c_str(), O_RDONLY);
	CASE("close") c.Close(3);
	CASE("close a closed one") { c.Close(9); c.Close(9); }
	CASE("dup2") c.Dup2(3, 9);
	CASE("dup2 of closed-on-exec") c.Dup2(4, 9);
	CASE("dup2 onto itself") c.Dup2(4, 4);
	CASE("dup2 onto itself, closed") c.Dup2(9, 9);
	CASE("dup2 of a closed one") c.Dup2(9, 10);
	CASE("dup2 of one it closed") { c.Close(3); c.Dup2(3, 9); }
	CASE("dup2 swaps") { c.Dup2(3, 9); c.Dup2(5, 3); c.Dup2(9, 5); }
	CASE("order") {
		c.Open(8, "one", O_RDONLY); c.Dup2(8, 9); c.Close(8);
		c.Open(8, "two", O_RDONLY); c.Dup2(9, 10);
	}
	CASE("first ones count") {
		c.Open(8, "new", O_CREAT | O_RDWR); c.Open(9, "missing", O_RDONLY);
		c.Open(9, "dir/new", O_CREAT | O_RDWR);
	}
	CASE("chdir") { c.ChDir("dir"); c.Open(8, "four", O_RDONLY); }
	CASE("chdir after open") { c.Open(8, "one", O_RDONLY); c.ChDir("dir"); }
	CASE("chdir twice") { c.ChDir("dir"); c.ChDir(".."); }
	CASE("chdir missing") c.ChDir("missing");
	CASE("chdir to a file") c.ChDir("one");
	CASE("fchdir") { c.FChDir(5); c.Open(8, "four", O_RDONLY); }
	CASE("fchdir closed") c.FChDir(9);
	CASE("fchdir to a file") c.FChDir(3);

	// the program
	CASE("missing program") { c.path = "/missing/program"; c.Close(3); }
	CASE("missing program, creates") {
		c.path = "/missing/program";
		c.Open(8, "new", O_CREAT | O_RDWR);
	}
	CASE("missing program and file") {
		c.path = "/missing/program";
		c.Open(8, "/missing/also/this", O_RDONLY);
		c.Dup2(12, 13);
	}
	CASE("missing file, wrong program") {
		c.path = "dir"; c.Dup2(12, 13);
	}
	CASE("no permission") { c.path = std::string(sBase) + "/one"; c.Close(3); }
	CASE("directory") { c.path = std::string(sBase) + "/dir"; c.Close(3); }
	CASE("empty path") { c.path = ""; c.Close(3); }
	CASE("empty file name") { c.path = ""; c.search = true; c.Close(3); }
	CASE("relative path") { c.path = "bin/program"; c.Close(3); }
	CASE("relative path, no dir") { c.path = "program"; c.Close(3); }
	CASE("relative after chdir") {
		c.path = "../bin/program"; c.ChDir("dir");
	}
	CASE("relative after two") {
		c.path = "bin/program"; c.ChDir("dir"); c.ChDir("..");
	}
	CASE("relative after absolute") {
		c.path = "./program"; c.ChDir("dir");
		c.ChDir((std::string(sBase) + "/bin").c_str());
	}
	CASE("relative no longer right") {
		c.path = "bin/program"; c.ChDir("dir");
	}
	CASE("no slash after chdir") { c.path = "program"; c.ChDir("bin"); }
	CASE("relative after fchdir") { c.path = "../bin/program"; c.FChDir(5); }

	// PATH
	setenv("PATH", (std::string("/missing:") + sBase + "/bin:/bin").c_str(), 1);
	CASE("search") { c.path = "program"; c.search = true; c.Close(3); }
	CASE("search with slash") {
		c.path = "bin/program"; c.search = true; c.Close(3);
	}
	CASE("search missing") { c.path = "missing"; c.search = true; c.Close(3); }
	CASE("search not executable") {
		c.path = "data"; c.search = true; c.Close(3);
	}
	CASE("search script without #!") {
		c.path = "plain"; c.search = true; c.Close(3);
	}
	setenv("PATH", "bin:.", 1);
	CASE("search relative") { c.path = "program"; c.search = true; c.Close(3); }
	CASE("search relative after chdir") {
		c.path = "program"; c.search = true; c.ChDir("bin");
	}
	CASE("search relative, gone") {
		c.path = "program"; c.search = true; c.ChDir("dir");
	}
	CASE("search relative after fchdir") {
		c.path = "program"; c.search = true; c.FChDir(5);
	}
	setenv("PATH", "/bin", 1);

	// scripts
	CASE("script") { c.path = std::string(sBase) + "/bin/script"; c.Close(3); }
	CASE("relative script") { c.path = "bin/script"; c.Close(3); }
	CASE("relative script after chdir") {
		c.path = "../bin/script"; c.ChDir("dir");
	}
	CASE("script without #!") { c.path = "bin/plain"; c.Close(3); }
	CASE("script with missing interpreter") {
		c.path = "bin/broken"; c.Close(3);
	}
	CASE("script with an argument") { c.path = "bin/argument"; c.Close(3); }

	// arguments
	CASE("arguments") {
		c.args.push_back("");
		c.args.push_back("two words");
		c.Close(3);
	}
	std::string large(100000, 'a');
	CASE("many arguments") {
		c.args.push_back(large.c_str() + 99000);
		c.args.push_back(large.c_str() + 99500);
		c.Close(3);
	}
	CASE("environment") {
		c.hasEnvironment = true;
		c.environment.push_back("SPAWN_TEST=there");
		c.environment.push_back("LIBRARY_PATH=%A/lib:/boot/system/lib");
		c.Close(3);
	}
	std::string huge = std::string("SPAWN_HUGE=") + std::string(2000000, 'b');
	CASE("huge environment") {
		c.hasEnvironment = true;
		c.environment.push_back(huge.c_str());
		c.Close(3);
	}

	// signals
	signal(SIGUSR1, SIG_IGN);
	signal(SIGUSR2, SIG_IGN);
	signal(SIGHUP, _exit);
	sigset_t mask;
	sigemptyset(&mask);
	sigaddset(&mask, SIGWINCH);
	sigprocmask(SIG_BLOCK, &mask, NULL);
	CASE("inherits signals") c.Close(3);
	CASE("signal mask") {
		c.flags = POSIX_SPAWN_SETSIGMASK;
		sigaddset(&c.set, SIGTERM);
		sigaddset(&c.set, SIGKILL);
		sigaddset(&c.set, SIGSTOP);
	}
	CASE("empty signal mask") c.flags = POSIX_SPAWN_SETSIGMASK;
	CASE("default signals") {
		c.flags = POSIX_SPAWN_SETSIGDEF;
		sigaddset(&c.set, SIGUSR1);
		sigaddset(&c.set, SIGINT);
	}
	CASE("all default signals") {
		c.flags = POSIX_SPAWN_SETSIGDEF;
		sigfillset(&c.set);
	}
	CASE("all signals masked") {
		c.flags = POSIX_SPAWN_SETSIGMASK;
		sigfillset(&c.set);
	}
	sigprocmask(SIG_UNBLOCK, &mask, NULL);

	// groups
	CASE("own group") c.flags = POSIX_SPAWN_SETPGROUP;
	CASE("parent's group") {
		c.flags = POSIX_SPAWN_SETPGROUP;
		posix_spawnattr_setpgroup(&c.attributes, getpgrp());
	}
	CASE("missing group") {
		c.flags = POSIX_SPAWN_SETPGROUP;
		posix_spawnattr_setpgroup(&c.attributes, 0x7ffffff0);
		c.Open(8, "new", O_CREAT | O_RDWR);
	}
	CASE("negative group") {
		c.flags = POSIX_SPAWN_SETPGROUP;
		posix_spawnattr_setpgroup(&c.attributes, -3);
	}
	CASE("own session") c.flags = POSIX_SPAWN_SETSID;
	CASE("own session and group") {
		c.flags = POSIX_SPAWN_SETSID | POSIX_SPAWN_SETPGROUP;
	}
	CASE("reset IDs") c.flags = POSIX_SPAWN_RESETIDS;

	// umask, priority
	umask(027);
	CASE("umask") c.Open(8, "new", O_CREAT | O_RDWR, 0777);
	umask(0);
	CASE("umask 0") c.Open(8, "new", O_CREAT | O_RDWR, 0761);
	umask(022);
	set_thread_priority(find_thread(NULL), 7);
	CASE("priority") c.Close(3);
	set_thread_priority(find_thread(NULL), B_NORMAL_PRIORITY);

	#undef CASE
}


//	#pragma mark - a file action that waits


static pid_t
spawn_with_fifo(int reportFD, int& _error)
{
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, reportFD, kReportFD);
	posix_spawn_file_actions_addopen(&actions, 8, "fifo", O_RDONLY, 0);
	posix_spawnattr_t attributes;
	posix_spawnattr_init(&attributes);
	posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGDEF);
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGTSTP);
	posix_spawnattr_setsigdefault(&attributes, &set);

	char* args[] = {sProgram, (char*)"--report", sBase, NULL};
	pid_t child = -1;
	_error = posix_spawn(&child, sProgram, &actions, &attributes, args,
		environ);
	posix_spawn_file_actions_destroy(&actions);
	posix_spawnattr_destroy(&attributes);
	return child;
}


struct FifoSpawn {
	int		reportFD;
	pid_t	child;
	int		error;
};


static status_t
fifo_thread(void* data)
{
	FifoSpawn* spawn = (FifoSpawn*)data;
	spawn->child = spawn_with_fifo(spawn->reportFD, spawn->error);
	return B_OK;
}


/*!	The child waits in open(), until there is a writer. We ignore the signals
	that are sent to the group, the child does not.
*/
static void
run_fifo_cases()
{
	restore_files();
	for (int fd = kFirstFD; fd < kEndFD; fd++)
		close(fd);
	unlink("fifo");
	mkfifo("fifo", 0600);
	const pid_t oldGroup = getpgrp();
	setpgid(0, 0);
	signal(SIGTERM, SIG_IGN);
	signal(SIGTSTP, SIG_IGN);

	for (int i = 0; i < 4; i++) {
		int fds[2];
		pipe(fds);
		const int readEnd = fcntl(fds[0], F_DUPFD_CLOEXEC, 100);
		const int writeEnd = fcntl(fds[1], F_DUPFD_CLOEXEC, 100);
		close(fds[0]);
		close(fds[1]);

		FifoSpawn spawn = {writeEnd, -1, -1};
		pid_t parent = -1;
		thread_id thread = -1;
		if (i < 3) {
			thread = spawn_thread(fifo_thread, "spawn", B_NORMAL_PRIORITY,
				&spawn);
			resume_thread(thread);
		} else {
			parent = fork();
			if (parent == 0) {
				int error;
				spawn_with_fifo(writeEnd, error);
				_exit(1);
			}
		}
		snooze(300000);

		if (i == 1)
			kill(0, SIGTERM);
		if (i == 2) {
			kill(0, SIGTSTP);
			snooze(100000);
			kill(0, SIGCONT);
			snooze(100000);
		}
		int parentStatus = 0;
		if (i == 3) {
			// the child goes on without its parent
			kill(parent, SIGKILL);
			waitpid(parent, &parentStatus, 0);
		}

		int writer = -1;
		if (i != 1)
			writer = open("fifo", O_RDWR | O_CLOEXEC);
				// (does not wait itself, should there be no child)
		status_t result;
		if (thread >= 0) {
			while (wait_for_thread(thread, &result) == B_INTERRUPTED)
				;
		}
		close(writeEnd);

		std::string text;
		char buffer[4096];
		ssize_t bytes;
		while ((bytes = read(readEnd, buffer, sizeof(buffer))) > 0)
			text.append(buffer, bytes);
		close(readEnd);
		close(writer);

		int status = -1;
		if (i < 3)
			waitpid(spawn.child, &status, 0);
		else
			spawn.error = 0;
		static const char* const kNames[] = {"waiting open", "killed waiting",
			"stopped waiting", "parent killed"};
		// (the group's and session's relation to the parent is not known, if
		// that is gone)
		add(sOutput, "%s: %s, status %x, %x | %s\n", kNames[i],
			strerror(spawn.error), status, parentStatus,
			i == 3 ? text.substr(0, 20).c_str() : text.c_str());
	}

	signal(SIGTERM, SIG_DFL);
	signal(SIGTSTP, SIG_DFL);
	setpgid(0, oldGroup);
}


//	#pragma mark - random lists


static uint32
next_random(uint32& state)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state >> 3;
}


static void
run_random(int count, int first)
{
	static const int kModes[] = {O_RDONLY, O_RDWR, O_WRONLY | O_CREAT,
		O_RDWR | O_CREAT | O_EXCL, O_WRONLY | O_TRUNC, O_RDONLY | O_CLOEXEC,
		O_RDWR | O_APPEND, O_RDONLY | O_NONBLOCK, O_RDONLY | O_DIRECTORY};

	for (int i = first; i < first + count; i++) {
		uint32 random = 2654435761u * (i + 1) | 1;
		char name[32];
		snprintf(name, sizeof(name), "random %d", i);
		Case c(name);
		// so that most of them don't end with the first one that is not open
		bool open[kEndFD] = {false, false, false, true, true, true};
		const int length = next_random(random) % 12;
		bool inDirectory = false;
		for (int j = 0; j < length; j++) {
			int fd = kFirstFD + next_random(random) % (kEndFD - kFirstFD);
			int source = kFirstFD + next_random(random) % (kEndFD - kFirstFD);
			switch (next_random(random) % 8) {
				case 0: case 1: case 2:
					c.Open(fd, kFiles[next_random(random) % kFileCount],
						kModes[next_random(random) % 9],
						next_random(random) % 2 == 0 ? 0666 : 0600);
					open[fd] = true;
					break;
				case 3:
					c.Close(fd);
					open[fd] = false;
					break;
				case 4: case 5: case 6:
					for (int k = 0; k < 20 && !open[source]; k++) {
						source = kFirstFD + next_random(random)
							% (kEndFD - kFirstFD);
					}
					c.Dup2(source, fd);
					open[fd] = open[source];
					break;
				case 7:
					// never leave our directory
					if (next_random(random) % 3 == 0 && open[5])
						c.FChDir(5);
					else
						c.ChDir(inDirectory ? ".." : "dir");
					inDirectory = !inDirectory;
					break;
			}
		}
		c.flags = POSIX_SPAWN_SETSIGMASK;
		c.Run();
	}
}


//	#pragma mark - exec()


static void
exec_too_long_path()
{
	char* const args[] = {sProgram, (char*)"--executed", NULL};
	const std::string path = std::string(B_PATH_NAME_LENGTH, '/') + sProgram;
	if (execv(path.c_str(), args) == 0 || errno != ENAMETOOLONG) {
		printf("FAILED: exec() of a path that is too long: %s\n",
			strerror(errno));
		sFailures++;
	}
}


//	#pragma mark -


static void
run_all(int count, int first)
{
	run_cases();
	run_fifo_cases();
	run_random(count, first);
}


static int
run_second_way(const char* file, int count, int first)
{
	team_restrictions restrictions;
	memset(&restrictions, 0, sizeof(restrictions));
	restrictions.flags = B_TEAM_RESTRICT_LOAD_IMAGE;
	if (restrict_team(&restrictions) != B_OK) {
		printf("FAILED: cannot restrict the team\n");
		return 1;
	}

	run_all(count, first);

	int fd = open(file, O_CREAT | O_TRUNC | O_WRONLY, 0644);
	write(fd, sOutput.data(), sOutput.size());
	close(fd);
	return 0;
}


static std::vector<std::string>
split(const std::string& text)
{
	std::vector<std::string> lines;
	size_t start = 0, end;
	while ((end = text.find('\n', start)) != std::string::npos) {
		lines.push_back(text.substr(start, end - start));
		start = end + 1;
	}
	return lines;
}


/*!	Also when both ways do the same, it may be wrong. */
static void
expect(const std::vector<std::string>& lines, const char* name,
	const char* expected)
{
	for (size_t i = 0; i < lines.size(); i++) {
		if (lines[i].compare(0, strlen(name) + 2, std::string(name) + ": ")
				!= 0) {
			continue;
		}
		if (lines[i].find(expected) == std::string::npos) {
			printf("FAILED: \"%s\" expected in\n  %s\n", expected,
				lines[i].c_str());
			sFailures++;
		}
		return;
	}
	printf("FAILED: there is no case \"%s\"\n", name);
	sFailures++;
}


int
main(int argc, char** argv)
{
	if (argc > 2 && strcmp(argv[1], "--report") == 0)
		return report(argc, argv);
	if (argc > 3 && strcmp(argv[1], "script") == 0) {
		std::vector<char*> args(argv + 1, argv + argc);
		args[0] = argv[0];
		// "script --report base ..."
		return report(argc - 1, &args[0]);
	}
	if (argc > 1 && strcmp(argv[1], "--executed") == 0) {
		printf("FAILED: exec() cut a path that is too long\n");
		return 1;
	}

	alarm(900);
	setvbuf(stdout, NULL, _IOLBF, 0);
	// a shell's background job ignores these
	signal(SIGINT, SIG_DFL);
	signal(SIGQUIT, SIG_DFL);

	// find ourselves
	image_info image;
	int32 cookie = 0;
	while (get_next_image_info(0, &cookie, &image) == B_OK) {
		if (image.type == B_APP_IMAGE)
			strlcpy(sProgram, image.name, sizeof(sProgram));
	}

	const bool second = argc > 4 && strcmp(argv[1], "--second") == 0;
	if (second) {
		strlcpy(sBase, argv[2], sizeof(sBase));
		return run_second_way((std::string(sBase) + "/output").c_str(),
			atoi(argv[3]), atoi(argv[4]));
	}

	const int count = argc > 1 ? atoi(argv[1]) : 300;
	const int first = argc > 2 ? atoi(argv[2]) : 0;

	strcpy(sBase, "/tmp/spawn_compare_XXXXXX");
	if (mkdtemp(sBase) == NULL || realpath(sBase, NULL) == NULL
		|| chdir(sBase) != 0) {
		printf("FAILED: no directory\n");
		return 1;
	}
	strlcpy(sBase, realpath(sBase, NULL), sizeof(sBase));
	mkdir("dir", 0755);
	mkdir("bin", 0755);
	symlink(sProgram, "bin/program");
	int fd = open("bin/data", O_CREAT | O_WRONLY, 0644);
	close(fd);
	write_script("bin/script", "#!/bin/sh\n");
	write_script("bin/plain", "");
	write_script("bin/broken", "#!/missing/shell\n");
	write_script("bin/argument", "#!/bin/sh -e\n");

	// the second way first, in a team of its own
	char countText[16], firstText[16];
	snprintf(countText, sizeof(countText), "%d", count);
	snprintf(firstText, sizeof(firstText), "%d", first);
	pid_t child = fork();
	if (child == 0) {
		execl(sProgram, sProgram, "--second", sBase, countText, firstText,
			(char*)NULL);
		_exit(1);
	}
	int status = -1;
	waitpid(child, &status, 0);
	if (status != 0) {
		printf("FAILED: the second way ended with status %x\n", status);
		return 1;
	}
	std::string secondOutput;
	FILE* file = fopen((std::string(sBase) + "/output").c_str(), "r");
	char buffer[4096];
	size_t bytes;
	while (file != NULL && (bytes = fread(buffer, 1, sizeof(buffer), file)) > 0)
		secondOutput.append(buffer, bytes);
	if (file != NULL)
		fclose(file);

	run_all(count, first);

	std::vector<std::string> lines = split(sOutput);
	std::vector<std::string> otherLines = split(secondOutput);
	int different = 0;
	for (size_t i = 0; i < lines.size() || i < otherLines.size(); i++) {
		const std::string line = i < lines.size() ? lines[i] : "-";
		const std::string other = i < otherLines.size() ? otherLines[i] : "-";
		if (line != other && different++ < 20) {
			printf("DIFFERENT:\n  kernel: %.600s\n  fork(): %.600s\n",
				line.c_str(), other.c_str());
		}
	}
	printf("%zu cases, %d different\n", lines.size(), different);
	sFailures += different;

	if (getenv("SPAWN_TEST_VERBOSE") != NULL) {
		for (size_t i = 0; i < lines.size(); i++)
			printf("%.400s\n", lines[i].c_str());
	}

	const char* const kStarted = "No error, waited, status 17 ";
	expect(lines, "nothing to do", "| 3:one/2/10/644 5:dir");
	expect(lines, "open", "8:two/0/10/644 mask");
	expect(lines, "open over open file", "| 3:two/0/10/644 5:dir");
	expect(lines, "open on closed-on-exec", " 4:one/");
	expect(lines, "open with close-on-exec", "/755 mask");
	expect(lines, "open creates", "8:new/1/0/644 mask");
	expect(lines, "open creates exclusively", "File or Directory already");
	expect(lines, "open truncates", "8:one/1/0/644");
	expect(lines, "open missing", "No such file or directory |");
	expect(lines, "close", "| 5:dir");
	expect(lines, "close a closed one", kStarted);
	expect(lines, "dup2 of closed-on-exec", "9:two/0/10/644 mask");
	expect(lines, "dup2 onto itself", " 4:two/0/10/644 5:dir");
	expect(lines, "dup2 onto itself, closed", "Bad file descriptor |");
	expect(lines, "dup2 of a closed one", "Bad file descriptor |");
	expect(lines, "dup2 swaps", "| 3:dir");
	expect(lines, "order", "8:two/0/10/644 9:one/0/10/644 10:one/0/10/644");
	expect(lines, "first ones count",
		"No such file or directory, new was made (100644) |");
	expect(lines, "chdir", "8:dir/four/0/10/644");
	expect(lines, "chdir", " in /dir umask");
	expect(lines, "chdir twice", " in  umask");
	expect(lines, "fchdir", " in /dir umask");
	expect(lines, "missing program", "No such file or directory |");
	expect(lines, "missing program, creates",
		"No such file or directory, new was made (100644) |");
	expect(lines, "missing program and file", "No such file or directory |");
	expect(lines, "missing file, wrong program", "Bad file descriptor |");
	expect(lines, "no permission", "Permission denied |");
	expect(lines, "relative after chdir", " in /dir umask");
	expect(lines, "relative after absolute", " in /bin umask");
	expect(lines, "relative no longer right", "No such file or directory |");
	expect(lines, "search", kStarted);
	expect(lines, "search missing", "No such file or directory |");
	expect(lines, "search script without #!", kStarted);
	expect(lines, "search relative after chdir", kStarted);
	expect(lines, "search relative, gone", "No such file or directory |");
	expect(lines, "script", kStarted);
	expect(lines, "relative script after chdir", kStarted);
	expect(lines, "arguments", "--report  two words");
	expect(lines, "environment", "variable there");
	expect(lines, "inherits signals", "mask 80000 ignored 18 19 group");
	expect(lines, "signal mask", "mask 4000 ");
	expect(lines, "empty signal mask", "mask 0 ");
	expect(lines, "default signals", "ignored 19 group");
	expect(lines, "all default signals", "ignored group");
	expect(lines, "own group", "group own session parent");
	expect(lines, "parent's group", "group parent session parent");
	expect(lines, "missing group", " |");
	expect(lines, "own session", "group own session own");
	expect(lines, "waiting open", "No error, status 17, 0 | 8:something");
	expect(lines, "killed waiting", "No error, status f00, 0 | ");
	expect(lines, "stopped waiting", "No error, status 17, 0 | 8:something");
	expect(lines, "parent killed", " | 8:something");
	expect(lines, "umask", "8:new/2/0/750");
	expect(lines, "umask 0", "8:new/2/0/761");
	expect(lines, "priority", "priority 7 ");

	exec_too_long_path();

	chdir("/");
	snprintf(buffer, sizeof(buffer), "rm -r '%s'", sBase);
	system(buffer);

	printf("%s\n", sFailures == 0 ? "PASSED" : "FAILED");
	return sFailures == 0 ? 0 : 1;
}
