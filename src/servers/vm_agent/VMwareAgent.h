/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef VMWARE_AGENT_H
#define VMWARE_AGENT_H


#include <OS.h>
#include <String.h>


/*!	Text on the clipboard with a VMware host (Workstation, Fusion, Player),
	through the "backdoor" I/O port: the host's text is fetched when the
	pointer enters the virtual machine's window, and the guest's is handed
	over when it leaves, as VMware's own tools do for guests without its
	newer copy and paste protocol.
*/
class VMwareAgent {
public:
								VMwareAgent();
								~VMwareAgent();

	static	bool				IsVMware();

			status_t			Start();

private:
	static	status_t			_ThreadEntry(void* self);
			void				_Run();
			bool				_PointerGrabbed();
			void				_FetchHostText(int32& tries);
			void				_SendGuestText();

			thread_id			fThread;
	volatile bool				fQuit;
			BString				fLastHostText;
};


#endif	// VMWARE_AGENT_H
