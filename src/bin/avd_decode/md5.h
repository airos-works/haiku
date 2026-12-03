/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef AVD_DECODE_MD5_H
#define AVD_DECODE_MD5_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
	uint32_t	h[4];
	uint64_t	length;
	uint8_t		buffer[64];
	size_t		used;
} Md5;

#ifdef __cplusplus
extern "C" {
#endif

void md5_init(Md5 *m);
void md5_update(Md5 *m, const void *data, size_t size);
void md5_final(Md5 *m, char hex[33]);

#ifdef __cplusplus
}
#endif

#endif
