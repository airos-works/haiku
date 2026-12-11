/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _FORTIFY_FORTIFY_H_
#define _FORTIFY_FORTIFY_H_

/* _FORTIFY_SOURCE: with optimization on, the string, stdio, unistd and
 * stdlib headers wrap the functions that write to a caller's buffer. Where
 * the compiler knows the size of the buffer, the wrapper passes it to a
 * checking function in libroot (__memcpy_chk() and friends), which aborts the
 * program with "buffer overflow detected" instead of writing past the end.
 * Where the size is known not to be exceeded, or not known at all, the
 * compiler calls the plain function.
 *
 * Level 1 checks against the size of the whole object a pointer points
 * into, level 2 against the closest member of a struct for the string
 * functions, level 3 also takes sizes known only at run time
 * (__builtin_dynamic_object_size()), like glibc.
 */

#if defined(_FORTIFY_SOURCE) && _FORTIFY_SOURCE > 0 \
	&& defined(__OPTIMIZE__) && __OPTIMIZE__ > 0 \
	&& (defined(__clang__) || (defined(__GNUC__) && __GNUC__ >= 4))

#	if defined(__has_builtin)
#		if __has_builtin(__builtin_dynamic_object_size)
#			define __HAIKU_HAVE_DYNAMIC_OBJECT_SIZE 1
#		endif
#	elif !defined(__clang__) && __GNUC__ >= 12
#		define __HAIKU_HAVE_DYNAMIC_OBJECT_SIZE 1
#	endif

#	if _FORTIFY_SOURCE > 2 && defined(__HAIKU_HAVE_DYNAMIC_OBJECT_SIZE)
#		define __HAIKU_FORTIFY_LEVEL 3
#		define __haiku_bos(ptr)		__builtin_dynamic_object_size((ptr), 1)
#		define __haiku_bos0(ptr)	__builtin_dynamic_object_size((ptr), 0)
#	elif _FORTIFY_SOURCE > 1
#		define __HAIKU_FORTIFY_LEVEL 2
#		define __haiku_bos(ptr)		__builtin_object_size((ptr), 1)
#		define __haiku_bos0(ptr)	__builtin_object_size((ptr), 0)
#	else
#		define __HAIKU_FORTIFY_LEVEL 1
#		define __haiku_bos(ptr)		__builtin_object_size((ptr), 0)
#		define __haiku_bos0(ptr)	__builtin_object_size((ptr), 0)
#	endif

/* An inline definition only: the out of line function stays libroot's. */
#	define __haiku_fortify_function \
		extern __inline __attribute__((__always_inline__, __gnu_inline__))

/* The libroot function itself, for a wrapper that has the same name. */
#	define __haiku_fortify_alias(name)	__asm__(#name)

/* Whether a size of known value (n) cannot overflow the buffer (size). */
#	define __haiku_fortify_safe(n, size) \
		((size) == (size_t)-1 \
			|| (__builtin_constant_p((n) <= (size)) && (n) <= (size)))

#endif

#endif	/* _FORTIFY_FORTIFY_H_ */
