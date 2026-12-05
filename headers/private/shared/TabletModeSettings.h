/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _TABLET_MODE_SETTINGS_H
#define _TABLET_MODE_SETTINGS_H


/*	What the desktop does when a 2-in-1 laptop is folded into a stand, a
	tent or a tablet (see <accelerometer.h>): the settings tablet_server
	follows and the Screen and Mobile preferences set. Kept as a driver settings file:

		upright_rotation	true	# turn the picture the right way up
		tablet_view			desktop	# or "mobile": air/OS Mobile
*/


#include <errno.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>

#include <driver_settings.h>
#include <File.h>
#include <FindDirectory.h>
#include <Path.h>
#include <String.h>


namespace BPrivate {


#define TABLET_SERVER_SIGNATURE		"application/x-vnd.airOS-tablet_server"
#define MOBILE_SHELL_SIGNATURE		"application/x-vnd.airOS-MobileShell"
#define MOBILE_SHELL_PATH			"/boot/system/apps/MobileShell"

// to tablet_server: the settings file changed
static const uint32 kMsgTabletSettingsChanged = 'TMsc';


enum tablet_view {
	TABLET_VIEW_DESKTOP = 0,	// the desktop as it is
	TABLET_VIEW_MOBILE			// air/OS Mobile, the touch shell
};


struct TabletModeSettings {
	bool		uprightRotation;
	tablet_view	view;

	TabletModeSettings()
		:
		uprightRotation(true),
		view(TABLET_VIEW_DESKTOP)
	{
	}

	static status_t Path(BPath& path)
	{
		status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, &path);
		if (status == B_OK)
			status = path.Append("tablet_mode");
		return status;
	}

	void Load()
	{
		*this = TabletModeSettings();
		BPath path;
		if (Path(path) != B_OK)
			return;
		void* handle = load_driver_settings(path.Path());
		if (handle == NULL)
			return;
		uprightRotation = get_driver_boolean_parameter(handle,
			"upright_rotation", true, true);
		const char* value = get_driver_parameter(handle, "tablet_view", NULL,
			NULL);
		if (value != NULL && strcmp(value, "mobile") == 0)
			view = TABLET_VIEW_MOBILE;
		unload_driver_settings(handle);
	}

	static status_t SetView(tablet_view view)
	{
		return _Update(&view, NULL);
	}

	static status_t SetRotation(bool upright)
	{
		return _Update(NULL, &upright);
	}

private:
	static status_t _Update(const tablet_view* view, const bool* rotation)
	{
		BPath path;
		status_t status = Path(path);
		if (status != B_OK)
			return status;
		// Screen and Mobile can both be open. Serialize their read/modify/write
		// and replace the settings atomically for tablet_server.
		BString guardPath(path.Path());
		guardPath << ".lock";
		BFile guard(guardPath.String(), B_READ_WRITE | B_CREATE_FILE);
		status = guard.Lock();
		if (status != B_OK)
			return status;
		TabletModeSettings settings;
		settings.Load();
		if (view != NULL)
			settings.view = *view;
		if (rotation != NULL)
			settings.uprightRotation = *rotation;

		BString temporary(path.Path());
		temporary << ".new";
		BFile file(temporary.String(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
		status = file.InitCheck();
		if (status != B_OK)
			return status;
		BString text;
		text << "# What happens when this machine is folded into a tablet\n"
			<< "# (the Screen and Mobile preferences set this)\n"
			<< "upright_rotation " << (settings.uprightRotation ? "true" : "false")
			<< "\ntablet_view "
			<< (settings.view == TABLET_VIEW_MOBILE ? "mobile" : "desktop") << "\n";
		ssize_t written = file.Write(text.String(), text.Length());
		status = written == text.Length() ? file.Sync()
			: written < 0 ? (status_t)written : B_IO_ERROR;
		file.Unset();
		if (status == B_OK && rename(temporary.String(), path.Path()) != 0)
			status = errno;
		if (status != B_OK)
			unlink(temporary.String());
		return status;
	}
};


}	// namespace BPrivate


using BPrivate::TabletModeSettings;


#endif	// _TABLET_MODE_SETTINGS_H
