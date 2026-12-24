/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*	qsort() with elements of 1 to 64 bytes, at any alignment: the result has to
	be sorted, and no element may be lost or damaged. The latter also when the
	comparison function is random, as in programs that shuffle an array that
	way. */


#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define MAX_COUNT	200
#define MAX_SIZE	64

static size_t sSize;
static unsigned int sSeed = 1;


static unsigned int
next_random(void)
{
	sSeed = sSeed * 1103515245 + 12345;
	return sSeed >> 16;
}


/* The first byte is the element's number, the others follow from it. */
static int
compare(const void* a, const void* b)
{
	return *(const unsigned char*)a - *(const unsigned char*)b;
}


static int
compare_random(const void* a, const void* b)
{
	return (int)(next_random() % 3) - 1;
}


static int
test(size_t count, size_t offset, int shuffle)
{
	static unsigned char buffer[MAX_COUNT * MAX_SIZE + 16];
	unsigned char seen[MAX_COUNT];
	unsigned char* array = buffer + offset;
	size_t i, j;

	for (i = 0; i < count; i++) {
		for (j = 0; j < sSize; j++)
			array[i * sSize + j] = (i * 7 % count) * (j + 1);
	}
	memset(seen, 0, sizeof(seen));

	/* 7 has no factor in common with count: each number is there once */
	qsort(array, count, sSize, shuffle ? &compare_random : &compare);

	for (i = 0; i < count; i++) {
		unsigned char number = array[i * sSize];
		if (number >= count || seen[number]++ != 0
			|| (!shuffle && number != i)) {
			break;
		}
		for (j = 0; j < sSize; j++) {
			if (array[i * sSize + j] != (unsigned char)(number * (j + 1)))
				break;
		}
		if (j < sSize)
			break;
	}
	if (i == count)
		return 0;

	printf("FAILED: %zu elements of %zu bytes, offset %zu, %s: element %zu\n",
		count, sSize, offset, shuffle ? "shuffled" : "sorted", i);
	return 1;
}


int
main(void)
{
	int failures = 0;
	int round;

	for (round = 0; round < 100 && failures < 10; round++) {
		for (sSize = 1; sSize <= MAX_SIZE; sSize++) {
			size_t count = next_random() % (MAX_COUNT + 1);
			if (count % 7 == 0)
				count++;
			if (count > MAX_COUNT)
				count = MAX_COUNT;
			failures += test(count, next_random() % 16, round % 2);
		}
	}

	if (failures == 0)
		printf("ok\n");
	return failures == 0 ? 0 : 1;
}
