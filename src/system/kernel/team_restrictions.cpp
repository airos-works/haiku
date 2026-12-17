/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Restrictions a team places on itself (team_restrictions.h,
	docs/airos/TEAM-RESTRICTIONS.md): the set a team carries, its inheritance
	and the checks the other subsystems call. The file system part lives in
	vfs.cpp, the port part in port.cpp.
*/


#include <restrictions.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <new>

#include <AutoDeleter.h>

#include <fs/KPath.h>
#include <kernel.h>
#include <lock.h>
#include <smp.h>
#include <team.h>
#include <thread.h>
#include <thread_types.h>
#include <util/AutoLock.h>
#include <util/ThreadAutoLock.h>
#include <util/atomic.h>


static const uint32 kMaxRestrictedPaths = 256;
static const uint32 kMaxRestrictedTeams = 64;

static mutex sRestrictLock = MUTEX_INITIALIZER("team restrictions");
	// serializes restrict_team() calls, so that two threads of a team cannot
	// both build on the same set


TeamRestrictions::TeamRestrictions()
	:
	flags(0),
	teams(NULL),
	teamCount(0),
	nodes(NULL),
	nodeCount(0),
	previous(NULL)
{
}


TeamRestrictions::~TeamRestrictions()
{
	free(teams);
	free(nodes);
	if (previous != NULL)
		previous->ReleaseReference();
}


const TeamRestrictedNode*
TeamRestrictions::FindNode(dev_t device, ino_t node) const
{
	for (int32 i = 0; i < nodeCount; i++) {
		if (nodes[i].node == node && nodes[i].device == device)
			return &nodes[i];
	}
	return NULL;
}


bool
TeamRestrictions::HasTeam(team_id team) const
{
	for (int32 i = 0; i < teamCount; i++) {
		if (teams[i] == team)
			return true;
	}
	return false;
}


// #pragma mark - kernel private


TeamRestrictions*
team_current_restrictions(uint32 flags)
{
	Team* team = thread_get_current_thread()->team;
	if ((atomic_get(&team->restriction_flags) & flags) == 0)
		return NULL;

	// the set is published before the flags, and stays alive while the team
	// does
	return (TeamRestrictions*)atomic_pointer_get(&team->restrictions);
}


void
team_restriction_log(const char* format, ...)
{
	Thread* thread = thread_get_current_thread();
	Team* team = thread->team;
	if ((atomic_get(&team->restriction_flags)
			& B_TEAM_RESTRICT_LOG_DENIALS) == 0) {
		return;
	}

	char buffer[512];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);

	dprintf("team_restrictions: team %" B_PRId32 " (%s), thread %" B_PRId32
		": refused %s\n", team->id, team->Name(), thread->id, buffer);
}


bool
team_restriction_denies(uint32 flag, const char* what)
{
	if (team_current_restrictions(flag) == NULL)
		return false;

	team_restriction_log("%s", what);
	return true;
}


bool
team_restriction_allows_peer(TeamRestrictions* restrictions, team_id peer)
{
	Team* team = thread_get_current_thread()->team;
	return peer == team->id || peer == team->restriction_parent
		|| restrictions->HasTeam(peer);
}


status_t
team_restriction_check_peer(team_id peer, uint32 flag)
{
	TeamRestrictions* restrictions = team_current_restrictions(flag);
	if (restrictions == NULL
		|| team_restriction_allows_peer(restrictions, peer)) {
		return B_OK;
	}

	team_restriction_log("%s of team %" B_PRId32,
		flag == B_TEAM_RESTRICT_AREAS ? "an area" : "a port or thread", peer);
	return B_NOT_ALLOWED;
}


status_t
team_restriction_check_signal_team(team_id target)
{
	if (team_current_restrictions(B_TEAM_RESTRICT_SIGNALS) == NULL)
		return B_OK;

	Team* team = thread_get_current_thread()->team;
	if (target == team->id || target == B_CURRENT_TEAM)
		return B_OK;

	// the teams it created itself
	Team* other = Team::GetAndLock(target);
	if (other == NULL)
		return B_BAD_TEAM_ID;
	bool child = other->parent == team;
	other->UnlockAndReleaseReference();

	if (!child) {
		team_restriction_log("a signal or thread control for team %" B_PRId32,
			target);
		return B_NOT_ALLOWED;
	}
	return B_OK;
}


status_t
team_restriction_check_thread(thread_id id, uint32 flag)
{
	if (team_current_restrictions(flag) == NULL)
		return B_OK;

	Thread* thread = Thread::Get(id);
	if (thread == NULL)
		return B_BAD_THREAD_ID;
	BReference<Thread> threadReference(thread, true);

	team_id teamID;
	{
		InterruptsReadSpinLocker teamLocker(thread->team_lock);
		teamID = thread->team->id;
	}

	if (flag == B_TEAM_RESTRICT_SIGNALS)
		return team_restriction_check_signal_team(teamID);

	return team_restriction_check_peer(teamID, flag);
}


/*!	\a team gets \a parent's restrictions. The caller holds both teams'
	locks.
*/
void
team_inherit_restrictions(Team* team, Team* parent)
{
	TeamRestrictions* restrictions = parent->restrictions;
	if (restrictions == NULL)
		return;

	restrictions->AcquireReference();
	team->restrictions = restrictions;
	team->restriction_parent = parent->id;
	team->restriction_flags = restrictions->flags;
		// the team is not running yet
}


void
team_put_restrictions(Team* team)
{
	if (team->restrictions != NULL) {
		team->restrictions->ReleaseReference();
		team->restrictions = NULL;
	}
}


/*!	Makes \a restrictions (whose reference the team takes over) the current
	team's set. The set keeps the one it replaces alive: the team's reference
	moves to it.
*/
static void __attribute__((noinline))
install_restrictions(Team* team, TeamRestrictions* restrictions)
{
	TeamLocker teamLocker(team);

	TeamRestrictions* current = team->restrictions;
	restrictions->previous = current;
	if (current == NULL) {
		team->restriction_parent
			= team->parent != NULL ? team->parent->id : -1;
	}
	// Published before the flags: a thread that sees the flags finds the
	// set. (Plain stores with barriers: GCC 13 takes the atomic stores here
	// for writes to address zero.)
	memory_write_barrier();
	team->restrictions = restrictions;
	memory_write_barrier();
	team->restriction_flags = restrictions->flags;
}


// #pragma mark - syscalls


status_t
_user_restrict_team(const team_restrictions* userRestrictions, size_t size)
{
	if (userRestrictions == NULL || size != sizeof(team_restrictions))
		return B_BAD_VALUE;

	team_restrictions args;
	if (!IS_USER_ADDRESS(userRestrictions)
		|| user_memcpy(&args, userRestrictions, sizeof(args)) != B_OK) {
		return B_BAD_ADDRESS;
	}

	if ((args.flags & ~(uint32)(B_TEAM_RESTRICT_ALL
			| B_TEAM_RESTRICT_LOG_DENIALS)) != 0
		|| (args.paths != NULL && args.path_count > kMaxRestrictedPaths)
		|| (args.teams != NULL && args.team_count > kMaxRestrictedTeams)) {
		return B_BAD_VALUE;
	}

	Team* team = thread_get_current_thread()->team;
	if (team == team_get_kernel_team())
		return B_NOT_ALLOWED;

	MutexLocker restrictLocker(sRestrictLock);

	TeamRestrictions* current = team->restrictions;
		// only changed by this function, under sRestrictLock
	uint32 currentFlags = current != NULL ? current->flags : 0;

	TeamRestrictions* restrictions = new(std::nothrow) TeamRestrictions;
	if (restrictions == NULL)
		return B_NO_MEMORY;
	BReference<TeamRestrictions> restrictionsReference(restrictions, true);

	restrictions->flags = currentFlags | args.flags;

	// the teams it may still talk to
	if (args.teams != NULL && args.team_count > 0) {
		restrictions->teams = (team_id*)malloc(
			sizeof(team_id) * args.team_count);
		if (restrictions->teams == NULL)
			return B_NO_MEMORY;
		if (!IS_USER_ADDRESS(args.teams)
			|| user_memcpy(restrictions->teams, args.teams,
				sizeof(team_id) * args.team_count) != B_OK) {
			return B_BAD_ADDRESS;
		}
		restrictions->teamCount = args.team_count;

		if ((currentFlags
				& (B_TEAM_RESTRICT_PORTS | B_TEAM_RESTRICT_AREAS)) != 0) {
			// may only narrow the list in effect
			for (int32 i = 0; i < restrictions->teamCount; i++) {
				team_id peer = restrictions->teams[i];
				if (peer != team->id && peer != team->restriction_parent
					&& !current->HasTeam(peer)) {
					return B_NOT_ALLOWED;
				}
			}
		}
	} else if (args.teams == NULL && current != NULL
		&& current->teamCount > 0) {
		restrictions->teams = (team_id*)malloc(
			sizeof(team_id) * current->teamCount);
		if (restrictions->teams == NULL)
			return B_NO_MEMORY;
		memcpy(restrictions->teams, current->teams,
			sizeof(team_id) * current->teamCount);
		restrictions->teamCount = current->teamCount;
	}

	// the paths that stay reachable
	if (args.paths != NULL) {
		team_restricted_path* paths = NULL;
		uint32 count = args.path_count;
		if (count > 0) {
			paths = (team_restricted_path*)calloc(count,
				sizeof(team_restricted_path));
			if (paths == NULL)
				return B_NO_MEMORY;
		}
		MemoryDeleter pathsDeleter(paths);
		struct PathStringsDeleter {
			team_restricted_path* paths;
			uint32 count;
			~PathStringsDeleter()
			{
				for (uint32 i = 0; i < count; i++)
					free((char*)paths[i].path);
			}
		} stringsDeleter = { paths, count };

		if (count > 0 && (!IS_USER_ADDRESS(args.paths)
				|| user_memcpy(paths, args.paths,
					sizeof(team_restricted_path) * count) != B_OK)) {
			// don't let the deleter free user pointers
			stringsDeleter.count = 0;
			return B_BAD_ADDRESS;
		}

		KPath buffer;
		if (buffer.InitCheck() != B_OK) {
			stringsDeleter.count = 0;
			return B_NO_MEMORY;
		}

		status_t status = B_OK;
		for (uint32 i = 0; i < count; i++) {
			const char* userPath = paths[i].path;
			paths[i].path = NULL;
			if (status != B_OK)
				continue;

			if ((paths[i].access & ~(uint32)(B_TEAM_RESTRICT_PATH_READ
					| B_TEAM_RESTRICT_PATH_WRITE)) != 0
				|| paths[i].access == 0) {
				status = B_BAD_VALUE;
				continue;
			}

			if (userPath == NULL || !IS_USER_ADDRESS(userPath)) {
				status = B_BAD_ADDRESS;
				continue;
			}
			ssize_t length = user_strlcpy(buffer.LockBuffer(), userPath,
				buffer.BufferSize());
			buffer.UnlockBuffer();
			if (length < 0) {
				status = B_BAD_ADDRESS;
				continue;
			}
			if ((size_t)length >= buffer.BufferSize()) {
				status = B_NAME_TOO_LONG;
				continue;
			}

			paths[i].path = strdup(buffer.Path());
			if (paths[i].path == NULL)
				status = B_NO_MEMORY;
		}
		if (status != B_OK)
			return status;

		status = vfs_resolve_restricted_paths(paths, count,
			(currentFlags & B_TEAM_RESTRICT_FILES) != 0 ? current : NULL,
			&restrictions->nodes, &restrictions->nodeCount);
		if (status != B_OK)
			return status;
	} else if (current != NULL && current->nodeCount > 0) {
		restrictions->nodes = (TeamRestrictedNode*)malloc(
			sizeof(TeamRestrictedNode) * current->nodeCount);
		if (restrictions->nodes == NULL)
			return B_NO_MEMORY;
		memcpy(restrictions->nodes, current->nodes,
			sizeof(TeamRestrictedNode) * current->nodeCount);
		restrictions->nodeCount = current->nodeCount;
	}

	install_restrictions(team, restrictionsReference.Detach());
	return B_OK;
}


status_t
_user_get_team_restrictions(team_id id, uint32* _userFlags)
{
	if (_userFlags == NULL || !IS_USER_ADDRESS(_userFlags))
		return B_BAD_ADDRESS;

	uint32 flags;
	if (id == B_CURRENT_TEAM || id == team_get_current_team_id()) {
		flags = atomic_get(&thread_get_current_thread()->team
			->restriction_flags);
	} else {
		Team* team = Team::Get(id);
		if (team == NULL)
			return B_BAD_TEAM_ID;
		flags = atomic_get(&team->restriction_flags);
		team->ReleaseReference();
	}

	if (user_memcpy(_userFlags, &flags, sizeof(flags)) != B_OK)
		return B_BAD_ADDRESS;

	return B_OK;
}
