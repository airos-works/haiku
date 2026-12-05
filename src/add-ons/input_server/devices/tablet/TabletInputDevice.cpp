/*
 * Copyright 2004-2011, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Stefano Ceccherini (stefano.ceccherini@gmail.com)
 *		Jérôme Duval
 *		Axel Dörfler, axeld@pinc-software.de
 *		Clemens Zeidler, haiku@clemens-zeidler.de
 *		Stephan Aßmus, superstippi@gmx.de
 *		Michael Lotz, mmlr@mlotz.ch
 */


#include "TabletInputDevice.h"

#include <errno.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <Autolock.h>
#include <Debug.h>
#include <Directory.h>
#include <Input.h>
#include <Entry.h>
#include <NodeMonitor.h>
#include <Path.h>
#include <String.h>

#include <kb_mouse_settings.h>
#include <keyboard_mouse_driver.h>


#undef TRACE
//#define TRACE_TABLET_DEVICE
#ifdef TRACE_TABLET_DEVICE

#include <private/shared/FunctionTracer.h>

	static int32 sFunctionDepth = -1;
#	define CALLED(x...)	FunctionTracer _ft(debug_printf, this, \
								__PRETTY_FUNCTION__, sFunctionDepth)
#	define TRACE(x...)	do { BString _to; \
							_to.Append(' ', (sFunctionDepth + 1) * 2); \
							debug_printf("%p -> %s", this, _to.String()); \
							debug_printf(x); } while (0)
#	define LOG_EVENT(text...) do {} while (0)
#	define LOG_ERR(text...) TRACE(text)
#else
#	define TRACE(x...) do {} while (0)
#	define CALLED(x...) TRACE(x)
#	define LOG_ERR(x...) debug_printf(x)
#	define LOG_EVENT(x...) TRACE(x)
#endif


const static uint32 kTabletThreadPriority = B_FIRST_REAL_TIME_PRIORITY + 4;
const static char* kTabletDevicesDirectory = "/dev/input/tablet";


class TabletDevice {
public:
								TabletDevice(TabletInputDevice& target,
									const char* path);
								~TabletDevice();

			status_t			Start();
			void				Stop();

			status_t			UpdateSettings();

			const char*			Path() const { return fPath.String(); }
			input_device_ref*	DeviceRef() { return &fDeviceRef; }

private:
			char*				_BuildShortName() const;

	static	status_t			_ControlThreadEntry(void* arg);
			void				_ControlThread();
			void				_ControlThreadCleanup();
			void				_UpdateSettings();

			void				_SendContacts(const touchscreen_movement& previous,
									const touchscreen_movement& current, bool canceled = false);
			BMessage*			_BuildMouseMessage(uint32 what,
									uint64 when, uint32 buttons,
									float xPosition, float yPosition) const;

private:
			TabletInputDevice&	fTarget;
			BString				fPath;
			int					fDevice;
			bool				fTouchscreen = false;
			bool				fDisplayDigitizer;
									// a touch screen or its pen: positions
									// are places on that display

			input_device_ref	fDeviceRef;
			mouse_settings		fSettings;

			thread_id			fThread;
	volatile bool				fActive;
	volatile bool				fUpdateSettings;
};


extern "C" BInputServerDevice*
instantiate_input_device()
{
	return new(std::nothrow) TabletInputDevice();
}


//	#pragma mark -


TabletDevice::TabletDevice(TabletInputDevice& target, const char* driverPath)
	:
	fTarget(target),
	fPath(driverPath),
	fDevice(-1),
	fDisplayDigitizer(false),
	fThread(-1),
	fActive(false),
	fUpdateSettings(false)
{
	CALLED();

	fDeviceRef.name = _BuildShortName();
	fDeviceRef.type = B_POINTING_DEVICE;
	fDeviceRef.cookie = this;
};


TabletDevice::~TabletDevice()
{
	CALLED();
	TRACE("delete\n");

	if (fActive)
		Stop();

	free(fDeviceRef.name);
}


status_t
TabletDevice::Start()
{
	CALLED();

	fDevice = open(fPath.String(), O_RDWR);
		// let the control thread handle any error on opening the device

	char threadName[B_OS_NAME_LENGTH];
	snprintf(threadName, B_OS_NAME_LENGTH, "%s watcher", fDeviceRef.name);

	fThread = spawn_thread(_ControlThreadEntry, threadName,
		kTabletThreadPriority, (void*)this);

	status_t status;
	if (fThread < 0)
		status = fThread;
	else {
		fActive = true;
		status = resume_thread(fThread);
	}

	if (status < B_OK) {
		LOG_ERR("%s: can't spawn/resume watching thread: %s\n",
			fDeviceRef.name, strerror(status));
		if (fDevice >= 0)
			close(fDevice);

		return status;
	}

	return fDevice >= 0 ? B_OK : B_ERROR;
}


void
TabletDevice::Stop()
{
	CALLED();

	fActive = false;
		// this will stop the thread as soon as it reads the next packet

	close(fDevice);
	fDevice = -1;

	if (fThread >= 0) {
		// unblock the thread, which might wait on a semaphore.
		suspend_thread(fThread);
		resume_thread(fThread);

		status_t dummy;
		wait_for_thread(fThread, &dummy);
	}
}


status_t
TabletDevice::UpdateSettings()
{
	CALLED();

	if (fThread < 0)
		return B_ERROR;

	// trigger updating the settings in the control thread
	fUpdateSettings = true;

	return B_OK;
}


char*
TabletDevice::_BuildShortName() const
{
	BString string(fPath);
	BString name;

	int32 slash = string.FindLast("/");
	string.CopyInto(name, slash + 1, string.Length() - slash);
	int32 index = atoi(name.String()) + 1;

	int32 previousSlash = string.FindLast("/", slash);
	string.CopyInto(name, previousSlash + 1, slash - previousSlash - 1);

	if (name.Length() < 4)
		name.ToUpper();
	else
		name.Capitalize();

	name << " Tablet " << index;
	return strdup(name.String());
}


// #pragma mark - control thread


status_t
TabletDevice::_ControlThreadEntry(void* arg)
{
	TabletDevice* device = (TabletDevice*)arg;
	device->_ControlThread();
	return B_OK;
}


void
TabletDevice::_ControlThread()
{
	CALLED();

	if (fDevice < 0) {
		_ControlThreadCleanup();
		return;
	}

	_UpdateSettings();
	fDisplayDigitizer = ioctl(fDevice, MS_IS_DISPLAY_DIGITIZER, NULL, 0) == 0;

	fTouchscreen = ioctl(fDevice, MS_READ_TOUCHSCREEN, NULL, 0) == 0;
	touchscreen_movement previous = {};
	static const bigtime_t kTransferDelay = 1000000 / 125;
		// 125 transfers per second should be more than enough
	bigtime_t nextTransferTime = system_time() + kTransferDelay;
	uint32 lastButtons = 0;
	float lastXPosition = 0;
	float lastYPosition = 0;

	while (fActive) {
		touchscreen_movement sample = {};
		tablet_movement& movements = sample.pointer;

		snooze_until(nextTransferTime, B_SYSTEM_TIMEBASE);
		nextTransferTime += kTransferDelay;

		if (ioctl(fDevice, fTouchscreen ? MS_READ_TOUCHSCREEN : MS_READ, &sample,
				fTouchscreen ? sizeof(sample) : sizeof(movements)) != B_OK) {
			LOG_ERR("Tablet device exiting, %s\n", strerror(errno));
			break;
		}

		if (fTouchscreen) {
			if (sample.count > kMaxTouchscreenContacts)
				continue;
			if (previous.count == 0 && sample.count > 0) {
				// Hit-test the first contact before delivering this frame. A
				// second finger can land in another view or another window.
				BMessage* moved = _BuildMouseMessage(B_MOUSE_MOVED, movements.timestamp,
					0, movements.xpos, movements.ypos);
				if (moved != NULL)
					fTarget.EnqueueMessage(moved);
				lastXPosition = movements.xpos;
				lastYPosition = movements.ypos;
			}
			if (previous.count != 0 || sample.count != 0)
				_SendContacts(previous, sample);
			previous = sample;
		}

		// take care of updating the settings first, if necessary
		if (fUpdateSettings) {
			fUpdateSettings = false;
			_UpdateSettings();
		}

		LOG_EVENT("%s: buttons: 0x%lx, x: %f, y: %f, clicks: %ld, contact: %c, "
			"pressure: %f, wheel_x: %ld, wheel_y: %ld, eraser: %c, "
			"tilt: %f/%f\n", fDeviceRef.name, movements.buttons, movements.xpos,
			movements.ypos, movements.clicks, movements.has_contact ? 'y' : 'n',
			movements.pressure, movements.wheel_xdelta, movements.wheel_ydelta,
			movements.eraser ? 'y' : 'n', movements.tilt_x, movements.tilt_y);

		// Only send messages when pen is in range

		if (movements.has_contact) {
			// Send single messages for each event

			movements.buttons |= (movements.switches & B_TIP_SWITCH);
			movements.buttons |= (movements.switches & B_BARREL_SWITCH) >> 1;
			bool eraser = (movements.switches & B_ERASER) != 0;

			uint32 buttons = lastButtons ^ movements.buttons;
			if (buttons != 0) {
				bool pressedButton = (buttons & movements.buttons) > 0;

				// A pen hovers to where it then presses; a finger on a touch
				// screen is just there. app_server takes the position of a
				// press from the last move, so the move goes first: else
				// the press lands where the last finger was lifted.
				if (pressedButton && (movements.xpos != lastXPosition
						|| movements.ypos != lastYPosition)) {
					BMessage* moved = _BuildMouseMessage(B_MOUSE_MOVED,
						movements.timestamp, lastButtons, movements.xpos,
						movements.ypos);
					if (moved != NULL) {
						moved->AddFloat("be:tablet_x", movements.xpos);
						moved->AddFloat("be:tablet_y", movements.ypos);
						moved->AddFloat("be:tablet_pressure", 0);
						moved->AddInt32("be:tablet_eraser", eraser);
						fTarget.EnqueueMessage(moved);
						lastXPosition = movements.xpos;
						lastYPosition = movements.ypos;
					}
				}

				BMessage* message = _BuildMouseMessage(
					pressedButton ? B_MOUSE_DOWN : B_MOUSE_UP,
					movements.timestamp, movements.buttons, movements.xpos,
					movements.ypos);
				if (message != NULL) {
					if (pressedButton) {
						message->AddInt32("clicks", movements.clicks);
						LOG_EVENT("B_MOUSE_DOWN\n");
					} else
						LOG_EVENT("B_MOUSE_UP\n");

					fTarget.EnqueueMessage(message);
					lastButtons = movements.buttons;
				}
			}

			if (movements.xpos != lastXPosition
				|| movements.ypos != lastYPosition) {
				BMessage* message = _BuildMouseMessage(B_MOUSE_MOVED,
					movements.timestamp, movements.buttons, movements.xpos,
					movements.ypos);
				if (message != NULL) {
					message->AddFloat("be:tablet_x", movements.xpos);
					message->AddFloat("be:tablet_y", movements.ypos);
					message->AddFloat("be:tablet_pressure", movements.pressure);
					message->AddInt32("be:tablet_eraser", eraser);

					if (movements.tilt_x != 0.0 || movements.tilt_y != 0.0) {
						message->AddFloat("be:tablet_tilt_x", movements.tilt_x);
						message->AddFloat("be:tablet_tilt_y", movements.tilt_y);
					}

					fTarget.EnqueueMessage(message);
					lastXPosition = movements.xpos;
					lastYPosition = movements.ypos;
				}
			}

			if (movements.wheel_ydelta != 0 || movements.wheel_xdelta != 0) {
				BMessage* message = new BMessage(B_MOUSE_WHEEL_CHANGED);
				if (message == NULL)
					continue;

				if (message->AddInt64("when", movements.timestamp) == B_OK
					&& message->AddFloat("be:wheel_delta_x",
						movements.wheel_xdelta) == B_OK
					&& message->AddFloat("be:wheel_delta_y",
						movements.wheel_ydelta) == B_OK
					&& message->AddInt32("be:device_subtype",
						B_TABLET_POINTING_DEVICE) == B_OK)
					fTarget.EnqueueMessage(message);
				else
					delete message;
			}
		}
	}
	if (previous.count != 0) {
		touchscreen_movement released = {};
		released.pointer.timestamp = system_time();
		_SendContacts(previous, released, true);
		BMessage* up = _BuildMouseMessage(B_MOUSE_UP, released.pointer.timestamp,
			0, lastXPosition, lastYPosition);
		if (up != NULL)
			fTarget.EnqueueMessage(up);
	}
	_ControlThreadCleanup();
}


void
TabletDevice::_ControlThreadCleanup()
{
	// NOTE: Only executed when the control thread detected an error
	// and from within the control thread!

	if (fActive) {
		fThread = -1;
		fTarget._RemoveDevice(fPath.String());
	} else {
		// In case active is already false, another thread
		// waits for this thread to quit, and may already hold
		// locks that _RemoveDevice() wants to acquire. In other
		// words, the device is already being removed, so we simply
		// quit here.
	}
}


void
TabletDevice::_UpdateSettings()
{
	CALLED();

	if (get_click_speed(fDeviceRef.name, &fSettings.click_speed) != B_OK)
		LOG_ERR("error when get_click_speed\n");
	else
		ioctl(fDevice, MS_SET_CLICKSPEED, &fSettings.click_speed, sizeof(bigtime_t));
}


static bool
has_contact(const touchscreen_movement& sample, uint32 id)
{
	for (uint32 i = 0; i < sample.count; i++) {
		if (sample.contacts[i].id == id)
			return true;
	}
	return false;
}


void
TabletDevice::_SendContacts(const touchscreen_movement& previous,
	const touchscreen_movement& current, bool canceled)
{
	BMessage* event = new BMessage('mTFr');
	event->AddInt64("when", current.pointer.timestamp);
	event->AddInt32("device", fThread);
	event->AddInt32("phase", previous.count == 0 ? B_WHEEL_PHASE_BEGAN
		: current.count == 0 ? B_WHEEL_PHASE_ENDED : B_WHEEL_PHASE_CHANGED);
	event->AddInt32("active", current.count);
	if (canceled)
		event->AddBool("canceled", true);

	auto append = [&](const touchscreen_contact& contact, int32 phase) {
		event->AddInt32("id", contact.id);
		event->AddPoint("where", BPoint(contact.x, contact.y));
		event->AddInt32("contact phase", phase);
	};
	for (uint32 i = 0; i < current.count; i++) {
		const touchscreen_contact& contact = current.contacts[i];
		append(contact, has_contact(previous, contact.id)
			? B_WHEEL_PHASE_CHANGED : B_WHEEL_PHASE_BEGAN);
	}
	for (uint32 i = 0; i < previous.count; i++) {
		if (!has_contact(current, previous.contacts[i].id))
			append(previous.contacts[i], B_WHEEL_PHASE_ENDED);
	}
	fTarget.EnqueueMessage(event);
}


BMessage*
TabletDevice::_BuildMouseMessage(uint32 what, uint64 when, uint32 buttons,
	float xPosition, float yPosition) const
{
	BMessage* message = new BMessage(what);
	if (message == NULL)
		return NULL;

	if (message->AddInt64("when", when) < B_OK
		|| message->AddInt32("buttons", buttons) < B_OK
		|| message->AddFloat("x", xPosition) < B_OK
		|| message->AddFloat("y", yPosition) < B_OK
		|| message->AddInt32("be:device_subtype",
			B_TABLET_POINTING_DEVICE) < B_OK) {
		delete message;
		return NULL;
	}
	// input_server maps these to the display the digitizer is part of
	if (fTouchscreen)
		message->AddInt32("be:touch_device", fThread);
	if (fDisplayDigitizer)
		message->AddBool("be:display_digitizer", true);

	return message;
}


//	#pragma mark -


TabletInputDevice::TabletInputDevice()
	:
	fDevices(2),
	fDeviceListLock("TabletInputDevice list")
{
	CALLED();

	StartMonitoringDevice(kTabletDevicesDirectory);
	_RecursiveScan(kTabletDevicesDirectory);
}


TabletInputDevice::~TabletInputDevice()
{
	CALLED();

	StopMonitoringDevice(kTabletDevicesDirectory);
	fDevices.MakeEmpty();
}


status_t
TabletInputDevice::InitCheck()
{
	CALLED();

	return BInputServerDevice::InitCheck();
}


status_t
TabletInputDevice::Start(const char* name, void* cookie)
{
	CALLED();

	TabletDevice* device = (TabletDevice*)cookie;

	return device->Start();
}


status_t
TabletInputDevice::Stop(const char* name, void* cookie)
{
	TRACE("%s(%s)\n", __PRETTY_FUNCTION__, name);

	TabletDevice* device = (TabletDevice*)cookie;
	device->Stop();

	return B_OK;
}


status_t
TabletInputDevice::Control(const char* name, void* cookie,
	uint32 command, BMessage* message)
{
	TRACE("%s(%s, code: %" B_PRIu32 ")\n", __PRETTY_FUNCTION__, name, command);

	TabletDevice* device = (TabletDevice*)cookie;

	if (command == B_NODE_MONITOR)
		return _HandleMonitor(message);

	if (command == B_CLICK_SPEED_CHANGED)
		return device->UpdateSettings();

	return B_BAD_VALUE;
}


status_t
TabletInputDevice::_HandleMonitor(BMessage* message)
{
	CALLED();

	const char* path;
	int32 opcode;
	if (message->FindInt32("opcode", &opcode) != B_OK
		|| (opcode != B_ENTRY_CREATED && opcode != B_ENTRY_REMOVED)
		|| message->FindString("path", &path) != B_OK)
		return B_BAD_VALUE;

	if (opcode == B_ENTRY_CREATED)
		return _AddDevice(path);

	// Don't handle B_ENTRY_REMOVED, let the control thread take care of it.
	return B_OK;
}


void
TabletInputDevice::_RecursiveScan(const char* directory)
{
	CALLED();

	BEntry entry;
	BDirectory dir(directory);
	while (dir.GetNextEntry(&entry) == B_OK) {
		BPath path;
		entry.GetPath(&path);

		if (entry.IsDirectory())
			_RecursiveScan(path.Path());
		else
			_AddDevice(path.Path());
	}
}


TabletDevice*
TabletInputDevice::_FindDevice(const char* path) const
{
	CALLED();

	for (int32 i = fDevices.CountItems() - 1; i >= 0; i--) {
		TabletDevice* device = fDevices.ItemAt(i);
		if (strcmp(device->Path(), path) == 0)
			return device;
	}

	return NULL;
}


status_t
TabletInputDevice::_AddDevice(const char* path)
{
	CALLED();

	BAutolock _(fDeviceListLock);

	_RemoveDevice(path);

	TabletDevice* device = new(std::nothrow) TabletDevice(*this, path);
	if (device == NULL) {
		TRACE("No memory\n");
		return B_NO_MEMORY;
	}

	if (!fDevices.AddItem(device)) {
		TRACE("No memory in list\n");
		delete device;
		return B_NO_MEMORY;
	}

	input_device_ref* devices[2];
	devices[0] = device->DeviceRef();
	devices[1] = NULL;

	TRACE("adding path: %s, name: %s\n", path, devices[0]->name);

	return RegisterDevices(devices);
}


status_t
TabletInputDevice::_RemoveDevice(const char* path)
{
	CALLED();

	BAutolock _(fDeviceListLock);

	TabletDevice* device = _FindDevice(path);
	if (device == NULL) {
		TRACE("%s not found\n", path);
		return B_ENTRY_NOT_FOUND;
	}

	input_device_ref* devices[2];
	devices[0] = device->DeviceRef();
	devices[1] = NULL;

	TRACE("removing path: %s, name: %s\n", path, devices[0]->name);

	UnregisterDevices(devices);

	fDevices.RemoveItem(device);

	return B_OK;
}
