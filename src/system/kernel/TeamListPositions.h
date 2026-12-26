/*
 * Distributed under the terms of the MIT License.
 */
#ifndef KERNEL_TEAM_LIST_POSITIONS_H
#define KERNEL_TEAM_LIST_POSITIONS_H


#include <OS.h>


// get_next_sem_info() and get_next_port_info() take an ordinal, not an ID.
// Remember a few recent positions so interleaved readers can resume without
// walking the prefix again. A miss just starts at the head. The list lock
// protects all accesses, including invalidation before an item is unlinked
// or stops counting. Appending to the tail leaves every position valid.
template<typename Item>
class TeamListPositions {
public:
	Item* Find(team_id team, int32 target, int32& index) const
	{
		Item* item = NULL;
		index = 0;
		for (int i = 0; i < kCount; i++) {
			const Position& position = fPositions[i];
			if (position.item != NULL && position.team == team
				&& position.index <= target && position.index >= index) {
				index = position.index;
				item = position.item;
			}
		}
		return item;
	}

	void Remember(team_id team, int32 index, Item* item)
	{
		Position& position = fPositions[fNext];
		position.team = team;
		position.index = index;
		position.item = item;
		fNext = (fNext + 1) % kCount;
	}

	void Invalidate(team_id team)
	{
		for (int i = 0; i < kCount; i++) {
			if (fPositions[i].team == team)
				fPositions[i].item = NULL;
		}
	}

private:
	struct Position {
		team_id	team;
		int32	index;
		Item*	item;
	};

	static const int kCount = 4;
	Position	fPositions[kCount] = {};
	int			fNext = 0;
};


#endif	// KERNEL_TEAM_LIST_POSITIONS_H
