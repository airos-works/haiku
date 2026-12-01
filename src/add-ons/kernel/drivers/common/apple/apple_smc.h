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
} apple_smc_module_info;


#endif	// APPLE_SMC_H
