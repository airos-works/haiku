/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _FORTIFY_UNISTD_H_
#define _FORTIFY_UNISTD_H_

/* Included by <unistd.h>, inside its extern "C" block. */

#include <fortify/fortify.h>

#ifdef __HAIKU_FORTIFY_LEVEL

extern ssize_t	__read_chk(int fd, void *buffer, size_t count,
	size_t bufferSize);
extern ssize_t	__pread_chk(int fd, void *buffer, size_t count, off_t pos,
	size_t bufferSize);
extern ssize_t	__readlink_chk(const char *path, char *buffer,
	size_t bufferSize, size_t realBufferSize);
extern char		*__getcwd_chk(char *buffer, size_t size, size_t bufferSize);

extern ssize_t	__haiku_read_alias(int fd, void *buffer, size_t count)
	__haiku_fortify_alias(read);
extern ssize_t	__haiku_pread_alias(int fd, void *buffer, size_t count,
	off_t pos) __haiku_fortify_alias(pread);
extern ssize_t	__haiku_readlink_alias(const char *path, char *buffer,
	size_t bufferSize) __haiku_fortify_alias(readlink);
extern char		*__haiku_getcwd_alias(char *buffer, size_t size)
	__haiku_fortify_alias(getcwd);


__haiku_fortify_function ssize_t
read(int fd, void *buffer, size_t count)
{
	size_t size = __haiku_bos0(buffer);
	if (__haiku_fortify_safe(count, size))
		return __haiku_read_alias(fd, buffer, count);
	return __read_chk(fd, buffer, count, size);
}


__haiku_fortify_function ssize_t
pread(int fd, void *buffer, size_t count, off_t pos)
{
	size_t size = __haiku_bos0(buffer);
	if (__haiku_fortify_safe(count, size))
		return __haiku_pread_alias(fd, buffer, count, pos);
	return __pread_chk(fd, buffer, count, pos, size);
}


__haiku_fortify_function ssize_t
readlink(const char *path, char *buffer, size_t bufferSize)
{
	size_t size = __haiku_bos(buffer);
	if (__haiku_fortify_safe(bufferSize, size))
		return __haiku_readlink_alias(path, buffer, bufferSize);
	return __readlink_chk(path, buffer, bufferSize, size);
}


__haiku_fortify_function char *
getcwd(char *buffer, size_t size)
{
	size_t bufferSize = __haiku_bos(buffer);
	if (__haiku_fortify_safe(size, bufferSize))
		return __haiku_getcwd_alias(buffer, size);
	return __getcwd_chk(buffer, size, bufferSize);
}

#endif	/* __HAIKU_FORTIFY_LEVEL */

#endif	/* _FORTIFY_UNISTD_H_ */
