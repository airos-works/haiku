/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_RESTRICTIONS_H
#define _KERNEL_RESTRICTIONS_H


#include <team_restrictions.h>

#include <sys/types.h>

#include <util/KernelReferenceable.h>


namespace BKernel {

struct Team;


struct TeamRestrictedNode {
	dev_t		device;
	ino_t		node;
	uint32		access;
		// B_TEAM_RESTRICT_PATH_*; 0: the node only lies above a listed one
		// (a directory that may be looked up and stat()ed, nothing else)
	bool		directory;
};


/*!	A team's restrictions. Never changed once a team uses them: a stricter
	set replaces them, and keeps the set it replaced alive, so that the
	team's threads can read Team::restrictions without locking.
*/
struct TeamRestrictions : KernelReferenceable {
								TeamRestrictions();
								~TeamRestrictions();

			const TeamRestrictedNode* FindNode(dev_t device, ino_t node) const;
			bool				HasTeam(team_id team) const;

			uint32				flags;
			team_id*			teams;
			int32				teamCount;
			TeamRestrictedNode*	nodes;
			int32				nodeCount;
			TeamRestrictions*	previous;
};

}	// namespace BKernel

using BKernel::TeamRestrictions;
using BKernel::TeamRestrictedNode;


// lookup-type file system access (stat(), access(), lookups): granted by any
// listed node and by the directories above them
#define TEAM_RESTRICT_PATH_LOOKUP	0x80000000


// The current team's restrictions if they include one of \a flags, or NULL.
// No reference is acquired: the result is valid while the calling thread runs
// in its team.
TeamRestrictions* team_current_restrictions(uint32 flags);

// true, after a line in the system log if the team asked for it, if the current
// team gave up \a flag; \a what names the call for the log
bool team_restriction_denies(uint32 flag, const char* what);
// the line in the system log (B_TEAM_RESTRICT_LOG_DENIALS)
void team_restriction_log(const char* format, ...)
	__attribute__((format(printf, 1, 2)));

// B_OK, or B_NOT_ALLOWED if the current team may not use ports or areas of
// \a team (B_TEAM_RESTRICT_PORTS or _AREAS, given in \a flag)
status_t team_restriction_check_peer(team_id team, uint32 flag);
// whether the current team, which gave up \a flag, may still reach \a team:
// itself, its parent or a listed team; logs nothing
bool team_restriction_allows_peer(TeamRestrictions* restrictions,
	team_id team);
// signals and thread control (B_TEAM_RESTRICT_SIGNALS); thread_id or team_id
status_t team_restriction_check_signal_team(team_id team);
status_t team_restriction_check_thread(thread_id thread, uint32 flag);

void team_inherit_restrictions(BKernel::Team* team, BKernel::Team* parent);
void team_put_restrictions(BKernel::Team* team);

// port.cpp: B_OK if the current team may send to (\a write) or receive from
// \a port, or have the kernel send notifications to it
status_t port_check_restricted(port_id port, bool write);

// vfs.cpp: resolves \a paths for the current team; when \a current has
// B_TEAM_RESTRICT_FILES, every path must already be reachable with the
// access asked for
status_t vfs_resolve_restricted_paths(const team_restricted_path* paths,
	int32 count, const TeamRestrictions* current,
	TeamRestrictedNode** _nodes, int32* _nodeCount);

#ifdef __cplusplus
extern "C" {
#endif

status_t _user_restrict_team(const team_restrictions* restrictions,
	size_t size);
status_t _user_get_team_restrictions(team_id team, uint32* _flags);

#ifdef __cplusplus
}
#endif


#endif	/* _KERNEL_RESTRICTIONS_H */
