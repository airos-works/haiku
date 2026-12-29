/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#include <NotificationHistory.h>

#include <NotificationActions.h>

#include <math.h>
#include <time.h>


static const size_t kHistoryLimit = 50;


static void
send_reply(const BMessage& archive, BMessage& reply)
{
	BMessenger target;
	if (archive.FindMessenger("_reply:target", &target) == B_OK)
		target.SendMessage(&reply, (BHandler*)NULL, 100000);
}


static void
close_notification(const BMessage& archive, bool byUser)
{
	BMessage reply;
	if (archive.FindMessage("_reply:closed", &reply) == B_OK) {
		reply.SetBool("by_user", byUser);
		send_reply(archive, reply);
	}
}


const NotificationEntry*
NotificationHistory::Find(int64 serial) const
{
	for (const NotificationEntry& entry : fEntries) {
		if (entry.serial == serial)
			return &entry;
	}
	return NULL;
}


const NotificationEntry&
NotificationHistory::Add(const BMessage& archive, int64* retired, int32* previousProgress)
{
	int64 old = -1;
	if (previousProgress != NULL)
		*previousProgress = -1;
	BString id(archive.GetString("_messageID", ""));
	if (!id.IsEmpty()) {
		for (auto it = fEntries.begin(); it != fEntries.end(); ++it) {
			if (id == it->archive.GetString("_messageID", "")
				&& strcmp(archive.GetString("_signature", ""),
					it->archive.GetString("_signature", "")) == 0
				&& strcmp(archive.GetString("_group", ""),
					it->archive.GetString("_group", "")) == 0) {
				if (previousProgress != NULL
					&& it->archive.GetInt32("_type", -1) == B_PROGRESS_NOTIFICATION) {
					*previousProgress = (int32)(it->archive.GetFloat("_progress", 0) * 100);
				}
				old = it->serial;
				fEntries.erase(it);
				break;
			}
		}
	}
	if (fEntries.size() >= kHistoryLimit) {
		old = fEntries.back().serial;
		close_notification(fEntries.back().archive, false);
		fEntries.pop_back();
	}
	if (retired != NULL)
		*retired = old;

	fEntries.emplace_front();
	NotificationEntry& entry = fEntries.front();
	entry.serial = ++fSerial;
	entry.received = time(NULL);
	entry.title = archive.GetString("_title", archive.GetString("_appname", ""));
	entry.detail = archive.GetString("_content", "");
	if (archive.GetInt32("_type", -1) == B_PROGRESS_NOTIFICATION)
		entry.detail << "  " << (int32)roundf(archive.GetFloat("_progress", 0) * 100) << "%";
	entry.archive = archive;
	entry.archive.RemoveName("_icon");
	return entry;
}


void
NotificationHistory::Expire(int64 serial)
{
	for (NotificationEntry& entry : fEntries) {
		if (entry.serial != serial)
			continue;

		// Desktop timeout ends the reply contract. Keep ordinary on-click
		// launch data, but never dispatch a second reply from history.
		close_notification(entry.archive, false);
		entry.archive.RemoveName("_reply:target");
		entry.archive.RemoveName("_reply:activated");
		entry.archive.RemoveName("_reply:closed");
		entry.archive.RemoveName("_buttons");
		return;
	}
}


void
NotificationHistory::Remove(int64 serial, int32 button, bool byUser, bool openSource)
{
	for (auto it = fEntries.begin(); it != fEntries.end(); ++it) {
		if (it->serial != serial)
			continue;
		BMessage& archive = it->archive;
		BMessage reply;
		if (button >= 0 && archive.FindMessage("_reply:activated", &reply) == B_OK) {
			reply.SetInt32("button", button);
			send_reply(archive, reply);
		} else if (button == 0) {
			BNotification notification(&archive);
			LaunchNotification(notification, openSource);
		}
		close_notification(archive, byUser);
		fEntries.erase(it);
		return;
	}
}


void
NotificationHistory::Clear(bool byUser)
{
	for (const NotificationEntry& entry : fEntries)
		close_notification(entry.archive, byUser);
	fEntries.clear();
}
