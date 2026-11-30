/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef CLOUD_STORAGE_RCLONE_H
#define CLOUD_STORAGE_RCLONE_H


#include <Locker.h>
#include <Message.h>
#include <Messenger.h>
#include <OS.h>
#include <Path.h>
#include <String.h>


/*!	The rclone process the server works through: "rclone rcd", rclone's
	remote control daemon, with a configuration, cache and log of the
	server's own (the user's own rclone remotes are never touched). It
	listens on a port of the loopback interface that is free when it starts
	and wants a password that is made up for every start; the server hands it
	both in its environment. (A Unix socket would do without either, but a
	live system's write overlay cannot hold one.)
*/
class Rclone {
public:
								Rclone();
								~Rclone();

			// The directory that holds rclone.conf, the socket, the log and
			// bisync's working files; the cache directory.
			void				SetTo(const BPath& settings,
									const BPath& cache);

			// Looks for rclone, starts the daemon and waits until it
			// answers. When the daemon exits later, exitMessage goes to
			// target. Blocks for up to 20 seconds.
			status_t			Start(const BMessenger& target,
									uint32 exitMessage, BString& _error);
			void				Stop();
			bool				IsRunning() const;

			// One remote control call: POSTs the JSON object to METHOD
			// ("core/version") and parses the answer. B_OK when rclone says
			// 200; otherwise _reply has rclone's "error" text when it
			// answered at all. Any thread may call.
			status_t			Call(const char* method, const BString& json,
									BMessage& _reply,
									bigtime_t timeout = 30000000) const;

			const BPath&		SettingsDirectory() const { return fSettings; }
			BString				ConfigPath() const;
			BString				LogPath() const;
			BString				WorkDirectory() const;
			const BString&		Version() const { return fVersion; }

	static	bool				FindBinary(BString& _path);

private:
	static	status_t			_WaitThread(void* data);

			BPath				fSettings;
			BPath				fCache;
			uint16				fPort;
			BString				fAuthorization;
			BString				fVersion;
			thread_id			fTeam;
			thread_id			fWaiter;
			BMessenger			fTarget;
			uint32				fExitMessage;
			int32				fGeneration;
};


#endif	// CLOUD_STORAGE_RCLONE_H
