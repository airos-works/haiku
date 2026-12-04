/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _NEURAL_ROSTER_PRIVATE_H
#define _NEURAL_ROSTER_PRIVATE_H


#include <Locker.h>
#include <ObjectList.h>
#include <String.h>

#include <add-ons/neural/NeuralBackend.h>
#include <neural/NeuralRoster.h>


class BLooper;


namespace BPrivate {


/*!	Whether a device timed at \a deviceTime is the better choice than the
	CPU at \a cpuTime: faster by a tenth at least. A few runs one after the
	other flatter a device (a graphics processor clocks up, and idles in
	between when it is used for real); the CPU costs no device to wake
	and no copies, so a near tie is the CPU's. */
static inline bool
neural_device_wins(bigtime_t deviceTime, bigtime_t cpuTime)
{
	return deviceTime * 10 < cpuTime * 9;
}


class NeuralGraphData;


//! The identifier of the kit's own CPU device.
extern const char* const kNeuralCPUDeviceID;


/*!	What is behind BNeuralRoster: the loaded back ends and their devices.
*/
class NeuralRosterData {
public:
	struct Backend {
		BString				name;
		BString				path;
		image_id			image;
		BNeuralBackend*		backend;
	};

	struct Device {
		BNeuralDevice		device;
		Backend*			backend;
			// NULL: the CPU
		int32				index;
		int32				priority;
	};

	static	NeuralRosterData*	Default();

			status_t			Rescan();

	/*!	Adds a back end that is part of the calling program instead of an
		add-on (tests do that) and looks for its devices. The roster owns
		it from then on. */
			status_t			AddBackend(BNeuralBackend* backend);

			int32				CountDevices();
			status_t			GetDeviceAt(int32 index,
									BNeuralDevice* device);
			status_t			FindDevice(const char* id,
									BNeuralDevice* device);
			bool				IsAvailable(const char* id);

	/*!	The back end of a device and the device's number there; a NULL
		back end with B_OK is the CPU. */
			status_t			GetBackend(const char* id,
									BNeuralBackend** _backend,
									int32* _index);
			status_t			GetDeviceDetails(const char* id,
									BMessage* details);
	/*!	Which operators the device runs (supported has one entry per
		operator); returns how many, or an error. */
			int32				GetSupportedOperators(const char* id,
									const NeuralGraphData* graph,
									bool* supported);

			status_t			GetDefaultDevice(BNeuralDevice* device,
									uint32 flags,
									const NeuralGraphData* graph);

	/*!	Whether the user named this device (settings, NEURAL_DEVICE):
		the kit then neither questions nor times the choice. */
			bool				IsPreferred(const char* id);

	/*!	What was measured of a device against the CPU on a model (the
		first session of a model the kit chose a device for times both,
		see BNeuralSession::SetTo()). B_NAME_NOT_FOUND when nothing was;
		timing is off with "compare_devices false" in the settings or
		NEURAL_COMPARE_DEVICES=0, then B_NOT_ALLOWED. */
			status_t			GetSpeedVerdict(const NeuralGraphData* graph,
									const char* id, bool* _deviceFaster);
			void				SetSpeedVerdict(const NeuralGraphData* graph,
									const char* id, bigtime_t deviceTime,
									bigtime_t cpuTime);

			status_t			StartWatching(const BMessenger& target);
			status_t			StopWatching(const BMessenger& target);

	static	void				InitDevice(BNeuralDevice& device,
									const char* id, const char* name,
									const char* vendor, const char* backend,
									neural_device_kind kind, uint32 flags);

private:
								NeuralRosterData();

	static	void				_Create();
			void				_LoadBackends();
			void				_LoadBackend(const char* path);
			void				_CollectDevices(
									BObjectList<Device, true>& devices);
			Device*				_FindDevice(const char* id);
			void				_ReadSettings();
			void				_Notify(uint32 what, const Device& device);
			uint64				_DeviceIdentity(const char* id);
			void				_LoadSpeeds();
			void				_SaveSpeeds();

			struct Speed {
				uint64			model;
				uint64			device;
				bigtime_t		device_time;
				bigtime_t		cpu_time;
				BString			id;
			};

			BLocker				fLock;
			bool				fLoaded;
			BObjectList<Backend, true> fBackends;
			BObjectList<Device, true> fDevices;
			BObjectList<BMessenger, true> fWatchers;
			BLooper*			fWatchLooper;
			BString				fPreferredDevice;
			BString				fDisabledBackends;
			bool				fCompareDevices;
			bool				fSpeedsLoaded;
			BObjectList<Speed, true> fSpeeds;
};


}	// namespace BPrivate


#endif	// _NEURAL_ROSTER_PRIVATE_H
