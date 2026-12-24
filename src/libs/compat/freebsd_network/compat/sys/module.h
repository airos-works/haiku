#ifndef _FBSD_COMPAT_SYS_MODULE_H_
#define _FBSD_COMPAT_SYS_MODULE_H_


#include <driver_pci_ids.h>
#include <sys/linker_set.h>


typedef struct module* module_t;

typedef enum modeventtype {
	MOD_LOAD,
	MOD_UNLOAD,
	MOD_SHUTDOWN,
	MOD_QUIESCE
} modeventtype_t;


#define DECLARE_MODULE(name, data, sub, order)

#define MODULE_VERSION(name, version)
#define MODULE_DEPEND(module, mdepend, vmin, vpref, vmax)
/* Only used for PCI. The driver's Jamfile has to use SetDriverPciIds, too. */
#define	MODULE_PNP_INFO(d, b, unique, t, n) \
	DRIVER_PCI_IDS(b##_##unique, d, t, n)

#endif
