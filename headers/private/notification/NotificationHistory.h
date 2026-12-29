/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _NOTIFICATION_HISTORY_H
#define _NOTIFICATION_HISTORY_H

#include <Message.h>
#include <String.h>

#include <list>


struct NotificationEntry {
	int64 serial;
	time_t received;
	BString title;
	BString detail;
	BMessage archive;
};


// Owned by the shell or the desktop notification looper. Only serials cross
// back from the UI, so an old action cannot address a replacement.
class NotificationHistory {
public:
	typedef std::list<NotificationEntry> Entries;

	const Entries& Items() const { return fEntries; }
	const NotificationEntry* Find(int64 serial) const;
	const NotificationEntry& Add(const BMessage& archive, int64* retired = NULL,
		int32* previousProgress = NULL);
	void Expire(int64 serial);
	void Remove(int64 serial, int32 button, bool byUser, bool openSource = true);
	void Clear(bool byUser);

private:
	Entries fEntries;
	int64 fSerial = 0;
};

#endif
