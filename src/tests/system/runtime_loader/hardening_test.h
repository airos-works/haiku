/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef HARDENING_TEST_H
#define HARDENING_TEST_H


int fortify_level();
int fortify_fits();
int fortify_overflow(int which, int length);


#endif	// HARDENING_TEST_H
