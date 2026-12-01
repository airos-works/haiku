/*
 * Copyright 2005-2014, Haiku, Inc.
 * Distributed under the terms of the MIT license.
 *
 * Authors:
 *		Rene Gollent
 *		Nathan Whitehorn
 */


#include "power_button_monitor.h"

#include "power_policy.h"

#include <string.h>
#include <syslog.h>

#include <Directory.h>
#include <Messenger.h>
#include <Roster.h>
#include <String.h>

#include <RosterPrivate.h>


static const char* kBasePath = "/dev/power/button";

// What a button's device reads after a press: 1 shut down; 2 ask the user
// first (a machine that cannot be switched on again without someone at it,
// an Apple Silicon Mac: apple_smc_button), and without a desktop to ask on,
// nothing.
static const uint8 kPressedAskFirst = 2;


PowerButtonMonitor::PowerButtonMonitor(PowerPolicy* policy)
	:
	fFDs(),
	fPolicy(policy)
{
	BDirectory dir;
	if (dir.SetTo(kBasePath) != B_OK)
		return;

	entry_ref ref;
	while (dir.GetNextRef(&ref) == B_OK) {
		if (strncmp(ref.name, "power", 5) == 0) {
			BString path;
			path.SetToFormat("%s/%s", kBasePath, ref.name);
			int fd = open(path.String(), O_RDONLY);
			if (fd > 0)
				fFDs.insert(fd);
		}
	}
}


PowerButtonMonitor::~PowerButtonMonitor()
{
	for (std::set<int>::iterator it = fFDs.begin(); it != fFDs.end(); ++it)
		close(*it);
}


void
PowerButtonMonitor::HandleEvent(int fd)
{
	uint8 button_pressed;
	if (read(fd, &button_pressed, 1) != 1)
		return;

	// (the press that woke the machine is not one to shut it down)
	if (button_pressed && !fPolicy->JustWokeUp()) {
		BRoster roster;
		BRoster::Private rosterPrivate(roster);

		bool askFirst = button_pressed == kPressedAskFirst;
		if (askFirst && !roster.IsRunning("application/x-vnd.Haiku-app_server")) {
			syslog(LOG_NOTICE, "power_daemon: power button pressed; no "
				"desktop to ask whether to shut down: ignored");
			return;
		}
		rosterPrivate.ShutDown(false, askFirst, false);
	}
}
