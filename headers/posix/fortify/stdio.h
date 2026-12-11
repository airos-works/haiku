/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _FORTIFY_STDIO_H_
#define _FORTIFY_STDIO_H_

/* Included by <stdio.h>, inside its extern "C" block. */

#include <fortify/fortify.h>

#ifdef __HAIKU_FORTIFY_LEVEL

extern int	__sprintf_chk(char *string, int flag, size_t stringSize,
	const char *format, ...);
extern int	__snprintf_chk(char *string, size_t size, int flag,
	size_t stringSize, const char *format, ...);
extern int	__vsprintf_chk(char *string, int flag, size_t stringSize,
	const char *format, va_list ap);
extern int	__vsnprintf_chk(char *string, size_t size, int flag,
	size_t stringSize, const char *format, va_list ap);
extern char	*__fgets_chk(char *string, size_t stringSize, int stringLength,
	FILE *stream);
extern char	*__haiku_fgets_alias(char *string, int stringLength, FILE *stream)
	__haiku_fortify_alias(fgets);


#if !defined(__clang__)
/* Clang has no __builtin_va_arg_pack(): it checks only vsprintf() and
 * vsnprintf(). */

__haiku_fortify_function int
sprintf(char *string, const char *format, ...)
{
	return __builtin___sprintf_chk(string, __HAIKU_FORTIFY_LEVEL - 1,
		__haiku_bos(string), format, __builtin_va_arg_pack());
}


__haiku_fortify_function int
snprintf(char *string, size_t size, const char *format, ...)
{
	return __builtin___snprintf_chk(string, size, __HAIKU_FORTIFY_LEVEL - 1,
		__haiku_bos(string), format, __builtin_va_arg_pack());
}

#endif	/* !__clang__ */


__haiku_fortify_function int
vsprintf(char *string, const char *format, va_list ap)
{
	return __builtin___vsprintf_chk(string, __HAIKU_FORTIFY_LEVEL - 1,
		__haiku_bos(string), format, ap);
}


__haiku_fortify_function int
vsnprintf(char *string, size_t size, const char *format, va_list ap)
{
	return __builtin___vsnprintf_chk(string, size, __HAIKU_FORTIFY_LEVEL - 1,
		__haiku_bos(string), format, ap);
}


__haiku_fortify_function char *
fgets(char *string, int stringLength, FILE *stream)
{
	size_t size = __haiku_bos(string);
	if (stringLength >= 0 && __haiku_fortify_safe((size_t)stringLength, size))
		return __haiku_fgets_alias(string, stringLength, stream);
	return __fgets_chk(string, size, stringLength, stream);
}

#endif	/* __HAIKU_FORTIFY_LEVEL */

#endif	/* _FORTIFY_STDIO_H_ */
