/*
 * Copyright 2003-2006, Haiku Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Michael Lotz <mmlr@mlotz.ch>
 *		Niels S. Reedijk
 */


#include "usb_private.h"

#include <stdarg.h>
#include <stdio.h>

#include <algorithm>

#include <StackOrHeapArray.h>

#include <kdevice_manager.h>


// Resets of a port in a row: a device that still fails after that is broken.
static const uint8 kMaxPlatformResets = 3;

// A device that failed to enumerate is tried again after a pause that doubles
// with each failure in a row, from 4 s to 64 s.
static const bigtime_t kEnumerationRetryDelay = 4000000;
static const uint8 kMaxEnumerationRetryShift = 4;

// After an over-current a port is powered again at most this many times,
// until a device is disconnected from it while it has its power.
static const uint8 kMaxOverCurrentRepowers = 3;

// A hub that answers no port status request on this many explore rounds in a
// row has stopped answering (the hub inside a VIA VL805 does after a device
// on one of its ports is power cycled: every control transfer to it ends in
// a transaction error). It is set up again through its parent's port, at
// most kMaxHubResets times until it is disconnected or has answered again
// on kHubAnswerPasses explore rounds in a row (a hub soldered to the board
// is never disconnected); Linux resets such a hub as well.
static const uint32 kHubStatusFailures = 5;
static const uint8 kMaxHubResets = 3;
static const uint8 kHubAnswerPasses = 60;

// A hub that did not report this many changes, which only the regular check
// of its ports found, is asked for them in every round.
static const uint8 kMaxMissedChanges = 3;


Hub::Hub(Object *parent, int8 hubAddress, uint8 hubPort,
	usb_device_descriptor &desc, int8 deviceAddress, usb_speed speed,
	uint8 depth, void *controllerCookie)
	:	Device(parent, hubAddress, hubPort, desc, deviceAddress, speed,
			depth, controllerCookie),
		fInterruptPipe(NULL),
		fPortCount(0),
		fPowerOnToPowerGood(0),
		fDebounceInitialPorts(depth == 0 && speed >= USB_SPEED_SUPERSPEED),
		fPowerOnTime(0),
		fInterruptQueued(0),
		fReportsChanges(0),
		fChangeReported(0),
		fMissedChanges(0),
		fPortsQuiet(false),
		fPortCheck(false),
		fNextPortCheck(0),
		fResumeCount(0),
		fUnansweredExplores(0),
		fEnumeratingPort(0),
		fAnswerPasses(0)
{
	TRACE("creating hub\n");

	memset(fPlatformResets, 0, sizeof(fPlatformResets));
	memset(fEnumerationFailures, 0, sizeof(fEnumerationFailures));
	memset(fNextEnumeration, 0, sizeof(fNextEnumeration));
	memset(fNextWarmReset, 0, sizeof(fNextWarmReset));
	memset(fWarmResets, 0, sizeof(fWarmResets));
	memset(fOverCurrentRepowers, 0, sizeof(fOverCurrentRepowers));
	memset(fReenumerate, 0, sizeof(fReenumerate));
	memset(fHubResets, 0, sizeof(fHubResets));
	for (int32 i = 0; i < USB_MAX_PORT_COUNT; i++)
		fChildren[i] = NULL;

	if (!fInitOK) {
		TRACE_ERROR("device failed to initialize\n");
		return;
	}

	// Set to false again for the hub init.
	fInitOK = false;

	if (fDeviceDescriptor.device_class != 9) {
		TRACE_ERROR("wrong class! bailing out\n");
		return;
	}

	TRACE("getting hub descriptor...\n");
	size_t actualLength;
	usb_hub_descriptor hubDescriptor;
	usb_hub_ss_descriptor hubSsDescriptor;
#ifdef TRACE_USB
	usb_hub_descriptor* descriptor = &hubDescriptor;
#endif
	if (speed >= USB_SPEED_SUPERSPEED) {
		status_t status;
		if (depth > 0) {
			status = DefaultPipe()->SendRequest(USB_REQTYPE_DEVICE_OUT | USB_REQTYPE_CLASS,
				USB_REQUEST_SET_HUB_DEPTH, depth - 1, 0, 0, NULL, 0, NULL);
			if (status < B_OK) {
				TRACE_ERROR("error setting hub depth %s\n", strerror(status));
				return;
			}
		}
#ifdef TRACE_USB
		descriptor = (usb_hub_descriptor*)&hubSsDescriptor;
#endif
		memset(&hubSsDescriptor, 0, sizeof(hubSsDescriptor));
		status = GetDescriptor(USB_DESCRIPTOR_HUB_SS, 0, 0,
			(void *)&hubSsDescriptor, sizeof(hubSsDescriptor), &actualLength);
		if (status < B_OK || actualLength != 12) {
			TRACE_ERROR("error getting hub descriptor %s\n", strerror(status));
			return;
		}

		// An external SuperSpeed hub has at most 15 ports, but an xHCI root
		// hub (depth 0) reports every port of the controller through this
		// descriptor: USB 2 and USB 3 ports together, 22 on an AMD X399
		// chipset. Clamping those to 16 left the devices on the upper ports
		// unseen (the board's internal USB 2 header, with the Bluetooth
		// radio, is on port 20).
		const uint8 maxPorts = depth == 0 ? USB_MAX_PORT_COUNT : 16;
		if (hubSsDescriptor.num_ports > maxPorts) {
			TRACE_ALWAYS("hub supports more ports than we do (%d vs. %d)\n",
				hubSsDescriptor.num_ports, maxPorts);
			hubSsDescriptor.num_ports = maxPorts;
		}
		fPortCount = hubSsDescriptor.num_ports;
		fPowerOnToPowerGood = hubSsDescriptor.power_on_to_power_good;
	} else {
		memset(&hubDescriptor, 0, sizeof(hubDescriptor));
		status_t status = GetDescriptor(USB_DESCRIPTOR_HUB, 0, 0,
			(void *)&hubDescriptor, sizeof(hubDescriptor), &actualLength);

		// we need at least 8 bytes
		if (status < B_OK || actualLength < 8) {
			TRACE_ERROR("error getting hub descriptor\n");
			return;
		}

		if (hubDescriptor.num_ports > 127) {
			TRACE_ALWAYS("hub supports more ports than we do (%d vs. %d)\n",
				hubDescriptor.num_ports, 127);
			hubDescriptor.num_ports = 127;
		}
		fPortCount = hubDescriptor.num_ports;
		fPowerOnToPowerGood = hubDescriptor.power_on_to_power_good;
	}

	TRACE("hub descriptor (%ld bytes):\n", actualLength);
	TRACE("\tlength:..............%d\n", descriptor->length);
	TRACE("\tdescriptor_type:.....0x%02x\n", descriptor->descriptor_type);
	TRACE("\tnum_ports:...........%d\n", descriptor->num_ports);
	TRACE("\tcharacteristics:.....0x%04x\n", descriptor->characteristics);
	TRACE("\tpower_on_to_power_g:.%d\n", descriptor->power_on_to_power_good);
	TRACE("\tmax_power:...........%d\n", descriptor->max_power);
	if (speed >= USB_SPEED_SUPERSPEED) {
		TRACE("\tdelay:...............%d\n", hubSsDescriptor.delay);
		TRACE("\tdecode_latency:......0x%04x\n", hubSsDescriptor.decode_latency);
		TRACE("\tdevice_removeable:...0x%02x\n", hubSsDescriptor.device_removeable);
	} else {
		TRACE("\tpower_control_mask:..0x%02x\n", hubDescriptor.power_control_mask);
		TRACE("\tdevice_removeable:...0x%02x\n", hubDescriptor.device_removeable);
	}
	// (a device that calls itself a hub need not have the interface and the
	// endpoint of one)
	const usb_configuration_info *configuration = Configuration();
	const usb_interface_info *interface = configuration != NULL
			&& configuration->interface_count > 0
		? configuration->interface[0].active : NULL;
	Object *object = interface != NULL && interface->endpoint_count > 0
		? GetStack()->GetObject(interface->endpoint[0].handle) : NULL;
	if (object != NULL && (object->Type() & USB_OBJECT_INTERRUPT_PIPE) != 0) {
		fInterruptPipe = (InterruptPipe *)object;
		_QueueStatusInterrupt();
	} else {
		TRACE_ALWAYS("no interrupt pipe found\n");
	}
	if (object != NULL)
		object->ReleaseReference();

	// The parent enumerates the other devices before exploring this hub.
	// Let that work run during the power-up delay. Root hubs still power
	// their ports immediately.
	if (depth == 0)
		_PowerOnPorts();
	else
		fPowerOnTime = system_time() + USB_DELAY_HUB_POWER_UP;

	fInitOK = true;
	TRACE("initialised ok\n");
}


Hub::~Hub()
{
	delete fInterruptPipe;
}


void
Hub::_PowerOnPorts()
{
	// Enable port power on all ports
	for (int32 i = 0; i < fPortCount; i++) {
		status_t status = DefaultPipe()->SendRequest(USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_OUT,
			USB_REQUEST_SET_FEATURE, PORT_POWER, i + 1, 0, NULL, 0, NULL);

		if (status < B_OK)
			TRACE_ERROR("power up failed on port %" B_PRId32 "\n", i);
	}

	// Wait for power to stabilize
	snooze(fPowerOnToPowerGood * 2000);
}


status_t
Hub::Changed(change_item **changeList, bool added)
{
	status_t result = Device::Changed(changeList, added);
	if (added || result < B_OK)
		return result;

	for (int32 i = 0; i < fPortCount; i++) {
		if (fChildren[i] == NULL)
			continue;

		fChildren[i]->Changed(changeList, false);
		fChildren[i] = NULL;
	}

	return B_OK;
}


uint8
Hub::PortOf(const Device* child) const
{
	for (uint8 i = 0; i < fPortCount; i++) {
		if (fChildren[i] == child)
			return i + 1;
	}
	return 0;
}


status_t
Hub::UpdatePortStatus(uint8 index)
{
	// get the current port status
	size_t actualLength = 0;
	status_t result = DefaultPipe()->SendRequest(USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_IN,
		USB_REQUEST_GET_STATUS, 0, index + 1, sizeof(usb_port_status),
		(void *)&fPortStatus[index], sizeof(usb_port_status), &actualLength);

	if (result < B_OK || actualLength < sizeof(usb_port_status)) {
		TRACE_ERROR("error updating port status\n");
		return B_ERROR;
	}

	return B_OK;
}


status_t
Hub::ResetPort(uint8 index)
{
	// A hub may disable a port again right after its reset (the enable
	// change set; seen with a low speed keyboard behind a Genesys hub). Such
	// a port gets another reset, like in Linux' hub_port_reset(), and a port
	// that stays disabled is not addressed: a VL805 (Raspberry Pi 4) that ran
	// an Address Device for a device behind a disabled port fails every later
	// one for a low or full speed device with a Context State error, until
	// the next boot. The root hubs of the older controllers are left out: an
	// EHCI port stays disabled after the reset of a full speed device on
	// purpose, as that one goes to a companion controller. An xHCI root port
	// has no such excuse. One that is still disabled after its reset has a
	// device that did not come up: typically a high speed one whose
	// handshake the port does not see through (cable, connector), which the
	// controller reports as gone at the end of the reset and as back at full
	// speed a moment later. Addressing it then only fails ("unable to set
	// address"), every time.
	static const int32 kResetTries = 5;
	const bool rootHub = GetBusManager()->GetRootHub() == this;
	const bool checked = !rootHub
		|| strcmp(GetBusManager()->TypeName(), "xhci") == 0;
	status_t result = B_ERROR;
	for (int32 try_ = 0; try_ < kResetTries; try_++) {
		result = _ResetPortOnce(index);
		if (result != B_OK || !checked)
			return result;

		result = UpdatePortStatus(index);
		if (result != B_OK)
			return result;

		if ((fPortStatus[index].status & PORT_STATUS_CONNECTION) == 0
			|| (fPortStatus[index].status & PORT_STATUS_ENABLE) != 0)
			return B_OK;

		TRACE("port %d: not enabled after the reset (%#x, %#x), resetting it "
			"again\n", index, fPortStatus[index].status,
			fPortStatus[index].change);
		if ((fPortStatus[index].change & PORT_STATUS_ENABLE) != 0) {
			DefaultPipe()->SendRequest(USB_REQTYPE_CLASS
				| USB_REQTYPE_OTHER_OUT, USB_REQUEST_CLEAR_FEATURE,
				C_PORT_ENABLE, index + 1, 0, NULL, 0, NULL);
		}
		snooze(USB_DELAY_PORT_RESET_LONG);
	}

	if (rootHub) {
		// What Linux says "Cannot enable. Maybe the USB cable is bad?" about.
		// The state the port is left in tells what failed: a high speed
		// device whose handshake did not go through is back at full speed.
		const uint16 status = fPortStatus[index].status;
		const char* speed = "full";
		if ((status & PORT_STATUS_POWER) == 0) {
			// a SuperSpeed port has PORT_STATUS_SS_POWER instead, in the
			// place of PORT_STATUS_LOW_SPEED
			speed = "SuperSpeed";
		} else if ((status & PORT_STATUS_HIGH_SPEED) != 0)
			speed = "high";
		else if ((status & PORT_STATUS_LOW_SPEED) != 0)
			speed = "low";
		_TraceEnumeration(index, "port %d: the device does not come up after "
			"a reset (%" B_PRId32 " tries; status %#06x, change %#06x: "
			"connected at %s speed, not enabled); the cable or the port may "
			"not carry its speed\n", index, kResetTries, status,
			fPortStatus[index].change, speed);
	} else {
		TRACE_ERROR("port %d stays disabled after %" B_PRId32 " resets\n",
			index, kResetTries);
	}
	return B_DEV_NOT_READY;
}


status_t
Hub::_ResetPortOnce(uint8 index)
{
	status_t result = DefaultPipe()->SendRequest(USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_OUT,
		USB_REQUEST_SET_FEATURE, PORT_RESET, index + 1, 0, NULL, 0, NULL);

	if (result < B_OK)
		return result;

	for (int32 i = 0; i < 10; i++) {
		snooze(USB_DELAY_PORT_RESET);

		result = UpdatePortStatus(index);
		if (result < B_OK)
			return result;

		if ((fPortStatus[index].change & PORT_STATUS_RESET) != 0
			|| (fPortStatus[index].status & PORT_STATUS_RESET) == 0) {
			// reset is done
			break;
		}
	}

	if ((fPortStatus[index].change & PORT_STATUS_RESET) == 0
			&& (fPortStatus[index].status & PORT_STATUS_RESET) != 0) {
		TRACE_ERROR("port %d won't reset (%#x, %#x)\n", index,
			fPortStatus[index].change, fPortStatus[index].status);
		return B_ERROR;
	}

	// clear the reset change
	result = DefaultPipe()->SendRequest(USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_OUT,
		USB_REQUEST_CLEAR_FEATURE, C_PORT_RESET, index + 1, 0, NULL, 0, NULL);
	if (result < B_OK)
		return result;

	// wait for reset recovery
	snooze(USB_DELAY_PORT_RESET_RECOVERY);
	TRACE("port %d was reset successfully\n", index);
	return B_OK;
}


/*!	The device on port \a index goes away on the next explore round, as if
	it was unplugged, and is set up again as a new one.
*/
void
Hub::RequestReenumerate(uint8 index)
{
	if (index < fPortCount) {
		fReenumerate[index] = true;
		atomic_set(&fChangeReported, 1);
	}
}


/*!	Called by a child hub that no longer answers: sets it up again through
	its port, unless that did not help kMaxHubResets times already.
*/
void
Hub::RequestHubReset(Hub* child)
{
	for (int32 i = 0; i < fPortCount; i++) {
		if (fChildren[i] != child)
			continue;

		if (fHubResets[i] >= kMaxHubResets) {
			TRACE_ERROR("port %" B_PRId32 ": the hub still does not answer "
				"after %u resets, leaving it\n", i, kMaxHubResets);
			return;
		}

		fHubResets[i]++;
		TRACE_ALWAYS("port %" B_PRId32 ": the hub does not answer any more, "
			"setting it up again (%u of %u)\n", i, fHubResets[i],
			kMaxHubResets);
		RequestReenumerate(i);
		return;
	}
}


/*!	Called by a child hub that answered on kHubAnswerPasses explore rounds
	in a row: the resets it took before helped, so it gets all of them again
	should it stop answering later.
*/
void
Hub::HubAnswering(Hub* child)
{
	for (int32 i = 0; i < fPortCount; i++) {
		if (fChildren[i] == child) {
			fHubResets[i] = 0;
			return;
		}
	}
}


status_t
Hub::DisablePort(uint8 index)
{
	return DefaultPipe()->SendRequest(USB_REQTYPE_CLASS
		| USB_REQTYPE_OTHER_OUT, USB_REQUEST_CLEAR_FEATURE, PORT_ENABLE,
		index + 1, 0, NULL, 0, NULL);
}



void
Hub::Explore(change_item **changeList)
{
	if (fPowerOnTime != 0) {
		snooze_until(fPowerOnTime, B_SYSTEM_TIMEBASE);
		_PowerOnPorts();
		fPowerOnTime = 0;
	}

	// A hub that answers no port status request (its link lost, say a
	// SuperSpeed hub whose lanes went to DisplayPort) is asked only every
	// 16th round after 8 rounds without an answer, not flooding its bus.
	static const uint32 kQuietAfter = 8;
	if (fUnansweredExplores >= kQuietAfter
		&& (++fUnansweredExplores - kQuietAfter) % 16 != 0) {
		return;
	}
	BStackOrHeapArray<bool, 32> stable(fDebounceInitialPorts ? fPortCount : 0);
	bool initial = fDebounceInitialPorts && stable.IsValid();
	fDebounceInitialPorts = false;
	if (initial)
		_DebounceInitialPorts(stable);

	const bool explorePorts = _PortsNeedExploring();
	bool answered = false;
	bool quiet = true;
	for (int32 i = 0; explorePorts && i < fPortCount; i++) {
		status_t result = UpdatePortStatus(i);
		if (result < B_OK) {
			quiet = false;
			continue;
		}
		answered = true;
		if (fPortStatus[i].change != 0)
			quiet = false;

		if (fReenumerate[i]) {
			// Asked for through reset_port(), or the hub on the port stopped
			// answering: drop the device as if it was unplugged; it is set
			// up again below, as a new one.
			fReenumerate[i] = false;
			if (fChildren[i] != NULL) {
				TRACE_ALWAYS("port %" B_PRId32 ": setting the device up "
					"again\n", i);
				fChildren[i]->Changed(changeList, false);
				fChildren[i] = NULL;
			}
		}

#ifdef TRACE_USB
		if (fPortStatus[i].change) {
			TRACE("port %" B_PRId32 ": status: 0x%04x; change: 0x%04x\n", i,
				fPortStatus[i].status, fPortStatus[i].change);
			TRACE("device at port %" B_PRId32 ": %p (%" B_PRId32 ")\n", i,
				fChildren[i], fChildren[i] != NULL
					? fChildren[i]->USBID() : 0);
		}
#endif

		// An empty port forgets the failures of the device it had.
		if ((fPortStatus[i].status & PORT_STATUS_CONNECTION) == 0) {
			fEnumerationFailures[i] = 0;
			fHubResets[i] = 0;

			// The hub cutting the power after an over-current disconnects
			// the device too, and may report that before the over-current
			// is handled below: only a port that still has its power and
			// no over-current clears the limit of the repowers, or a device
			// that trips every time would never reach it.
			if (_PortPowered(i)
				&& (fPortStatus[i].status & PORT_STATUS_OVER_CURRENT) == 0
				&& (fPortStatus[i].change & PORT_STATUS_OVER_CURRENT) == 0) {
				fOverCurrentRepowers[i] = 0;
			}
		}

		// A warm reset leaves the device on the port in its default state,
		// without its address: it is enumerated again (as after Linux'
		// hub_port_reset()).
		if ((fPortStatus[i].change & PORT_CHANGE_BH_PORT_RESET) != 0
			&& (fPortStatus[i].status & PORT_STATUS_CONNECTION) != 0
			&& fChildren[i] != NULL) {
			TRACE_ALWAYS("port %" B_PRId32 ": enumerating the device again "
				"after its warm reset\n", i);
			fChildren[i]->Changed(changeList, false);
			fChildren[i] = NULL;
		}

		if ((fPortStatus[i].change & PORT_STATUS_CONNECTION)
				|| ((fPortStatus[i].status & PORT_STATUS_CONNECTION)
					&& fChildren[i] == NULL)) {
			// Check the port again immediately before using its samples.
			// Leave any change after this read latched for the next scan.
			bool debounced = initial && stable[i]
				&& (fPortStatus[i].change & PORT_STATUS_CONNECTION) == 0;
			if (!debounced) {
				DefaultPipe()->SendRequest(USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_OUT,
					USB_REQUEST_CLEAR_FEATURE, C_PORT_CONNECTION, i + 1,
					0, NULL, 0, NULL);
			}

			if ((fPortStatus[i].status & PORT_STATUS_CONNECTION) != 0
				&& fChildren[i] == NULL && fEnumerationFailures[i] > 0
				&& system_time() < fNextEnumeration[i]) {
				// The device failed to enumerate, and its pause is not over.
				// A try can take seconds (5 s for a device that never answers
				// its descriptor request), and holds up the exploration of
				// every bus: at boot once per controller that is added. A
				// connection change does not end the pause, as a device that
				// does not answer may drop off and come back by itself.
			} else if (fPortStatus[i].status & PORT_STATUS_CONNECTION) {
				// new device attached!
				_TraceEnumeration(i, "port %" B_PRId32 ": new device "
					"connected\n", i);

				bool setupFailed = false;
				int32 retry = 2;
				while (retry--) {
					// wait for stable device power
					result = debounced ? B_OK : _DebouncePort(i);
					debounced = false;
					if (result != B_OK) {
						TRACE_ERROR("debouncing port %" B_PRId32
							" failed: %s\n", i, strerror(result));
						break;
					}

					// reset the port, this will also enable it
					result = ResetPort(i);
					if (result < B_OK) {
						// a port that stays disabled was reported already
						if (result != B_DEV_NOT_READY) {
							TRACE_ERROR("resetting port %" B_PRId32
								" failed\n", i);
						}
						break;
					}

					result = UpdatePortStatus(i);
					if (result < B_OK)
						break;

					if ((fPortStatus[i].status & PORT_STATUS_CONNECTION) == 0) {
						// device has vanished after reset, ignore
						TRACE("device disappeared on reset\n");
						break;
					}

					if (fChildren[i] != NULL) {
						TRACE_ERROR("new device on a port that is already in "
							"use\n");
						fChildren[i]->Changed(changeList, false);
						fChildren[i] = NULL;
					}

					// Determine the device speed.
					usb_speed speed;

					// PORT_STATUS_LOW_SPEED and PORT_STATUS_SS_POWER are the
					// same, but PORT_STATUS_POWER will not be set for SS
					// devices, hence this somewhat convoluted logic.
					if ((fPortStatus[i].status & PORT_STATUS_POWER) != 0) {
						if ((fPortStatus[i].status & PORT_STATUS_HIGH_SPEED) != 0)
							speed = USB_SPEED_HIGHSPEED;
						else if ((fPortStatus[i].status & PORT_STATUS_LOW_SPEED) != 0)
							speed = USB_SPEED_LOWSPEED;
						else
							speed = USB_SPEED_FULLSPEED;
					} else {
						// This must be a SuperSpeed device, which will
						// simply inherit our speed.
						speed = Speed();
					}
					if (speed > Speed())
						speed = Speed();

					// either let the device inherit our addresses (if we are
					// already potentially using a transaction translator) or
					// set ourselves as the hub when we might become the
					// transaction translator for the device.
					int8 hubAddress = HubAddress();
					uint8 hubPort = HubPort();
					if (Speed() == USB_SPEED_HIGHSPEED || Speed() >= USB_SPEED_SUPERSPEED) {
						hubAddress = DeviceAddress();
						hubPort = i + 1;
					}

					fEnumeratingPort = i + 1;
					Device *newDevice = GetBusManager()->AllocateDevice(this,
						hubAddress, hubPort, speed);
					fEnumeratingPort = 0;

					if (newDevice) {
						newDevice->Changed(changeList, true);
						fChildren[i] = newDevice;
						fPlatformResets[i] = 0;
						setupFailed = false;
						break;
					} else {
						// the device failed to setup correctly, disable the
						// port so that the device doesn't get in the way of
						// future addressing.
						DisablePort(i);
						setupFailed = true;
					}
				}

				if (fChildren[i] == NULL)
					_EnumerationFailed(i);
				else {
					if (fEnumerationFailures[i] > kMaxEnumerationRetryShift) {
						TRACE_ALWAYS("port %" B_PRId32 ": the device "
							"enumerated after %" B_PRIu8 " failed tries\n", i,
							fEnumerationFailures[i]);
					}
					fEnumerationFailures[i] = 0;
				}

				// An internal device that does not even take an address (an
				// Intel Bluetooth radio after a warm reboot) may have a reset
				// line the platform can pulse. Out of reset, it connects
				// again, and gets enumerated then, without a pause.
				if (setupFailed && GetBusManager()->GetRootHub() == this
					&& fPlatformResets[i] < kMaxPlatformResets) {
					fPlatformResets[i]++;
					if (GetBusManager()->PlatformResetPort(i) == B_OK)
						fEnumerationFailures[i] = 0;
				}
			} else {
				// Device removed...
				if (fChildren[i] != NULL) {
					TRACE_ALWAYS("port %" B_PRId32 ": device removed\n", i);
					TRACE("removing device %p\n", fChildren[i]);
					fChildren[i]->Changed(changeList, false);
					fChildren[i] = NULL;
				}
			}
		}

		if (fPortStatus[i].change & PORT_STATUS_ENABLE) {
			TRACE_ALWAYS("port %" B_PRId32 " %sabled\n", i,
				(fPortStatus[i].status & PORT_STATUS_ENABLE) ? "en" : "dis");
			DefaultPipe()->SendRequest(USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_OUT,
				USB_REQUEST_CLEAR_FEATURE, C_PORT_ENABLE, i + 1,
				0, NULL, 0, NULL);

			// A port with a device that the hardware disabled (after errors,
			// noise on the bus) stays useless: remove the device, the next
			// exploration enumerates it again, as Linux does.
			if ((fPortStatus[i].status & PORT_STATUS_ENABLE) == 0
				&& (fPortStatus[i].status & PORT_STATUS_CONNECTION) != 0
				&& fChildren[i] != NULL) {
				TRACE_ALWAYS("port %" B_PRId32 ": enumerating the disabled "
					"device again\n", i);
				fChildren[i]->Changed(changeList, false);
				fChildren[i] = NULL;
			}
		}

		// other port changes we do not really handle, report and clear them

		if (fPortStatus[i].change & PORT_STATUS_SUSPEND) {
			TRACE_ALWAYS("port %" B_PRId32 " is %ssuspended\n", i,
				(fPortStatus[i].status & PORT_STATUS_SUSPEND) ? "" : "not ");
			DefaultPipe()->SendRequest(USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_OUT,
				USB_REQUEST_CLEAR_FEATURE, C_PORT_SUSPEND, i + 1,
				0, NULL, 0, NULL);
		}

		if (fPortStatus[i].change & PORT_STATUS_OVER_CURRENT) {
			TRACE_ALWAYS("port %" B_PRId32 " is %sin an over current state\n",
				i, (fPortStatus[i].status & PORT_STATUS_OVER_CURRENT) ? "" : "not ");
			DefaultPipe()->SendRequest(USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_OUT,
				USB_REQUEST_CLEAR_FEATURE, C_PORT_OVER_CURRENT, i + 1,
				0, NULL, 0, NULL);

			// At an over-current a hub switches the port's power off (all of
			// them with ganged power switching, like the VIA hub of a
			// Raspberry Pi 4), an xHCI root port clears PP. The port stays
			// dead until software powers it again, and what was on it lost
			// its address. Once the over-current is gone, power the port
			// again after a pause, like Linux' port_event() does; what comes
			// back is enumerated as a new device. A port that keeps tripping
			// stays off after kMaxOverCurrentRepowers attempts, until a
			// device is disconnected from it.
			if ((fPortStatus[i].status & PORT_STATUS_OVER_CURRENT) == 0
				&& !_PortPowered(i)) {
				if (fChildren[i] != NULL) {
					TRACE_ALWAYS("port %" B_PRId32 ": the device lost its "
						"power\n", i);
					fChildren[i]->Changed(changeList, false);
					fChildren[i] = NULL;
				}
				if (fOverCurrentRepowers[i] < kMaxOverCurrentRepowers) {
					fOverCurrentRepowers[i]++;
					snooze(100000);
					status_t status = DefaultPipe()->SendRequest(
						USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_OUT,
						USB_REQUEST_SET_FEATURE, PORT_POWER, i + 1, 0, NULL, 0,
						NULL);
					snooze(fPowerOnToPowerGood * 2000);
					TRACE_ALWAYS("port %" B_PRId32 ": powered again after the "
						"over-current (%u of %u): %s\n", i,
						fOverCurrentRepowers[i], kMaxOverCurrentRepowers,
						strerror(status));
				} else if (fOverCurrentRepowers[i] == kMaxOverCurrentRepowers) {
					fOverCurrentRepowers[i]++;
					TRACE_ALWAYS("port %" B_PRId32 ": keeps tripping the "
						"over-current, leaving it without power\n", i);
				}
			}
		}

		if (fPortStatus[i].change & PORT_STATUS_RESET) {
			TRACE_ALWAYS("port %" B_PRId32 " was reset\n", i);
			DefaultPipe()->SendRequest(USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_OUT,
				USB_REQUEST_CLEAR_FEATURE, C_PORT_RESET, i + 1,
				0, NULL, 0, NULL);
		}

		if (fPortStatus[i].change & PORT_CHANGE_LINK_STATE) {
			TRACE_ALWAYS("port %" B_PRId32 " link state changed\n", i);
			DefaultPipe()->SendRequest(USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_OUT,
				USB_REQUEST_CLEAR_FEATURE, C_PORT_LINK_STATE, i + 1,
				0, NULL, 0, NULL);
		}

		// A SuperSpeed link in SS.Inactive or Compliance (a USB-C port's lanes
		// moved by its mux, say) recovers only by a warm reset
		// (hub_port_warm_reset_required())
		// (a USB-C port whose lanes all carry DisplayPort stays inactive)
		uint16 linkState = fPortStatus[i].status & (0xf << 5);
		bool stuck = linkState == (0x6 << 5) || linkState == (0xa << 5);
		if (!stuck)
			fWarmResets[i] = 0;
		if ((fPortStatus[i].status & PORT_STATUS_SS_POWER) != 0 && stuck
			&& system_time() >= fNextWarmReset[i]) {
			// three tries two seconds apart, then one every 20 s (its PHY
			// may be set up again meanwhile)
			fWarmResets[i] = min_c(fWarmResets[i] + 1, 3);
			fNextWarmReset[i] = system_time()
				+ (fWarmResets[i] < 3 ? 2000000 : 20000000);
			TRACE_ALWAYS("port %" B_PRId32 ": SuperSpeed link %s, warm reset\n",
				i, linkState == (0x6 << 5) ? "inactive" : "in compliance mode");
			DefaultPipe()->SendRequest(USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_OUT,
				USB_REQUEST_SET_FEATURE, PORT_BH_PORT_RESET, i + 1, 0, NULL, 0,
				NULL);
		}

		if (fPortStatus[i].change & PORT_CHANGE_BH_PORT_RESET) {
			TRACE_ALWAYS("port %" B_PRId32 " was warm reset\n", i);
			DefaultPipe()->SendRequest(USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_OUT,
				USB_REQUEST_CLEAR_FEATURE, C_PORT_BH_PORT_RESET, i + 1,
				0, NULL, 0, NULL);
		}

		// Ports with something to be tried again later are looked at in
		// every round.
		if (stuck || ((fPortStatus[i].status & PORT_STATUS_CONNECTION) != 0)
				!= (fChildren[i] != NULL)) {
			quiet = false;
		}
	}
	if (explorePorts)
		_PortsExplored(quiet);

	// explore down the tree if we have hubs connected
	for (int32 i = 0; i < fPortCount; i++) {
		if (!fChildren[i] || (fChildren[i]->Type() & USB_OBJECT_HUB) == 0)
			continue;

		((Hub *)fChildren[i])->Explore(changeList);
	}

	if (!explorePorts)
		return;

	Object* parent = Parent();
	Hub* parentHub = parent != NULL && (parent->Type() & USB_OBJECT_HUB) != 0
		? (Hub*)parent : NULL;
	if (answered) {
		if (fUnansweredExplores >= kQuietAfter)
			TRACE_ALWAYS("the hub answers again\n");
		fUnansweredExplores = 0;
		if (fAnswerPasses < kHubAnswerPasses
			&& ++fAnswerPasses == kHubAnswerPasses && parentHub != NULL) {
			parentHub->HubAnswering(this);
		}
	} else {
		fAnswerPasses = 0;
		if (fUnansweredExplores < kQuietAfter) {
			++fUnansweredExplores;
			if (fUnansweredExplores == kHubStatusFailures && parentHub != NULL)
				parentHub->RequestHubReset(this);
			if (fUnansweredExplores == kQuietAfter) {
				TRACE_ALWAYS("the hub does not answer: asking it less "
					"often\n");
			}
		}
	}
}


/*!	Asks the hub to report the next change on one of its ports. It answers
	at once when there is one already.
*/
void
Hub::_QueueStatusInterrupt()
{
	if (fInterruptPipe == NULL || atomic_get(&fReportsChanges) < 0
		|| atomic_get_and_set(&fInterruptQueued, 1) != 0) {
		return;
	}

	// a whole packet: less than what the hub sends is an error
	const size_t length = std::min(sizeof(fInterruptStatus),
		std::max(fInterruptPipe->MaxPacketSize(), (size_t)1));
	if (fInterruptPipe->QueueInterrupt(fInterruptStatus, length,
			InterruptCallback, this) != B_OK) {
		// A root hub has no such pipe in truth. (A hub that did report
		// something may only be suspended.)
		atomic_test_and_set(&fReportsChanges, -1, 0);
		atomic_set(&fInterruptQueued, 0);
		// nothing would report a change: ask in the next round as well
		fPortsQuiet = false;
	}
}


/*!	Whether this round of exploring has to ask for the status of the ports. A
	hub that reports changes through its interrupt pipe is asked only after it
	did, and now and then to be safe: asking each port of each hub every
	second kept their links from ever becoming idle. A hub is trusted with
	that once it has reported something.
*/
bool
Hub::_PortsNeedExploring()
{
	const bool reported = atomic_get_and_set(&fChangeReported, 0) != 0;
	const uint32 resumeCount = device_manager_resume_count();
	const bool resumed = resumeCount != fResumeCount;
	fResumeCount = resumeCount;

	fPortCheck = false;
	if (reported || resumed || !fPortsQuiet
		|| atomic_get(&fReportsChanges) <= 0) {
		return true;
	}

	fPortCheck = system_time() >= fNextPortCheck;
	return fPortCheck;
}


/*!	Called after the status of all ports was asked for. If the round was
	\a quiet, there was no change, and there is nothing to be tried again.
*/
void
Hub::_PortsExplored(bool quiet)
{
	fPortsQuiet = quiet;
	fNextPortCheck = system_time() + USB_DELAY_HUB_CHECK;

	if (fPortCheck && !quiet && atomic_get(&fChangeReported) == 0
		&& ++fMissedChanges == kMaxMissedChanges) {
		TRACE_ALWAYS("the hub does not report all changes, asking for them\n");
		atomic_set(&fReportsChanges, -1);
	}

	_QueueStatusInterrupt();
}


void
Hub::InterruptCallback(void *cookie, status_t status, void *data,
	size_t actualLength)
{
	Hub *hub = (Hub *)cookie;
	TRACE_STATIC(hub, "interrupt callback!\n");

	// The next one is queued once the ports have been explored: the hub
	// repeats its report until the changes are cleared. (A change that is
	// never cleared costs one report per round, not a flood of them.)
	atomic_set(&hub->fInterruptQueued, 0);

	if (status == B_OK && actualLength > 0) {
		atomic_set(&hub->fReportsChanges, 1);
		atomic_set(&hub->fChangeReported, 1);
			// (the next round of exploring, at most a second away)
	} else if (status != B_CANCELED) {
		// the ports are asked for in every round again
		atomic_set(&hub->fReportsChanges, -1);
	}
}


status_t
Hub::GetDescriptor(uint8 descriptorType, uint8 index, uint16 languageID,
	void *data, size_t dataLength, size_t *actualLength)
{
	if (descriptorType != USB_DESCRIPTOR_HUB_SS && descriptorType != USB_DESCRIPTOR_HUB) {
		return Device::GetDescriptor(descriptorType, index, languageID, data, dataLength,
			actualLength);
	}

	return DefaultPipe()->SendRequest(
		USB_REQTYPE_DEVICE_IN | USB_REQTYPE_CLASS,			// type
		USB_REQUEST_GET_DESCRIPTOR,							// request
		(descriptorType << 8) | index,						// value
		languageID,											// index
		dataLength,											// length
		data,												// buffer
		dataLength,											// buffer length
		actualLength);										// actual length
}


status_t
Hub::ReportDevice(usb_support_descriptor *supportDescriptors,
	uint32 supportDescriptorCount, const usb_notify_hooks *hooks,
	usb_driver_cookie **cookies, bool added, bool recursive)
{
	status_t result = B_UNSUPPORTED;

	if (added) {
		// Report hub before children when adding devices
		TRACE("reporting hub before children\n");
		result = Device::ReportDevice(supportDescriptors,
			supportDescriptorCount, hooks, cookies, added, recursive);
	}

	for (int32 i = 0; recursive && i < fPortCount; i++) {
		if (!fChildren[i])
			continue;

		if (fChildren[i]->ReportDevice(supportDescriptors,
				supportDescriptorCount, hooks, cookies, added, true) == B_OK)
			result = B_OK;
	}

	if (!added) {
		// Report hub after children when removing devices
		TRACE("reporting hub after children\n");
		if (Device::ReportDevice(supportDescriptors, supportDescriptorCount,
				hooks, cookies, added, recursive) == B_OK)
			result = B_OK;
	}

	return result;
}


status_t
Hub::BuildDeviceName(char *string, uint32 *index, size_t bufferSize,
	Device *device)
{
	status_t result = Device::BuildDeviceName(string, index, bufferSize, device);
	if (result < B_OK) {
		// recursion to parent failed, we're at the root(hub)
		if (*index < bufferSize) {
			int32 managerIndex = GetStack()->IndexOfBusManager(GetBusManager());
			size_t totalBytes = snprintf(string + *index, bufferSize - *index,
				"%" B_PRId32, managerIndex);
			*index += std::min(totalBytes, (size_t)(bufferSize - *index - 1));
		}
	}

	if (!device) {
		// no device was specified - report the hub
		if (*index < bufferSize) {
			size_t totalBytes = snprintf(string + *index, bufferSize - *index,
				"/hub");
			*index += std::min(totalBytes, (size_t)(bufferSize - *index - 1));
		}
	} else {
		// find out where the requested device sitts
		for (int32 i = 0; i < fPortCount; i++) {
			if (fChildren[i] == device) {
				if (*index < bufferSize) {
					size_t totalBytes = snprintf(string + *index,
						bufferSize - *index, "/%" B_PRId32, i);
					*index += std::min(totalBytes,
						(size_t)(bufferSize - *index - 1));
				}
				break;
			}
		}
	}

	return B_OK;
}


void
Hub::_EnumerationFailed(uint8 index)
{
	bigtime_t delay = kEnumerationRetryDelay << std::min(
		fEnumerationFailures[index], kMaxEnumerationRetryShift);
	if (fEnumerationFailures[index] < UINT8_MAX)
		fEnumerationFailures[index]++;

	fNextEnumeration[index] = system_time() + delay;
	if (fEnumerationFailures[index] <= kMaxEnumerationRetryShift) {
		TRACE_ALWAYS("port %" B_PRIu8 ": the device failed to enumerate, "
			"trying again in %" B_PRIdBIGTIME " s\n", index,
			delay / 1000000);
	} else if (fEnumerationFailures[index] == kMaxEnumerationRetryShift + 1) {
		TRACE_ALWAYS("port %" B_PRIu8 ": the device failed to enumerate, "
			"trying again every %" B_PRIdBIGTIME " s without logging it\n",
			index, delay / 1000000);
	} else {
		TRACE("port %" B_PRIu8 ": the device failed to enumerate again\n",
			index);
	}
}


/*!	Logs a step of a device's enumeration, unless the device has been
	failing for a while: it is tried again every minute for as long as it
	stays plugged in, and logging every try filled the system log (a NanoKVM
	on a port whose link it cannot hold: four lines a minute for days, 70% of
	a rotated log, #204). The tries until the pause reaches its longest are
	logged, then one line says that the logging stops.
*/
void
Hub::_TraceEnumeration(uint8 index, const char* format, ...)
{
	if (fEnumerationFailures[index] > kMaxEnumerationRetryShift)
		return;

	char buffer[256];
	va_list args;
	va_start(args, format);
	vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);
	TRACE_ALWAYS("%s", buffer);
}


// At the first xHCI root hub scan several ports may already be occupied.
// Sample them over the same interval. Only the wait for stable power is
// shared: port resets and device addressing must still be serialized.
void
Hub::_DebounceInitialPorts(bool *stable)
{
	int32 pending = 0;
	for (int32 i = 0; i < fPortCount; i++) {
		stable[i] = false;
		if (UpdatePortStatus(i) != B_OK
			|| (fPortStatus[i].status & PORT_STATUS_CONNECTION) == 0) {
			continue;
		}
		if ((fPortStatus[i].change & PORT_STATUS_CONNECTION) != 0
			&& DefaultPipe()->SendRequest(USB_REQTYPE_CLASS | USB_REQTYPE_OTHER_OUT,
				USB_REQUEST_CLEAR_FEATURE, C_PORT_CONNECTION, i + 1, 0, NULL,
				0, NULL) != B_OK) {
			continue;
		}
		stable[i] = true;
		pending++;
	}

	for (uint32 time = 0; time < USB_DEBOUNCE_STABLE_TIME && pending > 0;
			time += USB_DEBOUNCE_CHECK_INTERVAL) {
		snooze(USB_DEBOUNCE_CHECK_INTERVAL);
		for (int32 i = 0; i < fPortCount; i++) {
			if (!stable[i])
				continue;
			// Any uncertainty falls back to the regular per-port debounce.
			if (UpdatePortStatus(i) != B_OK
				|| (fPortStatus[i].status & PORT_STATUS_CONNECTION) == 0
				|| (fPortStatus[i].change & PORT_STATUS_CONNECTION) != 0) {
				stable[i] = false;
				pending--;
			}
		}
	}
}


status_t
Hub::_DebouncePort(uint8 index)
{
	uint32 timeout = 0;
	uint32 stableTime = 0;
	while (timeout < USB_DEBOUNCE_TIMEOUT) {
		snooze(USB_DEBOUNCE_CHECK_INTERVAL);
		timeout += USB_DEBOUNCE_CHECK_INTERVAL;

		status_t result = UpdatePortStatus(index);
		if (result != B_OK)
			return result;

		if ((fPortStatus[index].change & PORT_STATUS_CONNECTION) == 0) {
			stableTime += USB_DEBOUNCE_CHECK_INTERVAL;
			if (stableTime >= USB_DEBOUNCE_STABLE_TIME)
				return B_OK;
			continue;
		}

		// clear the connection change and reset stable time
		result = DefaultPipe()->SendRequest(USB_REQTYPE_CLASS
			| USB_REQTYPE_OTHER_OUT, USB_REQUEST_CLEAR_FEATURE,
			C_PORT_CONNECTION, index + 1, 0, NULL, 0, NULL);
		if (result != B_OK)
			return result;

		TRACE("got connection change during debounce, resetting stable time\n");
		stableTime = 0;
	}

	return B_TIMED_OUT;
}


/*!	Whether port \a index has its power on. A USB 2 hub reports a low speed
	device in the bit a SuperSpeed port uses for its power, so that bit only
	counts on a SuperSpeed hub; the xHCI root hub reports each port with the
	bit of its own speed.
*/
bool
Hub::_PortPowered(int32 index) const
{
	uint16 bits = PORT_STATUS_POWER;
	if (Speed() >= USB_SPEED_SUPERSPEED)
		bits |= PORT_STATUS_SS_POWER;
	return (fPortStatus[index].status & bits) != 0;
}
