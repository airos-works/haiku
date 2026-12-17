/*
 * Copyright 2001-2009, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Pahtz <pahtz@yahoo.com.au>
 *		Axel Dörfler, axeld@pinc-software.de
 */


/*!	Class for low-overhead port-based messaging */


#include <ServerLink.h>

#include <stdlib.h>
#include <string.h>
#include <new>

#include <OS.h>

#include <ServerProtocol.h>


namespace BPrivate {


static const bigtime_t kReplyCheckInterval = 1000000;


ServerLink::ServerLink()
{
}


ServerLink::~ServerLink()
{
}


void
ServerLink::SetTo(port_id sender, port_id receiver)
{
	fSender->SetPort(sender);
	fReceiver->SetPort(receiver);
}


status_t
ServerLink::FlushWithReply(int32& code)
{
	status_t status = Flush(B_INFINITE_TIMEOUT, true);
	if (status < B_OK)
		return status;

	// Wait for the reply in steps, and give up once the other side's port is
	// gone: a reply port is ours, so it stays open when the app_server dies
	// (is killed) before it answers, and waiting for it forever kept the
	// thread -- and the AppServerLink lock it usually holds -- from ever
	// reaching the restarted server: the whole application froze.
	const port_id target = SenderPort();
	while (true) {
		status = GetNextMessage(code, kReplyCheckInterval);
		if (status != B_TIMED_OUT && status != B_WOULD_BLOCK)
			return status;

		port_info info;
		if (target >= 0 && get_port_info(target, &info) != B_OK) {
			// The reply may have come in just before the port went away.
			if (GetNextMessage(code, 0) == B_OK)
				return B_OK;
			return B_BAD_PORT_ID;
		}
	}
}


}	// namespace BPrivate
