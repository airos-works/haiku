/*
 * Copyright 2007-2012, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Ithamar Adema, ithamar AT unet DOT nl
 */


#include "driver.h"

#include <kernel.h>
#include <kdevice_manager.h>


/*!	A second opener while the device is in use (by the media add-on), that
	opened it read only: it may send verbs (HDA_SEND_VERB) and nothing else.
*/
struct hda_verb_opener {
	hda_controller*	controller;
};


static bool
is_controller(void* cookie)
{
	return cookie >= (void*)&gCards[0] && cookie < (void*)&gCards[gNumCards];
}


static status_t
hda_open(const char* name, uint32 flags, void** cookie)
{
	hda_controller* controller = NULL;

	for (uint32 i = 0; i < gNumCards; i++) {
		if (strcmp(gCards[i].devfs_path, name) == 0) {
			controller = &gCards[i];
			break;
		}
	}

	if (controller == NULL)
		return ENODEV;

	// Reserve the controller before initializing it. It stays reserved
	// until hda_free() has unmapped the registers, so a new open cannot run
	// hda_hw_init() while a previous user is still being torn down.
	if (atomic_test_and_set(&controller->opened, 1, 0) != 0) {
		if ((flags & O_RWMASK) != O_RDONLY)
			return B_BUSY;
		hda_verb_opener* opener
			= (hda_verb_opener*)malloc(sizeof(hda_verb_opener));
		if (opener == NULL)
			return B_NO_MEMORY;
		opener->controller = controller;
		*cookie = opener;
		return B_OK;
	}

	status_t status = hda_hw_init(controller);
	if (status != B_OK) {
		atomic_set(&controller->opened, 0);
		return status;
	}

	if (controller->pci_info.vendor_id == 0x8086
		&& controller->pci_info.device_id == 0xa0c8) {
		// Even in light sleep a running engine interrupts on every buffer.
		// Pausing its DMA does not reset the controller or the codec.
		status = device_manager_add_power_hook(hda_power_hook, controller,
			"hda");
		if (status != B_OK) {
			hda_hw_uninit(controller);
			atomic_set(&controller->opened, 0);
			return status;
		}
	}

	*cookie = controller;

	// optional user-settable buffer frames and count
	get_settings_from_file();

	return B_OK;
}


static status_t
hda_read(void* cookie, off_t position, void* buffer, size_t* numBytes)
{
	*numBytes = 0;
	return B_IO_ERROR;
}


static status_t
hda_write(void* cookie, off_t position, const void* buffer, size_t* numBytes)
{
	*numBytes = 0;
	return B_IO_ERROR;
}


static status_t
hda_control(void* cookie, uint32 op, void* arg, size_t length)
{
	bool verbsOnly = !is_controller(cookie);
	hda_controller* controller = verbsOnly
		? ((hda_verb_opener*)cookie)->controller : (hda_controller*)cookie;
	if (op == HDA_SEND_VERB) {
		hda_verb_request request;
		if (length < sizeof(request) || !IS_USER_ADDRESS(arg)
			|| user_memcpy(&request, arg, sizeof(request)) != B_OK) {
			return B_BAD_ADDRESS;
		}
		if (request.codec > HDA_MAX_CODECS
			|| controller->codecs[request.codec] == NULL) {
			return B_BAD_VALUE;
		}
		hda_codec* codec = controller->codecs[request.codec];
		corb_t verb = MAKE_VERB(codec->addr, 0, 0, 0)
			| (request.verb & 0x0fffffff);
		status_t status = hda_send_verbs(codec, &verb, &request.response, 1);
		if (status != B_OK)
			return status;
		return user_memcpy(arg, &request, sizeof(request));
	}
	if (verbsOnly)
		return B_NOT_ALLOWED;

	if (controller->active_codec != NULL)
		return multi_audio_control(controller->active_codec, op, arg, length);

	return B_BAD_VALUE;
}


static status_t
hda_close(void* cookie)
{
	if (!is_controller(cookie))
		return B_OK;

	hda_controller* controller = (hda_controller*)cookie;
	device_manager_remove_power_hook(hda_power_hook, controller);
	hda_hw_stop(controller);

	return B_OK;
}


static status_t
hda_free(void* cookie)
{
	if (!is_controller(cookie)) {
		free(cookie);
		return B_OK;
	}

	hda_controller* controller = (hda_controller*)cookie;
	hda_hw_uninit(controller);
	atomic_set(&controller->opened, 0);

	return B_OK;
}


device_hooks gDriverHooks = {
	hda_open,
	hda_close,
	hda_free,
	hda_control,
	hda_read,
	hda_write
};
