/*
 * Copyright 2017-2019, Jérôme Duval, jerome.duval@gmail.com
 * Distributed under the terms of the MIT License.
 */


#include <spawn.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libroot_private.h>
#include <signal_defs.h>
#include <spawn_defs.h>
#include <syscalls.h>
#include <umask.h>


enum action_type {
	file_action_open,
	file_action_close,
	file_action_dup2,
	file_action_chdir,
	file_action_fchdir
};

struct _file_action {
	enum action_type type;
	int fd;
	union {
		struct {
			char* path;
			int	oflag;
			mode_t mode;
		} open_action;
		struct {
			int srcfd;
		} dup2_action;
		struct {
			char* path;
		} chdir_action;
	} action;
};

struct _posix_spawnattr {
	short	flags;
	pid_t	pgroup;
	sigset_t	sigdefault;
	sigset_t	sigmask;
};

struct _posix_spawn_file_actions {
	int		size;
	int		count;
	_file_action *actions;
};


static int
posix_spawn_file_actions_extend(struct _posix_spawn_file_actions *actions)
{
	int newsize = actions->size + 4;
	void *newactions = realloc(actions->actions,
		newsize * sizeof(struct _file_action));
	if (newactions == NULL)
		return ENOMEM;
	actions->actions = (struct _file_action*)newactions;
	actions->size = newsize;
	return 0;
}


int
posix_spawn_file_actions_init(posix_spawn_file_actions_t *_file_actions)
{
	posix_spawn_file_actions_t actions = (posix_spawn_file_actions_t)malloc(
		sizeof(struct _posix_spawn_file_actions));

	if (actions == NULL)
		return ENOMEM;

	memset(actions, 0, sizeof(*actions));
	*_file_actions = actions;

	return 0;
}


int
posix_spawn_file_actions_destroy(posix_spawn_file_actions_t *_actions)
{
	struct _posix_spawn_file_actions* actions = _actions != NULL ? *_actions : NULL;

	if (actions == NULL)
		return EINVAL;

	for (int i = 0; i < actions->count; i++) {
		struct _file_action *action = &actions->actions[i];

		if (action->type == file_action_open)
			free(action->action.open_action.path);
		else if (action->type == file_action_chdir)
			free(action->action.chdir_action.path);
	}

	free(actions->actions);
	free(actions);

	return 0;
}


int
posix_spawn_file_actions_addopen(posix_spawn_file_actions_t *_actions,
	int fildes, const char *path, int oflag, mode_t mode)
{
	struct _posix_spawn_file_actions* actions = _actions != NULL ? *_actions : NULL;

	if (actions == NULL)
		return EINVAL;

	if (fildes < 0 || fildes >= sysconf(_SC_OPEN_MAX))
		return EBADF;

	char* npath = strdup(path);
	if (npath == NULL)
		return ENOMEM;
	if (actions->count == actions->size
		&& posix_spawn_file_actions_extend(actions) != 0) {
		free(npath);
		return ENOMEM;
	}

	struct _file_action *action = &actions->actions[actions->count];
	action->type = file_action_open;
	action->fd = fildes;
	action->action.open_action.path = npath;
	action->action.open_action.oflag = oflag;
	action->action.open_action.mode = mode;
	actions->count++;
	return 0;
}


int
posix_spawn_file_actions_addclose(posix_spawn_file_actions_t *_actions,
	int fildes)
{
	struct _posix_spawn_file_actions* actions = _actions != NULL ? *_actions : NULL;

	if (actions == NULL)
		return EINVAL;

	if (fildes < 0 || fildes >= sysconf(_SC_OPEN_MAX))
		return EBADF;

	if (actions->count == actions->size
		&& posix_spawn_file_actions_extend(actions) != 0) {
		return ENOMEM;
	}

	struct _file_action *action = &actions->actions[actions->count];
	action->type = file_action_close;
	action->fd = fildes;
	actions->count++;
	return 0;
}


int
posix_spawn_file_actions_adddup2(posix_spawn_file_actions_t *_actions,
	int fildes, int newfildes)
{
	struct _posix_spawn_file_actions* actions = _actions != NULL ? *_actions : NULL;

	if (actions == NULL)
		return EINVAL;

	const long maxFDs = sysconf(_SC_OPEN_MAX);
	if (fildes < 0 || fildes >= maxFDs || newfildes < 0 || newfildes >= maxFDs)
		return EBADF;

	if (actions->count == actions->size
		&& posix_spawn_file_actions_extend(actions) != 0) {
		return ENOMEM;
	}

	struct _file_action *action = &actions->actions[actions->count];
	action->type = file_action_dup2;
	action->fd = newfildes;
	action->action.dup2_action.srcfd = fildes;
	actions->count++;
	return 0;
}


extern "C" int
posix_spawn_file_actions_addchdir(posix_spawn_file_actions_t *_actions,
	const char *path)
{
	struct _posix_spawn_file_actions* actions = _actions != NULL ? *_actions : NULL;

	if (actions == NULL)
		return EINVAL;

	char* npath = strdup(path);
	if (npath == NULL)
		return ENOMEM;
	if (actions->count == actions->size
		&& posix_spawn_file_actions_extend(actions) != 0) {
		free(npath);
		return ENOMEM;
	}

	struct _file_action *action = &actions->actions[actions->count];
	action->type = file_action_chdir;
	action->fd = -1;
	action->action.chdir_action.path = npath;
	actions->count++;
	return 0;
}


extern "C" int
posix_spawn_file_actions_addfchdir(posix_spawn_file_actions_t *_actions,
	int fildes)
{
	struct _posix_spawn_file_actions* actions = _actions != NULL ? *_actions : NULL;

	if (actions == NULL)
		return EINVAL;

	if (fildes < 0 || fildes >= sysconf(_SC_OPEN_MAX))
		return EBADF;

	if (actions->count == actions->size
		&& posix_spawn_file_actions_extend(actions) != 0) {
		return ENOMEM;
	}

	struct _file_action *action = &actions->actions[actions->count];
	action->type = file_action_fchdir;
	action->fd = fildes;
	actions->count++;
	return 0;
}


int
posix_spawnattr_init(posix_spawnattr_t *_attr)
{
	posix_spawnattr_t attr = (posix_spawnattr_t)malloc(
		sizeof(struct _posix_spawnattr));

	if (attr == NULL)
		return ENOMEM;

	memset(attr, 0, sizeof(*attr));
	*_attr = attr;

	return 0;
}


int
posix_spawnattr_destroy(posix_spawnattr_t *_attr)
{
	struct _posix_spawnattr* attr = _attr != NULL ? *_attr : NULL;

	if (attr == NULL)
		return EINVAL;

	free(attr);

	return 0;
}


int
posix_spawnattr_getflags(const posix_spawnattr_t *_attr, short *flags)
{
	struct _posix_spawnattr *attr;

	if (_attr == NULL || (attr = *_attr) == NULL || flags == NULL)
		return EINVAL;

	*flags = attr->flags;

	return 0;
}


int
posix_spawnattr_setflags(posix_spawnattr_t *_attr, short flags)
{
	struct _posix_spawnattr *attr;

	if (_attr == NULL || (attr = *_attr) == NULL)
		return EINVAL;

	if ((flags & ~(POSIX_SPAWN_RESETIDS | POSIX_SPAWN_SETPGROUP
			| POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK
			| POSIX_SPAWN_SETSID)) != 0) {
		return EINVAL;
	}

	attr->flags = flags;

	return 0;
}


int
posix_spawnattr_getpgroup(const posix_spawnattr_t *_attr, pid_t *pgroup)
{
	struct _posix_spawnattr *attr;

	if (_attr == NULL || (attr = *_attr) == NULL || pgroup == NULL)
		return EINVAL;

	*pgroup = attr->pgroup;

	return 0;
}


int
posix_spawnattr_setpgroup(posix_spawnattr_t *_attr, pid_t pgroup)
{
	struct _posix_spawnattr *attr;

	if (_attr == NULL || (attr = *_attr) == NULL)
		return EINVAL;

	attr->pgroup = pgroup;

	return 0;
}


int
posix_spawnattr_getsigdefault(const posix_spawnattr_t *_attr, sigset_t *sigdefault)
{
	struct _posix_spawnattr *attr;

	if (_attr == NULL || (attr = *_attr) == NULL || sigdefault == NULL)
		return EINVAL;

	memcpy(sigdefault, &attr->sigdefault, sizeof(sigset_t));

	return 0;
}


int
posix_spawnattr_setsigdefault(posix_spawnattr_t *_attr,
	const sigset_t *sigdefault)
{
	struct _posix_spawnattr *attr;

	if (_attr == NULL || (attr = *_attr) == NULL || sigdefault == NULL)
		return EINVAL;

	memcpy(&attr->sigdefault, sigdefault, sizeof(sigset_t));

	return 0;
}


int
posix_spawnattr_getsigmask(const posix_spawnattr_t *_attr, sigset_t *sigmask)
{
	struct _posix_spawnattr *attr;

	if (_attr == NULL || (attr = *_attr) == NULL || sigmask == NULL)
		return EINVAL;

	memcpy(sigmask, &attr->sigmask, sizeof(sigset_t));

	return 0;
}


int
posix_spawnattr_setsigmask(posix_spawnattr_t *_attr, const sigset_t *sigmask)
{
	struct _posix_spawnattr *attr;

	if (_attr == NULL || (attr = *_attr) == NULL || sigmask == NULL)
		return EINVAL;

	memcpy(&attr->sigmask, sigmask, sizeof(sigset_t));

	return 0;
}


static int
process_spawnattr(const posix_spawnattr_t *_attr)
{
	if (_attr == NULL)
		return 0;

	struct _posix_spawnattr *attr = *_attr;
	if (attr == NULL)
		return EINVAL;

	if ((attr->flags & POSIX_SPAWN_SETSIGMASK) != 0)
		sigprocmask(SIG_SETMASK, &attr->sigmask, NULL);

	if ((attr->flags & POSIX_SPAWN_SETSIGDEF) != 0) {
		struct sigaction action;
		action.sa_handler = SIG_DFL;
		action.sa_flags = 0;
		action.sa_userdata = NULL;
		sigemptyset(&action.sa_mask);
		for (int i = 1; i <= MAX_SIGNAL_NUMBER; i++) {
			// sigaction() rejects these, and they are always at SIG_DFL
			if (i == SIGKILL || i == SIGKILLTHR || i == SIGSTOP)
				continue;
			if (sigismember(&attr->sigdefault, i) == 1
				&& sigaction(i, &action, NULL) != 0) {
				return errno;
			}
		}
	}

	if ((attr->flags & POSIX_SPAWN_RESETIDS) != 0) {
		if (setegid(getgid()) != 0)
			return errno;
		if (seteuid(getuid()) != 0)
			return errno;
	}

	if ((attr->flags & POSIX_SPAWN_SETSID) != 0) {
		if (setsid() < 0)
			return errno;
	}

	if ((attr->flags & POSIX_SPAWN_SETPGROUP) != 0) {
		if (setpgid(0, attr->pgroup) != 0)
			return errno;
	}

	return 0;
}


static int
process_file_actions(const posix_spawn_file_actions_t *_actions, int *errfd)
{
	if (_actions == NULL)
		return 0;

	struct _posix_spawn_file_actions* actions = *_actions;
	if (actions == NULL)
		return EINVAL;

	for (int i = 0; i < actions->count; i++) {
		struct _file_action *action = &actions->actions[i];

		if (action->fd == *errfd || (action->type == file_action_dup2
				&& action->action.dup2_action.srcfd == *errfd)) {
			int newfd = dup(action->fd);
			if (newfd == -1)
				return errno;
			close(action->fd);
			fcntl(newfd, F_SETFD, FD_CLOEXEC);
			*errfd = newfd;
		}

		if (action->type == file_action_close) {
			// not an error, if it is not open
			close(action->fd);
		} else if (action->type == file_action_open) {
			// what was open there is closed first (POSIX)
			close(action->fd);

			const int flags = action->action.open_action.oflag;
			int fd;
			do {
				fd = open(action->action.open_action.path, flags,
					action->action.open_action.mode);
			} while (fd == -1 && errno == EINTR);
			if (fd == -1)
				return errno;
			if (fd != action->fd) {
				if (dup3(fd, action->fd, flags & (O_CLOEXEC | O_CLOFORK)) == -1)
					return errno;
				close(fd);
			}
		} else if (action->type == file_action_dup2) {
			if (action->action.dup2_action.srcfd == action->fd) {
				// dup2() would do nothing, but here the program shall get it
				if (fcntl(action->fd, F_SETFD, 0) != 0)
					return errno;
			} else if (dup2(action->action.dup2_action.srcfd, action->fd) == -1)
				return errno;
		} else if (action->type == file_action_chdir) {
			if (chdir(action->action.chdir_action.path) == -1)
				return errno;
		} else if (action->type == file_action_fchdir) {
			if (fchdir(action->fd) == -1)
				return errno;
		}
	}

	return 0;
}


/*!	Reaps the child \a pid that reported an error and exits right after it.
	Waiting without WNOHANG makes sure it does not stay a zombie: the caller
	gets the error, and nobody else knows about the child.
*/
static void
reap_failed_child(pid_t pid)
{
	// fails with ECHILD if SIGCHLD is ignored or another thread reaped it
	while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
		;
}


static int
spawn_using_fork(pid_t *_pid, const char *path,
	const posix_spawn_file_actions_t *actions,
	const posix_spawnattr_t *attrp, char *const argv[], char *const envp[],
	bool envpath)
{
	int err = 0;
	int fds[2];
	pid_t pid;

	if (pipe2(fds, O_CLOEXEC) != 0)
		return errno;
	pid = vfork();
	if (pid == -1)
		goto fail;

	if (pid != 0) {
		// parent
		if (_pid != NULL)
			*_pid = pid;
		close(fds[1]);
		// a signal must not hide the child's exec error
		while (read(fds[0], &err, sizeof(err)) < 0 && errno == EINTR)
			;
		if (err != 0)
			reap_failed_child(pid);
		close(fds[0]);
		return err;
	}

	// child
	close(fds[0]);

	err = process_spawnattr(attrp);
	if (err == 0)
		err = process_file_actions(actions, &fds[1]);
	if (err != 0)
		goto fail_child;

	if (envpath)
		execvpe(path, argv, envp != NULL ? envp : environ);
	else
		execve(path, argv, envp != NULL ? envp : environ);

	err = errno;

fail_child:
	write(fds[1], &err, sizeof(err));
	close(fds[1]);
	_exit(127);

fail:
	err = errno;
	close(fds[0]);
	close(fds[1]);
	return err;
}


static int
spawn_using_load_image(pid_t *_pid, const char *_path,
	char *const argv[], char *const envp[], bool envpath)
{
	const char* path;
	// if envpath is specified but the path contains '/', don't search PATH
	if (!envpath || strchr(_path, '/') != NULL) {
		path = _path;
	} else {
		char* buffer = (char*)alloca(B_PATH_NAME_LENGTH);
		status_t status = __look_up_in_path(_path, NULL, buffer);
		if (status != B_OK)
			return status;
		path = buffer;
	}

	// count arguments
	int32 argCount = 0;
	while (argv[argCount] != NULL)
		argCount++;

	thread_id thread = __load_image_at_path(path, argCount, (const char**)argv,
		(const char**)(envp != NULL ? envp : environ));
	if (thread < 0)
		return thread;

	if (_pid != NULL)
		*_pid = thread;
	return resume_thread(thread);
}


/*!	Finds out in which directory the program will be executed.
	\return \c false, if that cannot be told in advance. Otherwise \a buffer is
		what this team has to prepend to a relative path, or empty.
*/
static bool
get_spawn_directory(const struct _posix_spawn_file_actions* actions,
	char* buffer, size_t bufferSize)
{
	bool known = true;
	buffer[0] = '\0';

	for (int i = 0; actions != NULL && i < actions->count; i++) {
		const struct _file_action* action = &actions->actions[i];
		if (action->type == file_action_fchdir) {
			known = false;
		} else if (action->type == file_action_chdir) {
			const char* path = action->action.chdir_action.path;
			if (path[0] == '/') {
				known = true;
				buffer[0] = '\0';
			} else if (buffer[0] != '\0'
				&& strlcat(buffer, "/", bufferSize) >= bufferSize) {
				return false;
			}
			if (strlcat(buffer, path, bufferSize) >= bufferSize)
				return false;
		}
	}

	return known;
}


/*!	Copies the actions into the form the kernel wants.
	\return \c false, if there is no memory, or if there are too many of them.
*/
static bool
copy_file_actions(const struct _posix_spawn_file_actions* actions,
	struct spawn_team_info& info)
{
	if (actions == NULL || actions->count == 0)
		return true;

	size_t pathsSize = 0;
	for (int i = 0; i < actions->count; i++) {
		const struct _file_action* action = &actions->actions[i];
		if (action->type == file_action_open)
			pathsSize += strlen(action->action.open_action.path) + 1;
		else if (action->type == file_action_chdir)
			pathsSize += strlen(action->action.chdir_action.path) + 1;
	}

	if (actions->count > MAX_SPAWN_ACTIONS || pathsSize > MAX_SPAWN_PATHS_SIZE)
		return false;

	const size_t actionsSize
		= actions->count * sizeof(struct spawn_file_action);
	struct spawn_file_action* target
		= (struct spawn_file_action*)calloc(1, actionsSize + pathsSize);
	if (target == NULL)
		return false;
	char* paths = (char*)target + actionsSize;

	info.action_count = actions->count;
	info.actions = target;
	info.paths = paths;

	for (int i = 0; i < actions->count; i++, target++) {
		const struct _file_action* action = &actions->actions[i];
		const char* path = NULL;
		target->fd = action->fd;

		switch (action->type) {
			case file_action_open:
				target->type = SPAWN_ACTION_OPEN;
				target->open_mode = action->action.open_action.oflag;
				target->permissions
					= action->action.open_action.mode & ~__gUmask;
				path = action->action.open_action.path;
				break;
			case file_action_close:
				target->type = SPAWN_ACTION_CLOSE;
				break;
			case file_action_dup2:
				target->type = SPAWN_ACTION_DUP2;
				target->source_fd = action->action.dup2_action.srcfd;
				break;
			case file_action_chdir:
				target->type = SPAWN_ACTION_CHDIR;
				path = action->action.chdir_action.path;
				break;
			case file_action_fchdir:
				target->type = SPAWN_ACTION_FCHDIR;
				break;
		}

		if (path != NULL) {
			target->path = info.paths_size;
			strcpy(paths + info.paths_size, path);
			info.paths_size += strlen(path) + 1;
		}
	}

	return true;
}


/*!	Copies \c environ, as another thread may change it any time. */
static char**
copy_environ()
{
	__env_before_fork();

	size_t count = 0;
	size_t size = sizeof(char*);
	while (environ != NULL && environ[count] != NULL)
		size += sizeof(char*) + strlen(environ[count++]) + 1;

	char** copy = (char**)malloc(size);
	if (copy != NULL) {
		char* string = (char*)(copy + count + 1);
		for (size_t i = 0; i < count; i++) {
			copy[i] = string;
			string = stpcpy(string, environ[i]) + 1;
		}
		copy[count] = NULL;
	}

	__env_after_fork_parent();
	return copy;
}


/*!	Has the kernel do everything, without a copy of this team's memory, which
	the threads of this team would have to pay for: they get a page fault for
	each page they write to after a fork().
	\return \c false, if nothing was done, as this can't be done in this way.
*/
static bool
spawn_using_kernel(pid_t* _pid, const char* path,
	const struct _posix_spawn_file_actions* actions,
	const struct _posix_spawnattr* attributes, char* const argv[],
	char* const envp[], bool envpath, int& _error)
{
	const int flags = attributes != NULL ? attributes->flags : 0;
	const bool hasActions = actions != NULL && actions->count > 0;

	if (path == NULL || argv == NULL)
		return false;

	// The checks below are made with our IDs and our files.
	if ((flags & POSIX_SPAWN_RESETIDS) != 0
		&& (geteuid() != getuid() || getegid() != getgid())) {
		return false;
	}
	if (hasActions && strncmp(path, "/dev/", 5) == 0)
		return false;

	const bool searchPath = envpath && strchr(path, '/') == NULL;
	char directoryBuffer[B_PATH_NAME_LENGTH];
	const char* directory = NULL;
	if (path[0] != '/') {
		if (!get_spawn_directory(actions, directoryBuffer,
				sizeof(directoryBuffer))) {
			return false;
		}
		if (directoryBuffer[0] != '\0') {
			directory = directoryBuffer;
			if (!searchPath && strchr(path, '/') == NULL)
				return false;
		}
	}

	struct spawn_team_info info;
	memset(&info, 0, sizeof(info));
	info.umask = __gUmask;
	if ((flags & POSIX_SPAWN_SETSIGMASK) != 0) {
		info.flags |= SPAWN_SET_SIGNAL_MASK;
		info.signal_mask = attributes->sigmask;
	}
	if ((flags & POSIX_SPAWN_SETSIGDEF) != 0)
		info.default_signals = attributes->sigdefault;
	if ((flags & POSIX_SPAWN_SETSID) != 0)
		info.flags |= SPAWN_NEW_SESSION;
	if ((flags & POSIX_SPAWN_SETPGROUP) != 0) {
		info.flags |= SPAWN_SET_PROCESS_GROUP;
		info.process_group = attributes->pgroup;
	}
	if (!hasActions && flags == 0) {
		// The caller also gets to know when a library is missing.
		info.flags |= SPAWN_WAIT_TILL_LOADED;
	}

	// look for the program
	struct prepared_exec prepared;
	memset(&prepared, 0, offsetof(struct prepared_exec, invoker));
	status_t status = B_OK;
	char pathBuffer[B_PATH_NAME_LENGTH];
	if (searchPath) {
		status = __look_up_in_path(path, directory, pathBuffer);
		path = pathBuffer;
	}

	if (status == B_OK) {
		char** environment = NULL;
		if (envp == NULL || envp == environ) {
			environment = copy_environ();
			if (environment == NULL)
				return false;
			envp = environment;
		}

		status = __prepare_exec(path, directory, argv, envp, envpath,
			&prepared);
		free(environment);
	}

	if (status != B_OK) {
		if (!hasActions) {
			_error = status;
			return true;
		}

		// One of the actions may fail, or create a file, before the program is
		// executed.
		info.exec_error = status;
	}

	team_id team = -1;
	if (copy_file_actions(actions, info)) {
		status = _kern_spawn_team(prepared.path, prepared.flat_args,
			prepared.flat_args_size, prepared.arg_count, prepared.env_count,
			&info, sizeof(info), &team);
	}

	free((void*)info.actions);
	free(prepared.flat_args);

	if (team < 0)
		return false;

	if (team > 0) {
		status = B_OK;
		if (_pid != NULL)
			*_pid = team;
	}
	_error = status;
	return true;
}


static int
do_posix_spawn(pid_t *_pid, const char *path,
	const posix_spawn_file_actions_t *actions,
	const posix_spawnattr_t *attrp, char *const argv[], char *const envp[],
	bool envpath)
{
	int error;
	if (spawn_using_kernel(_pid, path, actions != NULL ? *actions : NULL,
			attrp != NULL ? *attrp : NULL, argv, envp, envpath, error)) {
		return error;
	}

	if ((actions == NULL || (*actions)->count == 0)
			&& (attrp == NULL || (*attrp)->flags == 0)) {
		return spawn_using_load_image(_pid, path, argv, envp, envpath);
	} else {
		return spawn_using_fork(_pid, path, actions, attrp, argv, envp,
			envpath);
	}
}


int
posix_spawn(pid_t *pid, const char *path,
	const posix_spawn_file_actions_t *file_actions,
	const posix_spawnattr_t *attrp, char *const argv[], char *const envp[])
{
	return do_posix_spawn(pid, path, file_actions, attrp, argv, envp, false);
}


int
posix_spawnp(pid_t *pid, const char *file,
	const posix_spawn_file_actions_t *file_actions,
	const posix_spawnattr_t *attrp, char *const argv[],
	char *const envp[])
{
	return do_posix_spawn(pid, file, file_actions, attrp, argv, envp, true);
}


B_DEFINE_WEAK_ALIAS(posix_spawn_file_actions_addchdir, posix_spawn_file_actions_addchdir_np);
B_DEFINE_WEAK_ALIAS(posix_spawn_file_actions_addfchdir, posix_spawn_file_actions_addfchdir_np);
