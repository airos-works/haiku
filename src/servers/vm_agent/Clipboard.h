/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef VM_AGENT_CLIPBOARD_H
#define VM_AGENT_CLIPBOARD_H


#include <DataIO.h>
#include <Messenger.h>
#include <String.h>
#include <StringList.h>


/*!	What the host's clipboard holds, as far as vm_agent took it over. */
struct HostClipboard {
								HostClipboard();

			bool				hasText;
			BString				text;
			bool				hasImage;
			BString				imageType;	// "image/png", ...
			BMallocIO			png;		// the image, in that type
			bool				hasFiles;
			BStringList			fileNames;
				// what Tracker shows; the files come from the originator
			BMessenger			originator;
			int64				token;
};


namespace GuestClipboard {

// Whether the guest's clipboard holds what vm_agent put there from the
// host, so that it is not sent back.
bool		IsFromHost();

bool		HasText();
status_t	GetText(BString& text);

bool		HasImage();
status_t	GetPNG(BMallocIO& png);

// Replaces the guest's clipboard with what the host has.
status_t	Put(const HostClipboard& host);

}	// namespace GuestClipboard


#endif	// VM_AGENT_CLIPBOARD_H
