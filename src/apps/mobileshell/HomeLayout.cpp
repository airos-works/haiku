/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */

#include "HomeLayout.h"

#include "AppList.h"

#include <MobileLauncherSettings.h>

#include <algorithm>


static HomeLayout::Items
read_items(const BMessage& message, const char* key)
{
	HomeLayout::Items items;
	const char* id;
	for (int32 i = 0; message.FindString(key, i, &id) == B_OK; i++)
		items.push_back(id);
	return items;
}


void
HomeLayout::Load(const AppList& apps)
{
	BMessage data;
	if (MobileLauncher::Read(MobileLauncher::kLayout, data) == B_OK
		&& data.GetInt32("version", 0) == 1) {
		grid = read_items(data, "home");
		dock = read_items(data, "dock");
		BMessage folder;
		for (int32 i = 0; data.FindMessage("folder", i, &folder) == B_OK; i++)
			folders[folder.GetString("name", "")] = read_items(folder, "app");
		return;
	}
	for (const AppEntry* app : apps.Favorites())
		grid.push_back(app->signature);
	if (!apps.Preferences().empty())
		grid.push_back("Preferences");
	for (const AppEntry* app : apps.Dock())
		dock.push_back(app->signature);
}


status_t
HomeLayout::Save() const
{
	BMessage data;
	data.AddInt32("version", 1);
	for (const BString& id : grid)
		data.AddString("home", id);
	for (const BString& id : dock)
		data.AddString("dock", id);
	for (const auto& entry : folders) {
		BMessage folder;
		folder.AddString("name", entry.first);
		for (const BString& app : entry.second)
			folder.AddString("app", app);
		data.AddMessage("folder", &folder);
	}
	return MobileLauncher::Write(MobileLauncher::kLayout, data);
}


static void
erase_item(HomeLayout::Items& items, const BString& item)
{
	items.erase(std::remove(items.begin(), items.end(), item), items.end());
}


void
HomeLayout::_PruneFolders()
{
	for (auto it = folders.begin(); it != folders.end();) {
		if (!it->second.empty()) {
			++it;
			continue;
		}
		erase_item(grid, it->first);
		it = folders.erase(it);
	}
}


void
HomeLayout::Remove(const BString& item)
{
	erase_item(grid, item);
	erase_item(dock, item);
	for (auto& folder : folders)
		erase_item(folder.second, item);
	_PruneFolders();
}


void
HomeLayout::Move(const BString& item, Items& destination, const BString& before)
{
	if (item == before)
		return;
	erase_item(grid, item);
	erase_item(dock, item);
	for (auto& folder : folders)
		erase_item(folder.second, item);
	destination.insert(std::find(destination.begin(), destination.end(), before),
		item);
	_PruneFolders();
}


BString
HomeLayout::CreateFolder(const BString& item)
{
	BString name;
	for (int32 number = 1; ; number++) {
		name.SetToFormat("Folder %" B_PRId32, number);
		if (folders.count(name) == 0)
			break;
	}
	grid.insert(std::find(grid.begin(), grid.end(), item), name);
	Move(item, folders[name], "");
	return name;
}


void
HomeLayout::SwapIntoDock(const BString& item, const BString& pinned)
{
	auto slot = std::find(dock.begin(), dock.end(), pinned);
	if (slot == dock.end() || std::find(dock.begin(), dock.end(), item) != dock.end())
		return;

	*slot = item;
	auto replace = [&](Items& items) {
		auto it = std::find(items.begin(), items.end(), item);
		if (it == items.end())
			return false;
		*it = pinned;
		return true;
	};
	if (replace(grid))
		return;
	for (auto& folder : folders) {
		if (replace(folder.second))
			return;
	}
	// Dragged from All Apps without an existing shortcut.
	grid.push_back(pinned);
}
