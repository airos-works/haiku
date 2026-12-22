/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef PARALLEL_H
#define PARALLEL_H


#include <functional>


// Calls the function for ranges that together cover 0 to count, on the
// caller's thread and on a pool of helpers, and returns when all are done. A
// range has at least "grain" items (the last may have fewer). It may be used
// from several threads at once, and from within the function.
void parallel_for(int count, int grain,
	const std::function<void(int from, int to)>& function);


#endif	// PARALLEL_H
