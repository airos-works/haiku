/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _SYSTEM_SPAWN_DEFS_H
#define _SYSTEM_SPAWN_DEFS_H


#include <signal.h>
#include <sys/types.h>

#include <SupportDefs.h>


/*!	What posix_spawn() tells the kernel (_kern_spawn_team()).

	The new team has what a fork()ed one has, except for a copy of the parent's
	memory. Its main thread does in the kernel what is asked for here, in this
	order: signals, session, process group, file actions; and then executes the
	program like exec() does.
*/


/* spawn_team_info::flags */
enum {
	SPAWN_SET_PROCESS_GROUP		= 0x01,
	SPAWN_NEW_SESSION			= 0x02,
	SPAWN_SET_SIGNAL_MASK		= 0x04,
	SPAWN_WAIT_TILL_LOADED		= 0x08
		/* Return only when the runtime loader has loaded the program and its
		   libraries, with an error if it could not, instead of when exec()
		   has succeeded. */
};

/* spawn_file_action::type */
enum {
	SPAWN_ACTION_OPEN			= 0,
	SPAWN_ACTION_CLOSE			= 1,
	SPAWN_ACTION_DUP2			= 2,
	SPAWN_ACTION_CHDIR			= 3,
	SPAWN_ACTION_FCHDIR			= 4
};

struct spawn_file_action {
	uint32		type;
	int32		fd;				/* OPEN, CLOSE, FCHDIR; DUP2: the new one */
	int32		source_fd;		/* DUP2 */
	int32		open_mode;		/* OPEN */
	uint32		permissions;	/* OPEN, after the umask */
	uint32		path;			/* OPEN, CHDIR: offset in the paths */
};

struct spawn_team_info {
	uint32		flags;
	pid_t		process_group;
	sigset_t	signal_mask;
	sigset_t	default_signals;	/* get their default action */
	mode_t		umask;
	status_t	exec_error;
		/* If not B_OK, the program cannot be executed, as the caller has found
		   out: only do what comes before, and then fail with this error. */

	uint32		action_count;
	uint32		paths_size;
	const struct spawn_file_action*	actions;
	const char*	paths;				/* null-terminated */
};

/* With more than that, use fork(). */
#define MAX_SPAWN_ACTIONS		4096
#define MAX_SPAWN_PATHS_SIZE	(256 * 1024)


#endif	/* _SYSTEM_SPAWN_DEFS_H */
