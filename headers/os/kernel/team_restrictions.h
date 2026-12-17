/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _TEAM_RESTRICTIONS_H
#define _TEAM_RESTRICTIONS_H


/*!	air/OS: restrictions a team places on itself, in the spirit of OpenBSD's
	pledge() and unveil(). See docs/airos/TEAM-RESTRICTIONS.md.

	A team calls restrict_team() once it has loaded what it needs. From then
	on the kernel refuses what the flags name. Restrictions only ever get
	stricter: a later call can add flags and narrow the lists, never widen
	them. They stay across exec() and teams the restricted team creates
	inherit them. Only the team itself can restrict itself.

	Not available on stock Haiku: look restrict_team() up with dlsym() if the
	program must also run there.
*/


#include <OS.h>


/* what a team gives up (team_restrictions::flags) */
enum {
	B_TEAM_RESTRICT_FILES		= 0x0001,
		/* the file system outside team_restrictions::paths: opening,
		   creating, removing, renaming, stat(), access(), mounting, queries
		   and indices; open file descriptors keep working */
	B_TEAM_RESTRICT_LOAD_IMAGE	= 0x0002,	/* load_image(), posix_spawn() */
	B_TEAM_RESTRICT_EXEC		= 0x0004,	/* exec*() */
	B_TEAM_RESTRICT_FORK		= 0x0008,	/* fork() */
	B_TEAM_RESTRICT_SOCKETS		= 0x0010,
		/* socket(); socketpair() and the sockets the team has stay */
	B_TEAM_RESTRICT_PORTS		= 0x0020,
		/* writing ports, send_data() and kernel notifications (node
		   monitor, live queries, system and disk watching) only to the
		   team itself, its parent and team_restrictions::teams; reading,
		   closing, deleting and giving away only the ports it owns or
		   made (a reply port lent to a server stays usable) */
	B_TEAM_RESTRICT_AREAS		= 0x0040,
		/* clone_area() and transfer_area() only with the team itself, its
		   parent and team_restrictions::teams */
	B_TEAM_RESTRICT_DEBUG		= 0x0080,
		/* debugging other teams, installing the default debugger */
	B_TEAM_RESTRICT_SIGNALS		= 0x0100,
		/* signals, kill_team(), and kill, suspend, resume, priority and
		   affinity of threads, other than of the team itself and the teams
		   it created */

	B_TEAM_RESTRICT_ALL			= 0x01ff
};

/* not a restriction: the kernel writes what it refuses the team to the system
   log, to find out what a program still needs */
#define B_TEAM_RESTRICT_LOG_DENIALS	0x80000000U

/* team_restricted_path::access */
enum {
	B_TEAM_RESTRICT_PATH_READ	= 0x01,
		/* open for reading, read directories, links and attributes, stat */
	B_TEAM_RESTRICT_PATH_WRITE	= 0x02
		/* open for writing, create, remove, rename, change attributes and
		   stat data */
};

typedef struct team_restricted_path {
	const char*	path;		/* a directory (and all below it) or a file */
	uint32		access;		/* B_TEAM_RESTRICT_PATH_* */
} team_restricted_path;

typedef struct team_restrictions {
	uint32						flags;		/* B_TEAM_RESTRICT_* */
	const team_restricted_path*	paths;
		/* with B_TEAM_RESTRICT_FILES: what stays reachable. Paths that do
		   not exist are skipped. NULL keeps the list set before. */
	uint32						path_count;
	const team_id*				teams;
		/* with B_TEAM_RESTRICT_PORTS or _AREAS: teams the team may still
		   talk to besides itself and its parent. NULL keeps the list set
		   before. */
	uint32						team_count;
} team_restrictions;


#ifdef __cplusplus
extern "C" {
#endif

status_t	restrict_team(const team_restrictions* restrictions);
status_t	get_team_restrictions(team_id team, uint32* _flags);

#ifdef __cplusplus
}
#endif


#endif	/* _TEAM_RESTRICTIONS_H */
