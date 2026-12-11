/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _FORTIFY_STDLIB_H_
#define _FORTIFY_STDLIB_H_

/* Included by <stdlib.h>, inside its extern "C" block. */

#include <fortify/fortify.h>
#include <limits.h>

#ifdef __HAIKU_FORTIFY_LEVEL

extern char	*__realpath_chk(const char *path, char *resolved,
	size_t resolvedSize);
extern char	*__haiku_realpath_alias(const char *path, char *resolved)
	__haiku_fortify_alias(realpath);


/* realpath() writes up to PATH_MAX bytes to resolved: a smaller buffer is an
 * error even if the path would fit (as glibc). */
__haiku_fortify_function char *
realpath(const char *path, char *resolved)
{
	size_t size = __haiku_bos(resolved);
	if (resolved == 0 || __haiku_fortify_safe((size_t)PATH_MAX, size))
		return __haiku_realpath_alias(path, resolved);
	return __realpath_chk(path, resolved, size);
}

#endif	/* __HAIKU_FORTIFY_LEVEL */

#endif	/* _FORTIFY_STDLIB_H_ */
