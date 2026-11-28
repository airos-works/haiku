/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	vm_agent: shares the clipboard, and files, with the host of the virtual
	machine air/OS runs in (docs/airos/VM-AGENT.md).

	- QEMU, libvirt, virt-manager, UTM: the SPICE agent protocol on the VirtIO
	  serial port "com.redhat.spice.0" (SpiceAgent), with files copied on the
	  host fetched over "org.spice-space.webdav.0" when there is one.
	- VMware: the clipboard's text through the backdoor (VMwareAgent).

	Started with every desktop session; it quits at once when there is no
	such host.
*/


#include <dirent.h>
#include <stdio.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

#include <Application.h>
#include <Clipboard.h>

#include <PromisedFiles.h>
#include <virtio_console_driver.h>

#include "SpiceAgent.h"
#include "SpiceProtocol.h"
#include "VMwareAgent.h"


static const char* kSignature = "application/x-vnd.airOS-vm_agent";


static bool
under_hypervisor()
{
#if defined(__i386__) || defined(__x86_64__)
	uint32 eax, ebx, ecx, edx;
	asm volatile("cpuid" : "=a" (eax), "=b" (ebx), "=c" (ecx), "=d" (edx)
		: "a" (1), "c" (0));
	return (ecx & (1u << 31)) != 0;
#else
	// no cheap test: the VirtIO port decides
	return true;
#endif
}


/*!	Looks for the port: listing /dev/misc has the VirtIO serial driver
	attach, and the host announces its ports a moment later.
*/
static bool
find_port(const char* name, BString& path, bigtime_t timeout)
{
	path.SetToFormat("%s/%s", VIRTIO_PORTS_DEVICE_DIRECTORY, name);

	bigtime_t deadline = system_time() + timeout;
	do {
		DIR* dir = opendir("/dev/misc");
		if (dir != NULL)
			closedir(dir);

		struct stat st;
		if (stat(path.String(), &st) == 0)
			return true;
		snooze(100000);
	} while (system_time() < deadline);
	return false;
}


class VMAgent : public BApplication {
public:
								VMAgent();
	virtual						~VMAgent();

	virtual	void				ReadyToRun();
	virtual	void				MessageReceived(BMessage* message);

private:
			SpiceAgent*			fSpice;
			VMwareAgent*		fVMware;
};


VMAgent::VMAgent()
	:
	BApplication(kSignature),
	fSpice(NULL),
	fVMware(NULL)
{
}


VMAgent::~VMAgent()
{
	be_clipboard->StopWatching(be_app_messenger);
	delete fSpice;
	delete fVMware;
}


void
VMAgent::ReadyToRun()
{
	if (!under_hypervisor()) {
		Quit();
		return;
	}

	if (VMwareAgent::IsVMware()) {
		fVMware = new VMwareAgent;
		if (fVMware->Start() != B_OK) {
			delete fVMware;
			fVMware = NULL;
		}
	}

	BString agentPort;
	if (find_port(VD_AGENT_PORT_NAME, agentPort, 3000000)) {
		BString webdavPort;
		bool webdav = find_port(VD_WEBDAV_PORT_NAME, webdavPort, 0);

		fSpice = new SpiceAgent(be_app_messenger);
		status_t status = fSpice->Start(agentPort.String(),
			webdav ? webdavPort.String() : NULL);
		if (status != B_OK) {
			syslog(LOG_ERR, "vm_agent: %s: %s", agentPort.String(),
				strerror(status));
			delete fSpice;
			fSpice = NULL;
		} else {
			syslog(LOG_INFO, "vm_agent: SPICE agent on %s%s",
				agentPort.String(), webdav ? ", with WebDAV" : "");
		}
	}

	if (fSpice == NULL && fVMware == NULL) {
		Quit();
		return;
	}

	be_clipboard->StartWatching(be_app_messenger);
}


void
VMAgent::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case B_CLIPBOARD_CHANGED:
			if (fSpice != NULL)
				fSpice->GuestClipboardChanged();
			break;

		case B_PROMISED_FILES_PASTE:
			if (fSpice != NULL)
				fSpice->PastePromisedFiles(message);
			break;

		default:
			BApplication::MessageReceived(message);
			break;
	}
}


int
main()
{
	VMAgent agent;
	agent.Run();
	return 0;
}
