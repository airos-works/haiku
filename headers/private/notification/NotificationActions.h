/*
 * Distributed under the terms of the MIT License.
 */
#ifndef _NOTIFICATION_ACTIONS_H
#define _NOTIFICATION_ACTIONS_H

#include <List.h>
#include <Message.h>
#include <Notification.h>
#include <Path.h>
#include <Roster.h>


inline void
LaunchNotification(const BNotification& notification, bool openSource = false)
{
	const entry_ref* file = notification.OnClickFile();
	const char* signature = notification.OnClickApp();
	if (file == NULL && signature == NULL && openSource)
		signature = notification.SourceSignature();
	if (file == NULL && signature == NULL)
		return;

	BMessage refs(B_REFS_RECEIVED);
	for (int32 i = 0; i < notification.CountOnClickRefs(); i++)
		refs.AddRef("refs", notification.OnClickRefAt(i));
	BList messages;
	if (notification.CountOnClickRefs() > 0)
		messages.AddItem(&refs);

	BMessage args(B_ARGV_RECEIVED);
	if (notification.CountOnClickArgs() > 0) {
		entry_ref app, clickFile;
		if (file != NULL)
			clickFile = *file;
		status_t found = signature != NULL ? be_roster->FindApp(signature, &app)
			: be_roster->FindApp(&clickFile, &app);
		if (found == B_OK) {
			BPath path(&app);
			args.AddString("argv", path.Path());
			args.AddInt32("argc", notification.CountOnClickArgs() + 1);
			for (int32 i = 0; i < notification.CountOnClickArgs(); i++)
				args.AddString("argv", notification.OnClickArgAt(i));
			messages.AddItem(&args);
		}
	}
	if (signature != NULL)
		be_roster->Launch(signature, &messages);
	else
		be_roster->Launch(file, &messages);
}

#endif
