/*
 * Copyright 2008-2011, Michael Lotz <mmlr@mlotz.ch>
 * Distributed under the terms of the MIT license.
 */


//!	Driver for USB Human Interface Devices.


#include "AppleTouchpadProtocolHandler.h"
#include "Driver.h"
#include "HIDDevice.h"
#include "HIDReport.h"
#include "HIDWriter.h"
#include "ProtocolHandler.h"
#include "QuirkyDevices.h"

#include <joystick_driver.h>
#include <kdevice_manager.h>
#include <usb/USB_hid.h>

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <new>


HIDDevice::HIDDevice(usb_device device, const usb_configuration_info *config,
	size_t interfaceIndex, int32 quirkyIndex)
	:	fStatus(B_NO_INIT),
		fDevice(device),
		fInterruptPipe(0),
		fOutputPipe(0),
		fInterfaceIndex(interfaceIndex),
		fQuirkyIndex(quirkyIndex),
		fVendorID(0),
		fProductID(0),
		fEndpointAddress(0),
		fTransferScheduled(0),
		fReportResumeCount(device_manager_resume_count()),
		fRetryDelay(0),
		fTransferBufferSize(0),
		fTransferBuffer(NULL),
		fReportBuffer(NULL),
		fOutputSequence(0),
		fLastStart(0),
		fParentCookie(-1),
		fOpenCount(0),
		fOpenReferences(0),
		fRemoved(false),
		fParser(this),
		fProtocolHandlerCount(0),
		fProtocolHandlerList(NULL),
		fAppleTouchpadHandler(NULL)
{
	uint8 *reportDescriptor = NULL;
	size_t descriptorLength = 0;

	const usb_device_descriptor *deviceDescriptor
		= gUSBModule->get_device_descriptor(device);
	fVendorID = deviceDescriptor->vendor_id;
	fProductID = deviceDescriptor->product_id;

	// Check for an Apple Wellspring raw multitouch trackpad interface before
	// requesting the HID report descriptor, since its raw packets do not use
	// the vendor descriptor's report ID.
	usb_pipe applePipe = 0;
	uint8 appleEndpoint = 0;
	usb_interface_info *activeInterface
		= config->interface[interfaceIndex].active;
	for (size_t i = 0; i < activeInterface->endpoint_count; i++) {
		usb_endpoint_descriptor *descriptor
			= activeInterface->endpoint[i].descr;
		if ((descriptor->endpoint_address & USB_ENDPOINT_ADDR_DIR_IN)
			&& (descriptor->attributes & USB_ENDPOINT_ATTR_MASK)
				== USB_ENDPOINT_ATTR_INTERRUPT) {
			appleEndpoint = descriptor->endpoint_address;
			applePipe = activeInterface->endpoint[i].handle;
			break;
		}
	}

	const wellspring_config *wellspringConfig = applePipe != 0
		? AppleTouchpadProtocolHandler::Match(deviceDescriptor->vendor_id,
			deviceDescriptor->product_id, appleEndpoint)
		: NULL;
	if (wellspringConfig != NULL) {
		if (AppleTouchpadProtocolHandler::SetMultitouchMode(device,
				*wellspringConfig, true) == B_OK) {
			fEndpointAddress = appleEndpoint;
			fInterruptPipe = applePipe;
			fTransferBufferSize
				= AppleTouchpadProtocolHandler::PacketSize(*wellspringConfig);
			fTransferBuffer = (uint8 *)malloc(fTransferBufferSize);
			if (fTransferBuffer == NULL) {
				TRACE_ALWAYS("failed to allocate wellspring transfer buffer\n");
				AppleTouchpadProtocolHandler::SetMultitouchMode(device,
					*wellspringConfig, false);
				fStatus = B_NO_MEMORY;
				return;
			}

			fAppleTouchpadHandler = new(std::nothrow)
				AppleTouchpadProtocolHandler(this, device, *wellspringConfig);
			if (fAppleTouchpadHandler == NULL
				|| fAppleTouchpadHandler->InitCheck() != B_OK) {
				if (fAppleTouchpadHandler != NULL)
					delete fAppleTouchpadHandler;
				else {
					AppleTouchpadProtocolHandler::SetMultitouchMode(device,
						*wellspringConfig, false);
				}
				fAppleTouchpadHandler = NULL;
				fStatus = B_NO_MEMORY;
				return;
			}

			fProtocolHandlerList = fAppleTouchpadHandler;
			fProtocolHandlerCount = 1;
			fStatus = B_OK;
			return;
		}
	}

	HIDWriter descriptorWriter;
	bool hasFixedDescriptor = false;
	if (quirkyIndex >= 0) {
		quirky_build_descriptor quirkyBuildDescriptor
			= gQuirkyDevices[quirkyIndex].build_descriptor;

		if (quirkyBuildDescriptor != NULL
			&& quirkyBuildDescriptor(descriptorWriter) == B_OK) {

			reportDescriptor = (uint8 *)descriptorWriter.Buffer();
			descriptorLength = descriptorWriter.BufferLength();
			hasFixedDescriptor = true;
		}
	}

	if (!hasFixedDescriptor) {
		// Conforming device, find the HID descriptor and get the report
		// descriptor from the device.
		usb_hid_descriptor *hidDescriptor = NULL;

		const usb_interface_info *interfaceInfo
			= config->interface[interfaceIndex].active;
		for (size_t i = 0; i < interfaceInfo->generic_count; i++) {
			const usb_generic_descriptor &generic
				= interfaceInfo->generic[i]->generic;
			if (generic.descriptor_type == B_USB_HID_DESCRIPTOR_HID) {
				hidDescriptor = (usb_hid_descriptor *)&generic;
				descriptorLength
					= hidDescriptor->descriptor_info[0].descriptor_length;
				break;
			}
		}

		if (hidDescriptor == NULL) {
			TRACE_ALWAYS("didn't find a HID descriptor in the configuration, "
				"trying to retrieve manually\n");

			descriptorLength = sizeof(usb_hid_descriptor);
			hidDescriptor = (usb_hid_descriptor *)malloc(descriptorLength);
			if (hidDescriptor == NULL) {
				TRACE_ALWAYS("failed to allocate buffer for hid descriptor\n");
				fStatus = B_NO_MEMORY;
				return;
			}

			status_t result = gUSBModule->send_request(device,
				USB_REQTYPE_INTERFACE_IN | USB_REQTYPE_STANDARD,
				USB_REQUEST_GET_DESCRIPTOR,
				B_USB_HID_DESCRIPTOR_HID << 8, interfaceIndex, descriptorLength,
				hidDescriptor, &descriptorLength);

			TRACE("get hid descriptor: result: 0x%08" B_PRIx32 "; length: %lu"
				"\n", result, descriptorLength);
			if (result == B_OK) {
				descriptorLength
					= hidDescriptor->descriptor_info[0].descriptor_length;
			} else {
				descriptorLength = 256; /* XXX */
				TRACE_ALWAYS("failed to get HID descriptor, trying with a "
					"fallback report descriptor length of %lu\n",
					descriptorLength);
			}

			free(hidDescriptor);
		}

		reportDescriptor = (uint8 *)malloc(descriptorLength);
		if (reportDescriptor == NULL) {
			TRACE_ALWAYS("failed to allocate buffer for report descriptor\n");
			fStatus = B_NO_MEMORY;
			return;
		}

		// A device that just came up may not answer at once, as a keyboard
		// behind a hub on a Teclast X98 Air III does; Linux's
		// hid_get_class_descriptor() tries 4 times as well.
		const size_t requestLength = descriptorLength;
		status_t result = B_ERROR;
		for (int32 attempt = 0; attempt < 4 && result != B_OK; attempt++) {
			if (attempt > 0)
				snooze(50000);
			descriptorLength = requestLength;
			result = gUSBModule->send_request(device,
				USB_REQTYPE_INTERFACE_IN | USB_REQTYPE_STANDARD,
				USB_REQUEST_GET_DESCRIPTOR,
				B_USB_HID_DESCRIPTOR_REPORT << 8, interfaceIndex,
				requestLength, reportDescriptor, &descriptorLength);
		}

		TRACE("get report descriptor: result: 0x%08" B_PRIx32 "; length: %"
			B_PRIuSIZE "\n", result, descriptorLength);
		if (result != B_OK) {
			TRACE_ALWAYS("failed tot get report descriptor\n");
			free(reportDescriptor);
			return;
		}
	} else {
		TRACE_ALWAYS("found quirky device, using patched descriptor\n");
	}

#if 1
	// save report descriptor for troubleshooting
	char outputFile[128];
	sprintf(outputFile, "/tmp/usb_hid_report_descriptor_%04x_%04x_%lu.bin",
		deviceDescriptor->vendor_id, deviceDescriptor->product_id,
		interfaceIndex);
	int fd = open(outputFile, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		write(fd, reportDescriptor, descriptorLength);
		close(fd);
	}
#endif

	status_t result = fParser.ParseReportDescriptor(reportDescriptor,
		descriptorLength);
	if (!hasFixedDescriptor)
		free(reportDescriptor);

	if (result != B_OK) {
		TRACE_ALWAYS("parsing the report descriptor failed\n");
		fStatus = result;
		return;
	}

#if 0
	for (uint32 i = 0; i < fParser.CountReports(HID_REPORT_TYPE_ANY); i++)
		fParser.ReportAt(HID_REPORT_TYPE_ANY, i)->PrintToStream();
#endif

	// find the interrupt in pipe, and the interrupt out one if any
	size_t maxPacketSize = 0;
	usb_interface_info *interface = config->interface[interfaceIndex].active;
	for (size_t i = 0; i < interface->endpoint_count; i++) {
		usb_endpoint_descriptor *descriptor = interface->endpoint[i].descr;
		if ((descriptor->attributes & USB_ENDPOINT_ATTR_MASK)
				!= USB_ENDPOINT_ATTR_INTERRUPT) {
			continue;
		}

		if ((descriptor->endpoint_address & USB_ENDPOINT_ADDR_DIR_IN) != 0) {
			if (fInterruptPipe == 0) {
				fEndpointAddress = descriptor->endpoint_address;
				fInterruptPipe = interface->endpoint[i].handle;
				maxPacketSize = descriptor->max_packet_size & 0x7ff;
			}
		} else if (fOutputPipe == 0)
			fOutputPipe = interface->endpoint[i].handle;
	}

	if (fInterruptPipe == 0) {
		TRACE_ALWAYS("didn't find a suitable interrupt pipe\n");
		return;
	}

	fTransferBufferSize = fParser.MaxReportSize(HID_REPORT_TYPE_INPUT);
	if (fTransferBufferSize == 0) {
		TRACE_ALWAYS("report claims a report size of 0\n");
		return;
	}

	if (quirkyIndex >= 0
		&& gQuirkyDevices[quirkyIndex].translate_function != NULL) {
		// The device sends something else than the reports of the built
		// descriptor, of any length up to a packet: receive whole packets
		// and keep the translated report apart.
		fReportBuffer = (uint8 *)calloc(1, fTransferBufferSize + 3);
		if (fReportBuffer == NULL) {
			fStatus = B_NO_MEMORY;
			return;
		}

		if (fTransferBufferSize < maxPacketSize)
			fTransferBufferSize = maxPacketSize;
		if (fTransferBufferSize < 64)
			fTransferBufferSize = 64;
	}

	// We pad the allocation size so that we can always read 32 bits at a time
	// (as done in HIDReportItem) without the need for an additional boundary
	// check. We don't increase the transfer buffer size though as to not expose
	// this implementation detail onto the device when scheduling transfers.
	fTransferBuffer = (uint8 *)malloc(fTransferBufferSize + 3);
	if (fTransferBuffer == NULL) {
		TRACE_ALWAYS("failed to allocate transfer buffer\n");
		fStatus = B_NO_MEMORY;
		return;
	}

	if (quirkyIndex >= 0) {
		quirky_init_function quirkyInit
			= gQuirkyDevices[quirkyIndex].init_function;

		if (quirkyInit != NULL) {
			fStatus = quirkyInit(device, config, interfaceIndex);
			if (fStatus != B_OK)
				return;
		}
	}

	if (!hasFixedDescriptor
		&& interface->descr->interface_subclass
			== B_USB_HID_INTERFACE_BOOT_SUBCLASS) {
		// The reports are parsed as the report descriptor has them. A boot
		// interface the firmware left in boot protocol sends the short boot
		// reports instead (the folio keyboard of the Lenovo X12 Detachable
		// does, with its pointing devices then reading nothing but errors).
		size_t actualLength;
		status_t status = gUSBModule->send_request(device,
			USB_REQTYPE_INTERFACE_OUT | USB_REQTYPE_CLASS,
			B_USB_REQUEST_HID_SET_PROTOCOL, 1 /* report protocol */,
			interfaceIndex, 0, NULL, &actualLength);
		if (status != B_OK) {
			TRACE("interface %" B_PRIuSIZE ": cannot select the report "
				"protocol: %s\n", interfaceIndex, strerror(status));
		}
	}

	ProtocolHandler::AddHandlers(*this, fProtocolHandlerList,
		fProtocolHandlerCount);
	fStatus = B_OK;

	// A keyboard wakes the system from a suspend to idle where the
	// controller can be woken by its devices (B_NOT_SUPPORTED elsewhere).
	for (ProtocolHandler* handler = fProtocolHandlerList; handler != NULL;
			handler = handler->NextHandler()) {
		if (strncmp(handler->BasePath(), "input/keyboard/", 15) != 0)
			continue;
		usb_keep_awake_args args = { device, true };
		status_t status = gUSBModule->usb_ioctl(B_USB_WAKE_SOURCE, &args,
			sizeof(args));
		if (status != B_OK && status != B_NOT_SUPPORTED) {
			TRACE_ALWAYS("interface %" B_PRIuSIZE ": cannot wake the system: "
				"%s\n", interfaceIndex, strerror(status));
		}
		break;
	}

	_Start();
}


HIDDevice::~HIDDevice()
{
	ProtocolHandler *handler = fProtocolHandlerList;
	while (handler != NULL) {
		ProtocolHandler *next = handler->NextHandler();
		delete handler;
		handler = next;
	}

	free(fTransferBuffer);
	free(fReportBuffer);
}


void
HIDDevice::SetParentCookie(int32 cookie)
{
	fParentCookie = cookie;
}


status_t
HIDDevice::Open(ProtocolHandler *handler, uint32 flags)
{
	if (atomic_add(&fOpenCount, 1) == 0 && !fRemoved) {
		// Pads that need waking up get it again: they may have been
		// replugged into a hub that kept power, or restarted.
		_Start();
	}
	atomic_add(&fOpenReferences, 1);
	return B_OK;
}


status_t
HIDDevice::Close(ProtocolHandler *handler)
{
	// The file cookie can still be in use after close (and its free hook
	// still needs the handler). Keep its reference until usb_hid_free().
	atomic_add(&fOpenCount, -1);
	gUSBModule->cancel_queued_transfers(fInterruptPipe);
		// This will wake up any listeners. Whether they should close or retry
		// is handeled internally by the handlers.
	return B_OK;
}


void
HIDDevice::ReleaseOpenReference()
{
	atomic_add(&fOpenReferences, -1);
}


void
HIDDevice::Removed()
{
	fRemoved = true;
	gUSBModule->cancel_queued_transfers(fInterruptPipe);
}


status_t
HIDDevice::MaybeScheduleTransfer(HIDReport*)
{
	if (fRemoved)
		return ENODEV;

	if (atomic_get_and_set(&fTransferScheduled, 1) != 0) {
		// someone else already caused a transfer to be scheduled
		return B_OK;
	}

	// After a failed transfer, wait before the next one, longer each time,
	// as Linux's usbhid does (13 ms doubling up to 100 ms): a device that
	// glitched on the bus, often behind a hub, gets time to recover.
	if (fRetryDelay > 0)
		snooze(fRetryDelay);

	TRACE("scheduling interrupt transfer of %lu bytes\n", fTransferBufferSize);
	status_t result = gUSBModule->queue_interrupt(fInterruptPipe,
		fTransferBuffer, fTransferBufferSize, _TransferCallback, this);
	if (result != B_OK) {
		atomic_set(&fTransferScheduled, 0);
		TRACE_ALWAYS("failed to schedule interrupt transfer 0x%08" B_PRIx32
			"\n", result);
		return result;
	}

	return B_OK;
}


status_t
HIDDevice::SendReport(HIDReport *report)
{
	// SET_REPORT has the report type in the high byte of the value (1 input,
	// 2 output, 3 feature): a feature report sent as an output report is one
	// a touchpad never answers, and it stays a mouse.
	uint8 type = 2;
	if (report->Type() == HID_REPORT_TYPE_FEATURE)
		type = 3;
	else if (report->Type() == HID_REPORT_TYPE_INPUT)
		type = 1;

	// A device that numbers its reports expects the number first in the data.
	uint8 *data = report->CurrentReport();
	size_t length = report->ReportSize();
	uint8 *buffer = NULL;
	if (fParser.UsesReportIDs()) {
		buffer = (uint8 *)malloc(length + 1);
		if (buffer == NULL)
			return B_NO_MEMORY;
		buffer[0] = report->ID();
		memcpy(buffer + 1, data, length);
		data = buffer;
		length++;
	}

	size_t actualLength;
	status_t result = gUSBModule->send_request(fDevice,
		USB_REQTYPE_INTERFACE_OUT | USB_REQTYPE_CLASS,
		B_USB_REQUEST_HID_SET_REPORT, (type << 8) | report->ID(),
		fInterfaceIndex, length, data, &actualLength);
	free(buffer);
	return result;
}


status_t
HIDDevice::QueueOutput(const void *data, size_t length)
{
	if (fRemoved)
		return ENODEV;
	if (fOutputPipe == 0)
		return B_NOT_SUPPORTED;

	// The transfer outlives the caller's buffer; the callback frees the copy
	// and never touches the device, which may be gone by then.
	void *buffer = malloc(length);
	if (buffer == NULL)
		return B_NO_MEMORY;

	memcpy(buffer, data, length);
	status_t result = gUSBModule->queue_interrupt(fOutputPipe, buffer, length,
		_OutputCallback, buffer);
	if (result != B_OK) {
		free(buffer);
		TRACE_ALWAYS("failed to queue an output transfer: %s\n",
			strerror(result));
	}

	return result;
}


status_t
HIDDevice::SendOutputReport(const void *data, size_t length)
{
	if (fRemoved)
		return ENODEV;
	if (length == 0)
		return B_BAD_VALUE;
	if (fOutputPipe != 0)
		return QueueOutput(data, length);

	size_t actualLength;
	return gUSBModule->send_request(fDevice,
		USB_REQTYPE_INTERFACE_OUT | USB_REQTYPE_CLASS,
		B_USB_REQUEST_HID_SET_REPORT, 0x200 | ((const uint8 *)data)[0],
		fInterfaceIndex, length, (void *)data, &actualLength);
}


void
HIDDevice::Restart()
{
	if (system_time() - fLastStart < 2000000)
		return;

	_Start();
}


uint32
HIDDevice::RumbleFlags() const
{
	if (fQuirkyIndex < 0
		|| gQuirkyDevices[fQuirkyIndex].rumble_function == NULL) {
		return 0;
	}

	uint32 flags = js_flag_force_feedback;
	if ((gQuirkyDevices[fQuirkyIndex].flags & QUIRK_TRIGGER_RUMBLE) != 0)
		flags |= js_flag_trigger_rumble;
	return flags;
}


status_t
HIDDevice::SetRumble(uint16 strong, uint16 weak, uint16 leftTrigger,
	uint16 rightTrigger)
{
	if (fRemoved)
		return ENODEV;
	if (fQuirkyIndex < 0
		|| gQuirkyDevices[fQuirkyIndex].rumble_function == NULL) {
		return B_NOT_SUPPORTED;
	}

	return gQuirkyDevices[fQuirkyIndex].rumble_function(*this, strong, weak,
		leftTrigger, rightTrigger);
}


ProtocolHandler *
HIDDevice::ProtocolHandlerAt(uint32 index) const
{
	ProtocolHandler *handler = fProtocolHandlerList;
	while (handler != NULL) {
		if (index == 0)
			return handler;

		handler = handler->NextHandler();
		index--;
	}

	return NULL;
}


void
HIDDevice::_UnstallCallback(void *cookie, status_t status, void *data,
	size_t actualLength)
{
	HIDDevice *device = (HIDDevice *)cookie;
	if (status != B_OK) {
		TRACE_ALWAYS("Unable to unstall device: %s\n", strerror(status));
	}

	// Now report the original failure, since we're ready to retry
	_TransferCallback(cookie, B_ERROR, device->fTransferBuffer, 0);
}


void
HIDDevice::_TransferCallback(void *cookie, status_t status, void *data,
	size_t actualLength)
{
	HIDDevice *device = (HIDDevice *)cookie;
	if (status == B_DEV_STALLED && !device->fRemoved) {
		// try clearing stalls right away, the report listeners will resubmit
		gUSBModule->queue_request(device->fDevice,
			USB_REQTYPE_STANDARD | USB_REQTYPE_ENDPOINT_OUT,
			USB_REQUEST_CLEAR_FEATURE, USB_FEATURE_ENDPOINT_HALT,
			device->fEndpointAddress, 0, NULL, _UnstallCallback, device);
		return;
	}

	if (status == B_OK)
		device->fRetryDelay = 0;
	else if (status != B_CANCELED) {
		device->fRetryDelay = device->fRetryDelay == 0
			? 13000 : min_c(device->fRetryDelay * 2, 100000);
	}

	atomic_set(&device->fTransferScheduled, 0);

	if (status == B_OK && actualLength > 0) {
		// The first report after a wake: a keyboard that woke the system
		// by remote wake-up reports its key next.
		uint32 resumeCount = device_manager_resume_count();
		if (resumeCount != device->fReportResumeCount) {
			device->fReportResumeCount = resumeCount;
			const usb_device_descriptor* descriptor
				= gUSBModule->get_device_descriptor(device->fDevice);
			TRACE_ALWAYS("%04x:%04x endpoint %#x: first report since the "
				"wake (%" B_PRIuSIZE " bytes)\n",
				descriptor != NULL ? descriptor->vendor_id : 0,
				descriptor != NULL ? descriptor->product_id : 0,
				device->fEndpointAddress, actualLength);
		}
	}

	if (device->fAppleTouchpadHandler != NULL) {
		device->fAppleTouchpadHandler->HandlePacket(status,
			device->fTransferBuffer, actualLength);
		return;
	}

	quirky_translate_function translate = device->fQuirkyIndex >= 0
		? gQuirkyDevices[device->fQuirkyIndex].translate_function : NULL;
	if (translate != NULL && status == B_OK) {
		size_t reportLength = 0;
		if (translate(*device, device->fTransferBuffer, actualLength,
				device->fReportBuffer, &reportLength) == B_OK) {
			device->fParser.SetReport(B_OK, device->fReportBuffer,
				reportLength);
		} else {
			// Nothing for the parser (a status message, say): the waiting
			// handlers schedule the next transfer.
			device->fParser.SetReport(B_BUSY, NULL, 0);
		}
		return;
	}

	device->fParser.SetReport(status, device->fTransferBuffer, actualLength);
}


void
HIDDevice::_OutputCallback(void *cookie, status_t status, void *data,
	size_t actualLength)
{
	if (status != B_OK && status != B_CANCELED)
		TRACE("output transfer failed: %s\n", strerror(status));
	free(cookie);
}


void
HIDDevice::_Start()
{
	if (fQuirkyIndex < 0
		|| gQuirkyDevices[fQuirkyIndex].start_function == NULL) {
		return;
	}

	fLastStart = system_time();
	status_t result = gQuirkyDevices[fQuirkyIndex].start_function(*this);
	if (result != B_OK)
		TRACE_ALWAYS("starting the device failed: %s\n", strerror(result));
}
