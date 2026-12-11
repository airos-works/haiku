/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _FORTIFY_STRING_H_
#define _FORTIFY_STRING_H_

/* Included by <string.h>, inside its extern "C" block. */

#include <fortify/fortify.h>

#ifdef __HAIKU_FORTIFY_LEVEL

extern void	*__memcpy_chk(void *dest, const void *source, size_t length,
	size_t destSize);
extern void	*__memmove_chk(void *dest, const void *source, size_t length,
	size_t destSize);
extern void	*__memset_chk(void *dest, int value, size_t length,
	size_t destSize);
extern char	*__strcpy_chk(char *dest, const char *source, size_t destSize);
extern char	*__stpcpy_chk(char *dest, const char *source, size_t destSize);
extern char	*__strncpy_chk(char *dest, const char *source, size_t length,
	size_t destSize);
extern char	*__stpncpy_chk(char *dest, const char *source, size_t length,
	size_t destSize);
extern char	*__strcat_chk(char *dest, const char *source, size_t destSize);
extern char	*__strncat_chk(char *dest, const char *source, size_t length,
	size_t destSize);


__haiku_fortify_function void *
memcpy(void *dest, const void *source, size_t length)
{
	return __builtin___memcpy_chk(dest, source, length, __haiku_bos0(dest));
}


__haiku_fortify_function void *
memmove(void *dest, const void *source, size_t length)
{
	return __builtin___memmove_chk(dest, source, length, __haiku_bos0(dest));
}


__haiku_fortify_function void *
memset(void *dest, int value, size_t length)
{
	return __builtin___memset_chk(dest, value, length, __haiku_bos0(dest));
}


__haiku_fortify_function char *
strcpy(char *dest, const char *source)
{
	return __builtin___strcpy_chk(dest, source, __haiku_bos(dest));
}


__haiku_fortify_function char *
stpcpy(char *dest, const char *source)
{
	return __builtin___stpcpy_chk(dest, source, __haiku_bos(dest));
}


__haiku_fortify_function char *
strncpy(char *dest, const char *source, size_t length)
{
	return __builtin___strncpy_chk(dest, source, length, __haiku_bos(dest));
}


__haiku_fortify_function char *
stpncpy(char *dest, const char *source, size_t length)
{
	return __builtin___stpncpy_chk(dest, source, length, __haiku_bos(dest));
}


__haiku_fortify_function char *
strcat(char *dest, const char *source)
{
	return __builtin___strcat_chk(dest, source, __haiku_bos(dest));
}


__haiku_fortify_function char *
strncat(char *dest, const char *source, size_t length)
{
	return __builtin___strncat_chk(dest, source, length, __haiku_bos(dest));
}

#endif	/* __HAIKU_FORTIFY_LEVEL */

#endif	/* _FORTIFY_STRING_H_ */
