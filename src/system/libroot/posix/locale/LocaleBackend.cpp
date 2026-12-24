/*
 * Copyright 2010, Oliver Tappe, zooey@hirschkaefer.de.
 * Distributed under the terms of the MIT License.
 */


#include "LocaleBackend.h"

#include <dlfcn.h>
#include <pthread.h>
#include <string.h>

#include <new>

#include <libroot_private.h>
#include <runtime_loader.h>

#include "LazyLocaleBackend.h"
#include "LocaleInternal.h"


namespace BPrivate {
namespace Libroot {


LocaleBackend* gGlobalLocaleBackend = NULL;
LocaleDataBridge gGlobalLocaleDataBridge = LocaleDataBridge(true);


typedef LocaleBackend* (*create_instance_t)();
typedef void (*destroy_instance_t)(LocaleBackend*);
static create_instance_t sCreateInstanceFunc = NULL;
static destroy_instance_t sDestroyInstanceFunc = NULL;


static pthread_once_t sBackendInitOnce = PTHREAD_ONCE_INIT;


static void
LoadBackend()
{
	// Other threads use gGlobalLocaleBackend as soon as it is set without
	// going through the pthread_once(), so publish it only once it is
	// initialized.
	LocaleBackend* backend;
	LocaleBackend::CreateBackend(backend);
	if (backend != NULL) {
		backend->Initialize(&gGlobalLocaleDataBridge);
		__atomic_store_n(&gGlobalLocaleBackend, backend, __ATOMIC_RELEASE);
	}
}



LocaleBackend::LocaleBackend()
{
}


LocaleBackend::~LocaleBackend()
{
}


status_t
LocaleBackend::LoadBackend()
{
	if (gGlobalLocaleBackend == NULL) {
		pthread_once(&sBackendInitOnce, &BPrivate::Libroot::LoadBackend);
	}

	return gGlobalLocaleBackend != NULL ? B_OK : B_ERROR;
}


status_t
LocaleBackend::CreateBackend(LocaleBackend*& backendOut)
{
	backendOut = new(std::nothrow) LazyLocaleBackend;
	return backendOut != NULL ? B_OK : B_NO_MEMORY;
}


void
LocaleBackend::DestroyBackend(LocaleBackend* instance)
{
	delete instance;
}


/*!	Loads the ICU backend's add-on, unless it is loaded. Several threads can do
	it at once: they get the same one. A lock here, held while waiting for the
	runtime loader's, could deadlock with a library's initialization that uses
	the locale.
	This can happen in any localtime(), so it doesn't use dlopen(): a program
	may still want to know the dlerror() of its own.
*/
bool
LocaleBackend::LoadICUFunctions()
{
	static bigtime_t sNextTry = 0;

	if (__atomic_load_n(&sCreateInstanceFunc, __ATOMIC_ACQUIRE) != NULL)
		return true;
	if (system_time() < atomic_get64(&sNextTry))
		return false;

	void* handle;
	if (__gRuntimeLoader->load_library("libroot-addon-icu.so", RTLD_LAZY,
			__builtin_return_address(0), &handle) < 0) {
		// Don't search for it at every localtime(). But do try again later: it
		// may only have been a lack of memory or file descriptors.
		atomic_set64(&sNextTry, system_time() + 1000000);
		return false;
	}

	void* create;
	void* destroy;
	if (__gRuntimeLoader->get_library_symbol(handle, NULL, "CreateInstance",
			&create) != B_OK
		|| __gRuntimeLoader->get_library_symbol(handle, NULL,
			"DestroyInstance", &destroy) != B_OK) {
		__gRuntimeLoader->unload_library(handle);
		return false;
	}

	__atomic_store_n(&sDestroyInstanceFunc, (destroy_instance_t)destroy,
		__ATOMIC_RELEASE);
	__atomic_store_n(&sCreateInstanceFunc, (create_instance_t)create,
		__ATOMIC_RELEASE);
	return true;
}


/*!	Makes sure that \a instance has its ICU backend, if there is one: for a
	caller that is going to use it while holding a lock. Loading it with that
	lock held could deadlock.
*/
void
LocaleBackend::PrepareICU(LocaleBackend* instance)
{
	static_cast<LazyLocaleBackend*>(instance)->PrepareICU();
}


LocaleBackend*
LocaleBackend::CreateICUBackend()
{
	return sCreateInstanceFunc();
}


void
LocaleBackend::DestroyICUBackend(LocaleBackend* instance)
{
	if (instance != NULL)
		sDestroyInstanceFunc(instance);
}


LocaleBackendData* GetCurrentLocaleInfo()
{
	return GetCurrentThreadLocale()->threadLocaleInfo;
}


void
SetCurrentLocaleInfo(LocaleBackendData* newLocale)
{
	GetCurrentThreadLocale()->threadLocaleInfo = newLocale;
}


LocaleBackend* GetCurrentLocaleBackend()
{
	LocaleBackendData* info = GetCurrentThreadLocale()->threadLocaleInfo;
	if (info != NULL && info->backend != NULL) {
		return info->backend;
	}
	return gGlobalLocaleBackend;
}

}	// namespace Libroot
}	// namespace BPrivate
