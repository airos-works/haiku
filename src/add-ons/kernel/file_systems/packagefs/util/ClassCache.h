/*
 * Copyright 2019, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef CLASSCACHE_H
#define CLASSCACHE_H


#include <slab/Slab.h>
#include <util/atomic.h>


/*!	Creates the cache, unless another thread is quicker: packages are loaded in
	several threads.
*/
static inline object_cache*
create_class_cache(object_cache** _cache, const char* name, size_t size)
{
	object_cache* cache = create_object_cache(name, size, CACHE_NO_DEPOT);
	if (cache == NULL)
		return NULL;

	object_cache* previous = atomic_pointer_test_and_set(_cache, cache,
		(object_cache*)NULL);
	if (previous != NULL) {
		delete_object_cache(cache);
		return previous;
	}
	return cache;
}


#define CLASS_CACHE(CLASS) \
	static object_cache* s##CLASS##Cache = NULL; \
	\
	void* \
	CLASS::operator new(size_t size) \
	{ \
		if (size != sizeof(CLASS)) \
			panic("unexpected size passed to operator new!"); \
		object_cache* cache = atomic_pointer_get(&s##CLASS##Cache); \
		if (cache == NULL) { \
			cache = create_class_cache(&s##CLASS##Cache, \
				"pkgfs " #CLASS "s", sizeof(CLASS)); \
		} \
	\
		void* object = NULL; \
		if (cache != NULL) \
			object = object_cache_alloc(cache, 0); \
		return object; \
	} \
	\
	void \
	CLASS::operator delete(void* block) \
	{ \
		object_cache_free(s##CLASS##Cache, block, 0); \
	}


#endif	// CLASSCACHE_H
