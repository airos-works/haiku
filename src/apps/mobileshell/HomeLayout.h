/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef HOME_LAYOUT_H
#define HOME_LAYOUT_H

#include <String.h>

#include <map>
#include <vector>

class AppList;

class HomeLayout {
public:
	typedef std::vector<BString> Items;

	static constexpr size_t kDockLimit = 6;

	void SwapIntoDock(const BString& item, const BString& pinned);
	void Load(const AppList& apps);
	status_t Save() const;
	void Move(const BString& item, Items& destination, const BString& before);
	void Remove(const BString& item);
	BString CreateFolder(const BString& item);

	Items grid;
	Items dock;
	std::map<BString, Items> folders;

private:
	void _PruneFolders();
};

#endif
