#include <Drivers.h>

#include "nv-haiku-kernel.h"


// Only this small front end lives under drivers/dev/graphics. The resource
// manager is a shared kernel module, also used by nvidia_rm_modeset.
static nvidia_module_info* sModule;

_EXPORT int32 api_version = B_CUR_DRIVER_API_VERSION;


_EXPORT status_t
init_driver()
{
	return get_module(NV_HAIKU_MODULE_NAME, (module_info**)&sModule);
}


_EXPORT void
uninit_driver()
{
	put_module(NV_HAIKU_MODULE_NAME);
	sModule = nullptr;
}


_EXPORT const char**
publish_devices()
{
	return sModule->publish_devices();
}


_EXPORT device_hooks*
find_device(const char* name)
{
	return sModule->find_device(name);
}
