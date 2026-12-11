/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The checking functions programs built with _FORTIFY_SOURCE call
	(headers/posix/fortify): each gets the size of the destination buffer as
	the compiler knows it and ends the program instead of writing past it.
	The names, arguments and checks are glibc's, so that objects built against
	either library agree.
*/


#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>


void __chk_fail(void) __attribute__((__noreturn__));

void* __memcpy_chk(void* dest, const void* source, size_t length,
	size_t destSize);
void* __mempcpy_chk(void* dest, const void* source, size_t length,
	size_t destSize);
void* __memmove_chk(void* dest, const void* source, size_t length,
	size_t destSize);
void* __memset_chk(void* dest, int value, size_t length, size_t destSize);
char* __strcpy_chk(char* dest, const char* source, size_t destSize);
char* __stpcpy_chk(char* dest, const char* source, size_t destSize);
char* __strncpy_chk(char* dest, const char* source, size_t length,
	size_t destSize);
char* __stpncpy_chk(char* dest, const char* source, size_t length,
	size_t destSize);
char* __strcat_chk(char* dest, const char* source, size_t destSize);
char* __strncat_chk(char* dest, const char* source, size_t length,
	size_t destSize);
int __sprintf_chk(char* string, int flag, size_t stringSize,
	const char* format, ...);
int __snprintf_chk(char* string, size_t size, int flag, size_t stringSize,
	const char* format, ...);
int __vsprintf_chk(char* string, int flag, size_t stringSize,
	const char* format, va_list ap);
int __vsnprintf_chk(char* string, size_t size, int flag, size_t stringSize,
	const char* format, va_list ap);
char* __fgets_chk(char* string, size_t stringSize, int stringLength,
	FILE* stream);
ssize_t __read_chk(int fd, void* buffer, size_t count, size_t bufferSize);
ssize_t __pread_chk(int fd, void* buffer, size_t count, off_t pos,
	size_t bufferSize);
ssize_t __readlink_chk(const char* path, char* buffer, size_t bufferSize,
	size_t realBufferSize);
char* __getcwd_chk(char* buffer, size_t size, size_t bufferSize);
char* __realpath_chk(const char* path, char* resolved, size_t resolvedSize);


void
__chk_fail(void)
{
	static const char kMessage[] = "*** buffer overflow detected ***: "
		"terminated\n";
	sigset_t mask;

	write(STDERR_FILENO, kMessage, sizeof(kMessage) - 1);

	// as __stack_chk_fail(): nothing but the abort shall run
	sigfillset(&mask);
	sigdelset(&mask, SIGABRT);
	sigprocmask(SIG_BLOCK, &mask, NULL);

	abort();
}


void*
__memcpy_chk(void* dest, const void* source, size_t length, size_t destSize)
{
	if (length > destSize)
		__chk_fail();
	return memcpy(dest, source, length);
}


void*
__mempcpy_chk(void* dest, const void* source, size_t length, size_t destSize)
{
	if (length > destSize)
		__chk_fail();
	return (char*)memcpy(dest, source, length) + length;
}


void*
__memmove_chk(void* dest, const void* source, size_t length, size_t destSize)
{
	if (length > destSize)
		__chk_fail();
	return memmove(dest, source, length);
}


void*
__memset_chk(void* dest, int value, size_t length, size_t destSize)
{
	if (length > destSize)
		__chk_fail();
	return memset(dest, value, length);
}


char*
__strcpy_chk(char* dest, const char* source, size_t destSize)
{
	size_t length = strlen(source);
	if (length >= destSize)
		__chk_fail();
	return memcpy(dest, source, length + 1);
}


char*
__stpcpy_chk(char* dest, const char* source, size_t destSize)
{
	size_t length = strlen(source);
	if (length >= destSize)
		__chk_fail();
	memcpy(dest, source, length + 1);
	return dest + length;
}


char*
__strncpy_chk(char* dest, const char* source, size_t length, size_t destSize)
{
	if (length > destSize)
		__chk_fail();
	return strncpy(dest, source, length);
}


char*
__stpncpy_chk(char* dest, const char* source, size_t length, size_t destSize)
{
	if (length > destSize)
		__chk_fail();
	return stpncpy(dest, source, length);
}


char*
__strcat_chk(char* dest, const char* source, size_t destSize)
{
	size_t destLength = strnlen(dest, destSize);
	size_t sourceLength = strlen(source);
	if (destLength == destSize || sourceLength >= destSize - destLength)
		__chk_fail();
	memcpy(dest + destLength, source, sourceLength + 1);
	return dest;
}


char*
__strncat_chk(char* dest, const char* source, size_t length, size_t destSize)
{
	size_t destLength = strnlen(dest, destSize);
	size_t sourceLength = strnlen(source, length);
	if (destLength == destSize || sourceLength >= destSize - destLength)
		__chk_fail();
	memcpy(dest + destLength, source, sourceLength);
	dest[destLength + sourceLength] = '\0';
	return dest;
}


int
__vsprintf_chk(char* string, int flag, size_t stringSize, const char* format,
	va_list ap)
{
	int length;

	(void)flag;
	if (stringSize == 0)
		__chk_fail();
	if (stringSize > INT_MAX)
		return vsprintf(string, format, ap);

	// writes at most stringSize bytes; a longer result would have overflowed
	length = vsnprintf(string, stringSize, format, ap);
	if (length >= 0 && (size_t)length >= stringSize)
		__chk_fail();
	return length;
}


int
__sprintf_chk(char* string, int flag, size_t stringSize, const char* format,
	...)
{
	va_list ap;
	int length;

	va_start(ap, format);
	length = __vsprintf_chk(string, flag, stringSize, format, ap);
	va_end(ap);
	return length;
}


int
__vsnprintf_chk(char* string, size_t size, int flag, size_t stringSize,
	const char* format, va_list ap)
{
	(void)flag;
	if (size > stringSize)
		__chk_fail();
	return vsnprintf(string, size, format, ap);
}


int
__snprintf_chk(char* string, size_t size, int flag, size_t stringSize,
	const char* format, ...)
{
	va_list ap;
	int length;

	va_start(ap, format);
	length = __vsnprintf_chk(string, size, flag, stringSize, format, ap);
	va_end(ap);
	return length;
}


char*
__fgets_chk(char* string, size_t stringSize, int stringLength, FILE* stream)
{
	if (stringLength > 0 && (size_t)stringLength > stringSize)
		__chk_fail();
	return fgets(string, stringLength, stream);
}


ssize_t
__read_chk(int fd, void* buffer, size_t count, size_t bufferSize)
{
	if (count > bufferSize)
		__chk_fail();
	return read(fd, buffer, count);
}


ssize_t
__pread_chk(int fd, void* buffer, size_t count, off_t pos, size_t bufferSize)
{
	if (count > bufferSize)
		__chk_fail();
	return pread(fd, buffer, count, pos);
}


ssize_t
__readlink_chk(const char* path, char* buffer, size_t bufferSize,
	size_t realBufferSize)
{
	if (bufferSize > realBufferSize)
		__chk_fail();
	return readlink(path, buffer, bufferSize);
}


char*
__getcwd_chk(char* buffer, size_t size, size_t bufferSize)
{
	if (size > bufferSize)
		__chk_fail();
	return getcwd(buffer, size);
}


char*
__realpath_chk(const char* path, char* resolved, size_t resolvedSize)
{
	if (resolvedSize < PATH_MAX)
		__chk_fail();
	return realpath(path, resolved);
}
