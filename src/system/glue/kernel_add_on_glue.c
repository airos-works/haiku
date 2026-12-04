/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	Linked into every kernel add-on (HAIKU_KERNEL_ADDON_BEGIN_GLUE_CODE).

	arm64: GCC turns every atomic operation into a call of a libgcc helper
	that picks the LSE instructions or load/store-exclusive loops by a flag
	of its own, hidden in each image. A kernel add-on has no constructors
	that could set it, so it is exported here by address, and the kernel
	sets it when it loads the add-on, as it has set its own (elf.cpp,
	arch_cpu.cpp; airos-works/haiku#334).
*/


typedef int kernel_add_on_glue_not_empty;


#if defined(__aarch64__)

extern _Bool __aarch64_have_lse_atomics __attribute__((visibility("hidden")));

_Bool* const __haiku_kernel_add_on_lse_atomics = &__aarch64_have_lse_atomics;

#endif
