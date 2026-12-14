/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */

#include "../CardStacks.h"

#include <cassert>


int
main()
{
	using Groups = std::vector<CardStacks::Stack>;
	CardStacks cards;
	cards.Add(1);
	cards.Add(2);
	cards.Add(3, 2);
	cards.Add(4);
	cards.Add(4, 1);
	assert(cards.Groups() == Groups({{1}, {2, 3}, {4}}));
	cards.Move(1, false, 3, true, false);
	assert(cards.Groups() == Groups({{2, 1, 3}, {4}}));
	cards.Move(2, false, 3, true, true);
	assert(cards.Groups() == Groups({{1, 3, 2}, {4}}));
	cards.Move(3, false, 3, false, true);
	assert(cards.Groups() == Groups({{1, 2}, {3}, {4}}));
	cards.Move(1, true, 4, false, true);
	assert(cards.Groups() == Groups({{3}, {4}, {1, 2}}));
	cards.Move(4, false, 3, true, false);
	cards.Move(1, true, 3, true, true);
	assert(cards.Groups() == Groups({{4, 3, 1, 2}}));
	cards.Move(1, true, 2, false, true);
	cards.Move(2, false, 2, true, true);
	cards.Move(4, false, 42, false, false);
	cards.Move(42, true, 4, true, false);
	assert(cards.Groups() == Groups({{4, 3, 1, 2}}));
	cards.Move(4, false, 4, false, false);
	assert(cards.Groups() == Groups({{4}, {3, 1, 2}}));
	cards.Remove(4);
	cards.Remove(1);
	cards.Remove(3);
	cards.Remove(3);
	assert(cards.Groups() == Groups({{2}}));
	cards.Remove(2);
	assert(cards.Groups().empty());
}
