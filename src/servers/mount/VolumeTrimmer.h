/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef VOLUME_TRIMMER_H
#define VOLUME_TRIMMER_H


#include <OS.h>
#include <StringList.h>


struct fs_info;


/*!	Tells SSDs once a week which blocks the mounted BFS volumes do not use
	anymore (TRIM). Without that an SSD has to keep, and move around, what was
	in files that have long been deleted: it gets slower, and wears out faster.

	This is done by a thread of its own, with the lowest priority, piece by
	piece, and some minutes after the start at the earliest. It can be switched
	off at any time.
*/
class VolumeTrimmer {
public:
								VolumeTrimmer();
								~VolumeTrimmer();

			status_t			Init();

			void				SetEnabled(bool enabled);

private:
	static	status_t			_ThreadEntry(void* self);
			void				_Run();

			bool				_IsCandidate(const fs_info& info) const;
			bool				_IsDue(int rootDirectory) const;
			void				_Trim(dev_t device);

			bool				_Wait(bigtime_t time);

private:
			sem_id				fQuitSem;
			thread_id			fThread;
			int32				fEnabled;
			BStringList			fUnsupportedDevices;
};


#endif	// VOLUME_TRIMMER_H
