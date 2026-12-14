/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef CARD_STACKS_H
#define CARD_STACKS_H

#include <algorithm>
#include <vector>


// Window tokens in reading order, independent of app_server's front-to-back
// order. The owner removes a token before accepting a replacement messenger.
class CardStacks {
public:
	using Stack = std::vector<int>;

	const std::vector<Stack>& Groups() const { return fGroups; }

	int Group(int token) const
	{
		for (size_t i = 0; i < fGroups.size(); i++) {
			if (_Find(fGroups[i], token) != fGroups[i].end())
				return i;
		}
		return -1;
	}

	void Add(int token, int parent = -1)
	{
		if (Group(token) >= 0)
			return;
		int index = Group(parent);
		if (index < 0)
			fGroups.push_back({token});
		else
			fGroups[index].push_back(token);
	}

	void Remove(int token)
	{
		int index = Group(token);
		if (index < 0)
			return;
		Stack& stack = fGroups[index];
		stack.erase(_Find(stack, token));
		if (stack.empty())
			fGroups.erase(fGroups.begin() + index);
	}

	// Drop onto another card to join it, or beside its group to make
	// a separate stack. Anchor by token so removal cannot shift the target.
	void Move(int token, bool whole, int target, bool join, bool after)
	{
		int from = Group(token);
		int to = Group(target);
		if (from < 0 || to < 0 || (from == to && whole))
			return;
		Stack moving = whole ? fGroups[from] : Stack{token};
		if (from == to && token == target) {
			if (join || fGroups[from].size() == 1)
				return;
			target = fGroups[from].front() == token
				? fGroups[from].back() : fGroups[from].front();
		}
		if (whole)
			fGroups.erase(fGroups.begin() + from);
		else
			Remove(token);

		to = Group(target);
		if (join) {
			Stack& stack = fGroups[to];
			stack.insert(_Find(stack, target) + after, moving.begin(), moving.end());
		} else
			fGroups.insert(fGroups.begin() + to + after, moving);
	}

private:
	static Stack::const_iterator _Find(const Stack& stack, int token)
	{
		return std::find(stack.begin(), stack.end(), token);
	}

	std::vector<Stack> fGroups;
};

#endif // CARD_STACKS_H
