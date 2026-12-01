/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef APPLE_SMC_H
#define APPLE_SMC_H


/*!	The system management controller of Apple Silicon Macs: a coprocessor
	that holds the machine's power switches, sensors and clock as "keys" of
	four characters with a few bytes of data each. One module talks to it,
	for every driver that needs a key.
*/


#include <module.h>


#define APPLE_SMC_MODULE_NAME	"generic/apple_smc/v1"

#define APPLE_SMC_KEY(a, b, c, d) \
	((uint32)(a) << 24 | (uint32)(b) << 16 | (uint32)(c) << 8 | (uint32)(d))


/*!	A notification of the controller: its type in bits 16 to 31 (0x7201 a
	button, 0x7203 a lid), what it is about in bits 8 to 15 (for a button:
	which, or how long it is held) and its state in bits 0 to 7 (1 pressed,
	0 released). The hook says whether it took it; the module logs the
	first notification of each kind nobody took.
*/
typedef bool (*apple_smc_notification_hook)(void* cookie, uint32 event);

#define APPLE_SMC_EVENT_TYPE(event)		((event) >> 16)
#define APPLE_SMC_EVENT_SUBTYPE(event)	(((event) >> 8) & 0xff)
#define APPLE_SMC_EVENT_STATE(event)	((event) & 0xff)
#define APPLE_SMC_EVENT_BUTTON			0x7201
#define APPLE_SMC_EVENT_LID				0x7203


typedef struct apple_smc_module_info {
	module_info	info;

	/*!	Reads at most \a length bytes of the key's data; \a _length is set
		to what the key has. B_NAME_NOT_FOUND if the machine has no such key.
	*/
	status_t	(*read_key)(uint32 key, void* data, size_t length,
					size_t* _length);
	status_t	(*write_key)(uint32 key, const void* data, size_t length);

	/*!	Drives the controller's GPIO \a pin (the "apple,smc-gpio" node) as an
		output at the level \a high.
	*/
	status_t	(*set_gpio)(uint32 pin, bool high);

	/*!	The size of a key's data and its type (four characters packed as
		APPLE_SMC_KEY() packs a key: "flt ", "ui16", ...). B_NAME_NOT_FOUND
		if the machine has no such key.
	*/
	status_t	(*get_key_info)(uint32 key, uint8* _size, uint32* _type);

	/*!	Switches the controller's notifications on (a hook) or off (NULL).
		The hook is called from a thread of the module that looks at the
		controller's mailbox every 100 ms, without any lock of the module
		held: it may read and write keys. One hook at a time
		(B_BUSY for a second one).
	*/
	status_t	(*set_notification_hook)(apple_smc_notification_hook hook,
					void* cookie);
} apple_smc_module_info;


#endif	// APPLE_SMC_H
