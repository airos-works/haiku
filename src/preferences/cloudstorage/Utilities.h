/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef CLOUD_STORAGE_UTILITIES_H
#define CLOUD_STORAGE_UTILITIES_H


#include <GraphicsDefs.h>
#include <Message.h>
#include <Messenger.h>
#include <Rect.h>
#include <String.h>


class BView;
struct cloud_provider;


// The server, started when it does not run yet.
BMessenger	CloudServer();
// Sends a request and waits for the answer; B_OK only when the server said
// so. _text gets what the server has to say about a failure.
status_t	CloudRequest(BMessage& request, BMessage* _reply = NULL,
				BString* _text = NULL);

// A service's mark in lists: a cloud on the service's color.
void		DrawProviderBadge(BView* view, BRect frame,
				const cloud_provider* provider, bool enabled = true);

// One line about an account ("account" message of the server's state).
BString		AccountStatusText(const BMessage& account);
// The color of the dot beside it.
rgb_color	AccountStatusColor(const BMessage& account);
BString		UsageText(const BMessage& account);
BString		LastSyncText(const BMessage& account);

// "~/Cloud Storage/NAME", with a number when another account or a file is
// in the way.
BString		DefaultAccountFolder(const char* name, const BMessage& state);


#endif	// CLOUD_STORAGE_UTILITIES_H
