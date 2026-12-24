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
#include <util/AutoLock.h>


// A read-only diagnostic opener can send verbs while a media client owns
// the endpoint. All openers pin the controller until their final free().
struct hda_opener {
	hda_controller*	controller;
	hda_codec*		codec;
	bool			verbs_only;
};


static void
shutdown_controller(hda_controller* controller)
{
	device_manager_remove_power_hook(hda_power_hook, controller);
	hda_hw_uninit(controller);
	hda_close_display(controller);
}


static status_t
start_controller(hda_controller* controller)
{
	get_settings_from_file();

	if (controller->display_path[0] != 0)
		hda_open_display(controller);

	status_t status = hda_hw_init(controller);
	if (status != B_OK) {
		hda_close_display(controller);
		return status;
	}

	if (controller->display_path[0] != 0) {
		hda_release_display(controller);
		status = device_manager_add_power_hook(hda_power_hook, controller,
			"hda");
		if (status != B_OK) {
			hda_hw_uninit(controller);
			hda_close_display(controller);
			return status;
		}
	}
	return B_OK;
}


static status_t
hda_open(const char* name, uint32 flags, void** cookie)
{
	for (uint32 i = 0; i < gNumCards; i++) {
		hda_controller* controller = &gCards[i];
		bool display = strcmp(controller->display_path, name) == 0;
		if (!display && strcmp(controller->devfs_path, name) != 0)
			continue;

		MutexLocker locker(controller->open_lock);
		if (controller->open_count == 0) {
			status_t status = start_controller(controller);
			if (status != B_OK)
				return status;
		}

		hda_codec* codec = display ? controller->display_codec
			: controller->active_codec;
		if (codec == NULL) {
			if (controller->open_count == 0)
				shutdown_controller(controller);
			return ENODEV;
		}
		if (codec->opened && (flags & O_RWMASK) != O_RDONLY)
			return B_BUSY;

		hda_opener* opener = (hda_opener*)malloc(sizeof(hda_opener));
		if (opener == NULL) {
			if (controller->open_count == 0)
				shutdown_controller(controller);
			return B_NO_MEMORY;
		}
		opener->controller = controller;
		opener->codec = codec;
		opener->verbs_only = codec->opened;
		codec->opened = true;
		controller->open_count++;
		*cookie = opener;
		return B_OK;
	}
	return ENODEV;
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
	hda_opener* opener = (hda_opener*)cookie;
	hda_controller* controller = opener->controller;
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
	if (opener->verbs_only)
		return B_NOT_ALLOWED;
	return multi_audio_control(opener->codec, op, arg, length);
}


static status_t
hda_close(void* cookie)
{
	hda_opener* opener = (hda_opener*)cookie;
	if (!opener->verbs_only)
		hda_stop_group(opener->codec->audio_groups[0]);
	return B_OK;
}


static status_t
hda_free(void* cookie)
{
	hda_opener* opener = (hda_opener*)cookie;
	hda_controller* controller = opener->controller;
	MutexLocker locker(controller->open_lock);
	if (!opener->verbs_only)
		opener->codec->opened = false;
	if (--controller->open_count == 0)
		shutdown_controller(controller);
	free(opener);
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
