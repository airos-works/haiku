/*
 * Copyright 2026, Haiku, Inc.
 * Distributed under the terms of the MIT License.
 */
#ifndef _KERNEL_ARCH_X86_64_THREAD_TIME_MACROS_H
#define _KERNEL_ARCH_X86_64_THREAD_TIME_MACROS_H


/*	The CPU time accounting of the way into and out of the kernel, what
	Thread::AccountUserTime() and Thread::AccountKernelTime() do in C++.

	Every system call, and every interrupt and page fault of a program, comes
	through here twice, hence no lock and no function call:
	- Only the thread itself writes its times, with interrupts disabled. Who
	  reads them looks at time_sequence, and tries again if that was odd or has
	  changed. Other processors see the stores of one in their order.
	- The clock is read after the others can see that time_sequence is odd, which
	  takes the LOCK prefix: it is the barrier, no one else writes to it. If the
	  processor were held up between the two (by the host of a virtual machine,
	  or by firmware) while they still see an even one, they would count on to a
	  later time than the one that is entered here, and see the time go
	  backwards afterwards.
	- The clock is system_time() without its wait for the instructions before
	  it. It counts for the thread what those take, a few nanoseconds. Other
	  than between processors that cannot make the time go backwards: RDTSC is
	  not executed before an earlier RDTSC.

	R12 must contain the current thread pointer, interrupts must be disabled.
	RAX, RCX and RDX are overwritten.
*/

/*	RDX = system_time() */
#define GET_SYSTEM_TIME()										\
	rdtsc;														\
	shlq	$32, %rdx;											\
	orq		%rdx, %rax;											\
	mulq	__x86_system_time_factor(%rip);

#define UPDATE_THREAD_TIME(timeField, inKernel)					\
	lock incl	THREAD_time_sequence(%r12);						\
	GET_SYSTEM_TIME()											\
																\
	/* thread->timeField += now - thread->last_time; */			\
	movq	%rdx, %rcx;											\
	subq	THREAD_last_time(%r12), %rcx;						\
	addq	%rcx, timeField(%r12);								\
																\
	/* thread->last_time = now; */								\
	movq	%rdx, THREAD_last_time(%r12);						\
																\
	/* thread->in_kernel = inKernel; */							\
	movb	$inKernel, THREAD_in_kernel(%r12);					\
																\
	incl	THREAD_time_sequence(%r12);

#define UPDATE_THREAD_USER_TIME()								\
	UPDATE_THREAD_TIME(THREAD_user_time, 1)

#define UPDATE_THREAD_KERNEL_TIME()								\
	UPDATE_THREAD_TIME(THREAD_kernel_time, 0)


#endif	/* _KERNEL_ARCH_X86_64_THREAD_TIME_MACROS_H */
