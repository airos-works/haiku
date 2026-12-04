/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _AMBIENT_BRIGHTNESS_H
#define _AMBIENT_BRIGHTNESS_H


#include <Locker.h>
#include <OS.h>
#include <String.h>


class BServer;


/*!	Automatic brightness: the built-in display follows the room's light, as
	an ambient light sensor measures it (/dev/sensor/apple_als/0 on Apple
	Silicon Macs, /dev/sensor/acpi_als/<n> on PCs). "auto_brightness true"
	in the power settings turns it on.

	The illuminance is smoothed (in steps of its logarithm, quicker when it
	gets brighter than darker) and mapped to a level; only a change of the
	room's light by more than a quarter moves the display, in small steps
	over a second or two. A change the user makes (the Screen preferences,
	the brightness keys, screenmode) wins: it becomes an offset to the
	mapping, kept in ~/config/settings/system/auto_brightness, and the
	display stays where the user put it until the light changes again.
*/
class AmbientBrightness {
public:
								AmbientBrightness(BServer* server);
								~AmbientBrightness();

			void				SetEnabled(bool enabled);
			void				SetLimit(float limit);
				// at most this level (on battery), 1 for none
			void				SetPaused(bool paused);
				// while the machine sleeps: the sensor is closed
			void				SetSensorPath(const char* path);
				// another file to read the lux from instead of the
				// sensors (to test the policy: "auto_brightness_sensor")

	static	bool				HasSensor();

private:
	static	status_t			_Thread(void* self);
			void				_Run();
			bool				_OpenSensor();
			void				_CloseSensor();
			bool				_ReadLux(float& _lux);
			bool				_InitGUI();
			float				_Level(float logLux) const;
			void				_LoadOffset();
			void				_SaveOffset();
			void				_Wake();

			BServer*			fServer;
			BLocker				fLock;
			thread_id			fThread;
			sem_id				fWakeSem;
			bool				fQuit;

			bool				fEnabled;
			bool				fPaused;
			float				fLimit;
			BString				fSensorPath;

			// the thread's own
			int					fSensor;
			int32				fSensorOpen;
				// (read by SetPaused())
			bigtime_t			fNextOpenTry;
			bool				fHaveLux;
			float				fLogLux;
				// smoothed log10(lux + 1)
			bigtime_t			fLastRead;
			float				fAnchorLogLux;
				// where the display was last set for, < 0 none
			float				fOffset;
				// the user's own change to the mapping
			float				fLastSet;
				// what was set last (as the display reads it back), < 0
				// nothing yet
			float				fTarget;
				// < 0 when not on the way to a level
			bool				fOffsetLoaded;
};


#endif	// _AMBIENT_BRIGHTNESS_H
