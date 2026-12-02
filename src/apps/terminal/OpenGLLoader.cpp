/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "OpenGLLoader.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

#include <new>

#include <Application.h>
#include <Autolock.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <Locker.h>
#include <Message.h>
#include <OS.h>
#include <Path.h>
#include <Roster.h>
#include <String.h>
#include <image.h>

#include "PrefHandler.h"
#include "TermConst.h"
#include "TermRenderer.h"


extern char** environ;


static const char* const kProbeArgument = "--probe-opengl";
static const char* const kAddOnName = "Terminal-OpenGL";
static const char* const kSettingsName = "OpenGL";

// A check that takes longer is taken as a GL stack that hangs.
static const bigtime_t kCheckTimeout = 30000000;
// Boot times read in one boot differ by the clock's corrections.
static const bigtime_t kSameBootSlack = 60000000;

enum {
	OPENGL_UNDECIDED,
	OPENGL_CHECKING,	// the helper is finding out
	OPENGL_USABLE,		// on a GPU (each process checks it again)
	OPENGL_FORCED,		// asked for, Mesa's software renderers included
	OPENGL_UNUSABLE
};


static BLocker sLock("OpenGL loader");
static int32 sState = OPENGL_UNDECIDED;
static int32 sGeneration = 0;
static image_id sAddOn = -1;
static create_terminal_renderer_func sCreate = NULL;
static bool sRendererInUse = false;
static BMessage sRemembered;


static bool
statistics()
{
	static bool sStatistics = getenv("TERMINAL_STATS") != NULL;
	return sStatistics;
}


//! Mesa's software renderers are slower than Terminal's own.
static bool
is_software_renderer(const char* name)
{
	return strstr(name, "llvmpipe") != NULL || strstr(name, "softpipe") != NULL
		|| strstr(name, "Software") != NULL;
}


static bigtime_t
boot_time()
{
	system_info info;
	if (get_system_info(&info) != B_OK)
		return 0;
	return info.boot_time;
}


//! The variables that change which OpenGL driver a process gets.
static BString
gl_environment()
{
	static const char* const kVariables[] = {
		"LIBGL_ALWAYS_SOFTWARE",
		"GALLIUM_DRIVER",
		"MESA_LOADER_DRIVER_OVERRIDE",
		"__EGL_VENDOR_LIBRARY_FILENAMES",
		"__EGL_VENDOR_LIBRARY_DIRS",
		"VK_ICD_FILENAMES",
		"VK_DRIVER_FILES",
		"LIBRARY_PATH",
		"ADDON_PATH",
		NULL
	};
	BString environment;
	for (int32 i = 0; kVariables[i] != NULL; i++) {
		const char* value = getenv(kVariables[i]);
		if (value != NULL)
			environment << kVariables[i] << "=" << value << "\n";
	}
	return environment;
}


static status_t
settings_path(BPath& path)
{
	status_t status = PrefHandler::GetDefaultPath(path);
	if (status == B_OK)
		status = path.GetParent(&path);
	if (status == B_OK)
		status = path.Append(kSettingsName);
	return status;
}


//! Called with sLock held.
static void
remember(bool usable, const char* renderer)
{
	BString environment = gl_environment();
	if (sRemembered.GetBool("usable", !usable) == usable
		&& environment == sRemembered.GetString("environment", "")
		&& strcmp(renderer, sRemembered.GetString("renderer", "")) == 0
		&& (usable || llabs(sRemembered.GetInt64("boot time", 0)
			- boot_time()) < kSameBootSlack)) {
		return;
	}

	sRemembered.MakeEmpty();
	sRemembered.AddBool("usable", usable);
	sRemembered.AddString("renderer", renderer);
	sRemembered.AddInt64("boot time", boot_time());
	sRemembered.AddString("environment", environment);

	BPath path;
	if (settings_path(path) != B_OK)
		return;
	// written whole, then moved over the old one: other Terminals read it
	BString temporary;
	temporary.SetToFormat("%s.%" B_PRId32, path.Path(),
		(int32)getpid());
	BFile file(temporary.String(), B_WRITE_ONLY | B_CREATE_FILE
		| B_ERASE_FILE);
	if (file.InitCheck() != B_OK || sRemembered.Flatten(&file) != B_OK) {
		unlink(temporary.String());
		return;
	}
	file.Unset();
	if (rename(temporary.String(), path.Path()) != 0)
		unlink(temporary.String());
}


//! Next to the application, or in the add-on directories.
static bool
find_add_on(BPath& _path)
{
	app_info info;
	BPath path;
	if (be_app != NULL && be_app->GetAppInfo(&info) == B_OK
		&& path.SetTo(&info.ref) == B_OK && path.GetParent(&path) == B_OK
		&& path.Append(kAddOnName) == B_OK && BEntry(path.Path()).Exists()) {
		_path = path;
		return true;
	}

	const directory_which kDirectories[] = {
		B_USER_NONPACKAGED_ADDONS_DIRECTORY,
		B_USER_ADDONS_DIRECTORY,
		B_SYSTEM_NONPACKAGED_ADDONS_DIRECTORY,
		B_SYSTEM_ADDONS_DIRECTORY
	};
	for (size_t i = 0; i < B_COUNT_OF(kDirectories); i++) {
		if (find_directory(kDirectories[i], &path) != B_OK
			|| path.Append("Terminal") != B_OK
			|| path.Append(kAddOnName) != B_OK
			|| !BEntry(path.Path()).Exists()) {
			continue;
		}
		_path = path;
		return true;
	}
	return false;
}


//! Called with sLock held.
static bool
load_add_on()
{
	if (sCreate != NULL)
		return true;

	BPath path;
	if (!find_add_on(path))
		return false;
	sAddOn = load_add_on(path.Path());
	if (sAddOn < 0)
		return false;
	if (get_image_symbol(sAddOn, TERMINAL_RENDERER_ENTRY, B_SYMBOL_TYPE_TEXT,
			(void**)&sCreate) != B_OK) {
		unload_add_on(sAddOn);
		sAddOn = -1;
		sCreate = NULL;
		return false;
	}
	return true;
}


/*!	Gives the add-on, libGL and what they brought along back, when no
	renderer of it is in use. Called with sLock held.
*/
static void
unload_add_on()
{
	if (sAddOn < 0 || sRendererInUse)
		return;
	unload_add_on(sAddOn);
	sAddOn = -1;
	sCreate = NULL;
}


// #pragma mark - the check in a helper process


struct CheckInfo {
	pid_t	process;
	int		output;
};


//! Called with sLock held.
static void
check_done(bool usable, const char* renderer)
{
	if (sState != OPENGL_CHECKING)
		return;
	if (statistics()) {
		fprintf(stderr, "Terminal: OpenGL check: %s: %s\n", renderer,
			usable ? "used" : "not used");
	}
	remember(usable, renderer);
	sState = usable ? OPENGL_USABLE : OPENGL_UNUSABLE;
	if (usable)
		atomic_add(&sGeneration, 1);
}


static status_t
check_thread(void* data)
{
	CheckInfo* check = (CheckInfo*)data;

	BString answer;
	bigtime_t deadline = system_time() + kCheckTimeout;
	bool timedOut = true;
	while (answer.Length() < 1024) {
		bigtime_t left = deadline - system_time();
		if (left <= 0)
			break;
		struct pollfd descriptor = { check->output, POLLIN, 0 };
		int ready = poll(&descriptor, 1, (int)(left / 1000) + 1);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0)
			break;
		char buffer[256];
		ssize_t bytes = read(check->output, buffer, sizeof(buffer));
		if (bytes < 0 && errno == EINTR)
			continue;
		if (bytes <= 0) {
			// the helper is gone
			timedOut = false;
			break;
		}
		answer.Append(buffer, bytes);
	}
	close(check->output);
	if (timedOut)
		kill(check->process, SIGKILL);
	int status;
	while (waitpid(check->process, &status, 0) < 0 && errno == EINTR)
		;

	// "usable", "software" or "error", a tab, and the renderer or the error
	bool usable = answer.StartsWith("usable\t");
	BString renderer;
	int32 tab = answer.FindFirst('\t');
	if (tab >= 0) {
		answer.CopyInto(renderer, tab + 1, answer.Length() - tab - 1);
		renderer.RemoveAll("\n");
	} else
		renderer = timedOut ? "no answer" : "the check failed";

	BAutolock locker(sLock);
	check_done(usable, renderer.String());
	delete check;
	return B_OK;
}


//! Called with sLock held.
static status_t
start_check()
{
	// only Terminal itself can be the helper (not an application that shows
	// a TermView replicant)
	app_info info;
	BPath path;
	if (be_app == NULL || be_app->GetAppInfo(&info) != B_OK
		|| strcasecmp(info.signature, TERM_SIGNATURE) != 0
		|| path.SetTo(&info.ref) != B_OK) {
		return B_ERROR;
	}

	int pipeFDs[2];
	if (pipe(pipeFDs) != 0)
		return errno;

	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_adddup2(&actions, pipeFDs[1], STDOUT_FILENO);
	posix_spawn_file_actions_addclose(&actions, pipeFDs[0]);
	posix_spawn_file_actions_addclose(&actions, pipeFDs[1]);
	char* argv[] = { (char*)path.Path(), (char*)kProbeArgument, NULL };
	pid_t process;
	int error = posix_spawn(&process, path.Path(), &actions, NULL, argv,
		environ);
	posix_spawn_file_actions_destroy(&actions);
	close(pipeFDs[1]);
	if (error != 0) {
		close(pipeFDs[0]);
		return error;
	}

	CheckInfo* check = new(std::nothrow) CheckInfo;
	thread_id thread = check != NULL ? spawn_thread(&check_thread,
		"OpenGL check", B_LOW_PRIORITY, check) : B_NO_MEMORY;
	if (thread < 0) {
		delete check;
		kill(process, SIGKILL);
		close(pipeFDs[0]);
		waitpid(process, NULL, 0);
		return thread;
	}
	check->process = process;
	check->output = pipeFDs[0];
	resume_thread(thread);
	return B_OK;
}


// #pragma mark - the decision


//! Called with sLock held.
static void
decide()
{
	BString choice = getenv("TERMINAL_RENDERER");
	if (choice.IsEmpty() && PrefHandler::Default() != NULL) {
		const char* setting = PrefHandler::Default()->getString("Renderer");
		if (setting != NULL)
			choice = setting;
	}
	if (choice == "software") {
		sState = OPENGL_UNUSABLE;
		return;
	}
	if (choice == "opengl") {
		sState = OPENGL_FORCED;
		return;
	}

	BPath addOnPath;
	if (!find_add_on(addOnPath)) {
		// an image without OpenGL
		sState = OPENGL_UNUSABLE;
		return;
	}

	BPath path;
	BFile file;
	if (settings_path(path) == B_OK
		&& file.SetTo(path.Path(), B_READ_ONLY) == B_OK
		&& sRemembered.Unflatten(&file) == B_OK
		&& gl_environment() == sRemembered.GetString("environment", "")) {
		const char* renderer = sRemembered.GetString("renderer", "");
		if (sRemembered.GetBool("usable", false)) {
			// checked again when the renderer is made
			sState = OPENGL_USABLE;
			return;
		}
		bigtime_t bootTime = sRemembered.GetInt64("boot time", 0);
		if (llabs(bootTime - boot_time()) < kSameBootSlack) {
			if (statistics()) {
				fprintf(stderr, "Terminal: OpenGL: %s: not used (checked in "
					"this boot)\n", renderer);
			}
			sState = OPENGL_UNUSABLE;
			return;
		}
	} else
		sRemembered.MakeEmpty();

	if (start_check() == B_OK) {
		sState = OPENGL_CHECKING;
		return;
	}

	// no helper: find out here, as Terminal always did
	sState = OPENGL_USABLE;
}


/*static*/ TermRenderer*
OpenGLLoader::CreateRenderer(bool& _choose)
{
	BAutolock locker(sLock);
	if (sState == OPENGL_UNDECIDED)
		decide();
	if (sState != OPENGL_USABLE && sState != OPENGL_FORCED)
		return NULL;

	bool forced = sState == OPENGL_FORCED;
	if (!load_add_on()) {
		sState = OPENGL_UNUSABLE;
		return NULL;
	}

	const char* error = NULL;
	TermRenderer* renderer = sCreate(&error);
	if (renderer == NULL) {
		if (error == NULL)
			error = "unknown error";
		fprintf(stderr, "Terminal: no OpenGL renderer: %s\n", error);
		if (sRendererInUse) {
			// the other views keep theirs
			return NULL;
		}
		if (!forced)
			remember(false, error);
		sState = OPENGL_UNUSABLE;
		unload_add_on();
		return NULL;
	}

	BString name = renderer->Name();
	if (!forced && is_software_renderer(name.String())) {
		// the GPU went away since it was remembered
		if (statistics())
			fprintf(stderr, "Terminal: %s: not used\n", name.String());
		delete renderer;
		remember(false, name.String());
		sState = OPENGL_UNUSABLE;
		unload_add_on();
		return NULL;
	}

	if (!forced)
		remember(true, name.String());
	sRendererInUse = true;
	_choose = !forced;
	return renderer;
}


/*static*/ int32
OpenGLLoader::Generation()
{
	return atomic_get(&sGeneration);
}


/*static*/ bool
OpenGLLoader::IsProbe(int argc, char** argv)
{
	return argc == 2 && strcmp(argv[1], kProbeArgument) == 0;
}


/*!	The helper: makes the renderer once and tells the Terminal that started
	it what it got, on standard output.
*/
/*static*/ int
OpenGLLoader::Probe()
{
	// A GL stack that crashes takes the helper with it, not Terminal, and
	// without the debugger's alert: Terminal takes that as "no OpenGL".
	disable_debugger(1);

	// The answer goes out on what is standard output now. The GL libraries
	// print to standard output as well (the OpenGL kit lists every add-on
	// it loads, Gallium the driver it picked), which would come first and
	// make a GPU look like no answer: they get /dev/null instead.
	int answerFD = dup(STDOUT_FILENO);
	int nullFD = open("/dev/null", O_WRONLY);
	if (answerFD < 0 || nullFD < 0)
		return 1;
	fflush(stdout);
	dup2(nullFD, STDOUT_FILENO);
	close(nullFD);

	// app_server, and so the GL stacks, expect an application; one with
	// Terminal's signature shows as part of it in the Deskbar
	BApplication application(TERM_SIGNATURE);

	BString answer = "error\tno OpenGL add-on";
	if (load_add_on()) {
		const char* error = NULL;
		TermRenderer* renderer = sCreate(&error);
		if (renderer == NULL) {
			answer.SetToFormat("error\t%s",
				error != NULL ? error : "unknown error");
		} else {
			answer.SetToFormat("%s\t%s",
				is_software_renderer(renderer->Name()) ? "software" : "usable",
				renderer->Name());
		}
	}
	answer << "\n";
	write(answerFD, answer.String(), answer.Length());

	// Without tearing the GL stack down: not all of them survive that
	// (Zink asserts in its exit handler), and the process ends anyway.
	_exit(0);
	return 0;
}
