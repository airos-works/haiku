/*
 * Copyright 2013, Jérôme Duval, korli@users.berlios.de.
 * Copyright 2014, Rene Gollent, rene@gollent.com.
 * Copyright 2005, Nathan Whitehorn.
 *
 * Distributed under the terms of the MIT License.
 */


#include "ac_monitor.h"
#include "lid_monitor.h"
#include "power_button_monitor.h"
#include "power_policy.h"
#include "thermal_trip_monitor.h"

#include <Autolock.h>
#include <Roster.h>
#include <Server.h>

#include <PathMonitor.h>
#include <PowerDaemon.h>

#include <map>


/*!	A request for full performance while the sender's team needs it: bool
	"performance" true or false; the team is the message's sender. The
	daemon forgets it when the team quits. airTime asks while a film plays.
*/
static const uint32 kMsgPerformanceRequest = 'pwPR';


// Each notification rebuilds just the affected monitor. In particular an
// unrelated device must not cause a closed lid to be handled a second time.
enum { kPowerButton, kLid, kAC, kThermalTrip, kMonitorCount };
static const char* const kMonitorPaths[kMonitorCount] = {
	"/dev/power/button", "/dev/power/acpi_lid/0", "/dev/power/acpi_ac/0", "/dev/power/trip"
};


class PowerManagementDaemon : public BServer {
public:
								PowerManagementDaemon();
	virtual 					~PowerManagementDaemon();

	virtual	void				MessageReceived(BMessage* message);

private:
			void				_EventLoop();
			void				_WaitForEvents();
	static	status_t			_EventLooper(void *arg);

			void				_HandleSleepRequests();

			thread_id			fEventThread;
			PowerPolicy			fPolicy;
			sem_id				fSleepRequestSem;
			BLocker				fSleepRequestLock;
			BObjectList<BMessage, true> fSleepRequests;
				// detached POWER_DAEMON_SLEEP messages, answered by the
				// event thread after the sleep (as the lid's sleep, so that
				// the press of the power button that woke the machine is
				// seen after it)
			PowerMonitor*		fPowerMonitors[kMonitorCount];
			int32				fChangedMonitors;

			int32				fQuitRequested;
};


int
main(void)
{
	new PowerManagementDaemon();
	be_app->Run();
	delete be_app;
	return 0;
}


PowerManagementDaemon::PowerManagementDaemon()
	:
	BServer("application/x-vnd.Haiku-powermanagement", false, NULL),
	fPolicy(this),
	fSleepRequestSem(create_sem(0, "power daemon sleep requests")),
	fSleepRequestLock("power daemon sleep requests"),
	fSleepRequests(4),
	fPowerMonitors(),
	fChangedMonitors((1 << kMonitorCount) - 1),
	fQuitRequested(false)
{
	for (uint32 i = 0; i < kMonitorCount; i++) {
		BPrivate::BPathMonitor::StartWatching(kMonitorPaths[i],
			B_WATCH_RECURSIVELY | B_WATCH_FILES_ONLY, BMessenger(this));
	}

	// to forget the performance requests of teams that quit
	be_roster->StartWatching(BMessenger(this), B_REQUEST_QUIT);

	// the Power preferences change the settings file
	const char* settingsPath = PowerPolicy::SettingsPath();
	if (settingsPath != NULL) {
		BPrivate::BPathMonitor::StartWatching(settingsPath,
			B_WATCH_STAT | B_WATCH_FILES_ONLY, BMessenger(this));
	}

	fEventThread = spawn_thread(_EventLooper, "_power_daemon_event_loop_",
		B_NORMAL_PRIORITY, this);
	if (fEventThread < B_OK)
		return;
	if (resume_thread(fEventThread) < B_OK) {
		kill_thread(fEventThread);
		fEventThread = -1;
		return;
	}
}


PowerManagementDaemon::~PowerManagementDaemon()
{
	BPrivate::BPathMonitor::StopWatching(BMessenger(this));
	atomic_set(&fQuitRequested, 1);
	release_sem(fSleepRequestSem);
	status_t status;
	wait_for_thread(fEventThread, &status);
	delete_sem(fSleepRequestSem);
	for (uint32 i = 0; i < kMonitorCount; i++)
		delete fPowerMonitors[i];
}


void
PowerManagementDaemon::MessageReceived(BMessage* message)
{
	if (message->what == B_PATH_MONITOR) {
		const char* path = message->GetString("watched_path", "");
		for (uint32 i = 0; i < kMonitorCount; i++) {
			if (strcmp(path, kMonitorPaths[i]) == 0) {
				atomic_or(&fChangedMonitors, 1 << i);
				release_sem(fSleepRequestSem);
				return;
			}
		}
		fPolicy.LoadSettings();
		return;
	}
	if (message->what == kMsgPerformanceRequest) {
		team_id team = message->ReturnAddress().Team();
		if (team >= 0) {
			fPolicy.SetPerformanceRequest(team,
				message->GetBool("performance", true));
		}
		return;
	}
	if (message->what == BPrivate::POWER_DAEMON_CAN_SLEEP) {
		BMessage reply(B_REPLY);
		reply.AddBool("can sleep", fPolicy.CanSleepOnRequest());
		message->SendReply(&reply);
		return;
	}
	if (message->what == BPrivate::POWER_DAEMON_SLEEP) {
		BAutolock _(fSleepRequestLock);
		if (fSleepRequests.AddItem(DetachCurrentMessage()))
			release_sem(fSleepRequestSem);
		return;
	}
	if (message->what == B_SOME_APP_QUIT) {
		int32 team;
		if (message->FindInt32("be:team", &team) == B_OK)
			fPolicy.TeamQuit(team);
		return;
	}

	BServer::MessageReceived(message);
}


status_t
PowerManagementDaemon::_EventLooper(void* arg)
{
	PowerManagementDaemon* self = (PowerManagementDaemon*)arg;
	self->_EventLoop();
	return B_OK;
}


/*!	Sleeps for each request in turn, and answers it afterwards. */
void
PowerManagementDaemon::_HandleSleepRequests()
{
	while (acquire_sem_etc(fSleepRequestSem, 1, B_RELATIVE_TIMEOUT, 0)
			== B_OK) {
		BMessage* request;
		{
			BAutolock _(fSleepRequestLock);
			request = fSleepRequests.RemoveItemAt(0);
		}
		if (request == NULL)
			continue;
		BMessage reply(B_REPLY);
		fPolicy.SleepOnRequest(request->GetInt32("timeout", 0), reply);
		request->SendReply(&reply);
		delete request;
	}
}


void
PowerManagementDaemon::_EventLoop()
{
	while (!atomic_get(&fQuitRequested)) {
		int32 changed = atomic_get_and_set(&fChangedMonitors, 0);
		for (uint32 i = 0; i < kMonitorCount; i++) {
			if ((changed & (1 << i)) == 0)
				continue;
			delete fPowerMonitors[i];
			switch (i) {
				case kPowerButton:
					fPowerMonitors[i] = new PowerButtonMonitor(&fPolicy);
					break;
				case kLid:
					fPowerMonitors[i] = new LidMonitor(&fPolicy);
					break;
				case kAC:
					fPowerMonitors[i] = new ACMonitor(&fPolicy);
					break;
				case kThermalTrip:
					fPowerMonitors[i] = new ThermalTripMonitor;
					break;
			}
		}
		_WaitForEvents();
	}
}


void
PowerManagementDaemon::_WaitForEvents()
{
	std::map<int, PowerMonitor*> descriptorMap;

	size_t fdCount = 0;
	for (uint32 i = 0; i < kMonitorCount; i++)
		fdCount += fPowerMonitors[i]->FDs().size();

	// (and the sleep requests' semaphore, the last one)
	object_wait_info info[fdCount + 1];
	uint32 index = 0;
	for (uint32 i = 0; i < kMonitorCount; i++) {
		const std::set<int>& fds = fPowerMonitors[i]->FDs();
		for (std::set<int>::iterator it = fds.begin(); it != fds.end(); ++it) {
			info[index].object = *it;
			info[index].type = B_OBJECT_TYPE_FD;
			info[index].events = B_EVENT_READ;
			descriptorMap[*it] = fPowerMonitors[i];
			++index;
		}
	}
	info[fdCount].object = fSleepRequestSem;
	info[fdCount].type = B_OBJECT_TYPE_SEMAPHORE;
	info[fdCount].events = B_EVENT_ACQUIRE_SEMAPHORE;
	while (!atomic_get(&fQuitRequested) && atomic_get(&fChangedMonitors) == 0) {
		bigtime_t timeout = fPolicy.PollInterval();
		ssize_t count = timeout == B_INFINITE_TIMEOUT
			? wait_for_objects(info, fdCount + 1)
			: wait_for_objects_etc(info, fdCount + 1, B_RELATIVE_TIMEOUT,
				timeout);
		if (count > 0) {
			// handle events and reset events
			for (uint32 i = 0; i < fdCount; i++) {
				if (info[i].events & B_EVENT_READ)
					descriptorMap[info[i].object]->HandleEvent(info[i].object);
				else
					info[i].events = B_EVENT_READ;
			}
			if ((info[fdCount].events & B_EVENT_ACQUIRE_SEMAPHORE) != 0)
				_HandleSleepRequests();
			info[fdCount].events = B_EVENT_ACQUIRE_SEMAPHORE;
		} else {
			for (uint32 i = 0; i < fdCount; i++)
				info[i].events = B_EVENT_READ;
			info[fdCount].events = B_EVENT_ACQUIRE_SEMAPHORE;
		}
		if (atomic_get(&fQuitRequested))
			break;
		fPolicy.Poll();
	}
}
