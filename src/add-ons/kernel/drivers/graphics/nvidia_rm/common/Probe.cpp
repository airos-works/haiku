#include <Drivers.h>
#include <KernelExport.h>
#include <errno.h>

#include "SupportedGPU.h"


// Both legacy drivers can be the first to request RM. In particular, /dev
// is scanned while mounting the boot volume, before /dev/graphics. Avoid
// reading the entire RM image from installation media just to scan PCI.
_EXPORT status_t
init_hardware()
{
	pci_module_info* pci;
	status_t status = get_module(B_PCI_MODULE_NAME, (module_info**)&pci);
	if (status != B_OK)
		return status;

	status = ENODEV;
	pci_info info;
	for (int32 i = 0; pci->get_nth_pci_info(i, &info) == B_OK; i++) {
		if (IsSupportedGPU(info)) {
			status = B_OK;
			break;
		}
	}
	put_module(B_PCI_MODULE_NAME);
	if (status != B_OK)
		dprintf("nvidia_rm: no supported PCI display controller\n");
	return status;
}
