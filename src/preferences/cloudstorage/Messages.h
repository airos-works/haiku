/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef CLOUD_STORAGE_MESSAGES_H
#define CLOUD_STORAGE_MESSAGES_H


#include <SupportDefs.h>


// What the views ask of the window; "id" names the account.
enum {
	kMsgAddAccount			= 'aadd',
	kMsgRemoveAccount		= 'arem',
	kMsgRemoveConfirmed		= 'arcf',
	kMsgAccountSelected		= 'asel',
	kMsgChangeFolder		= 'achf',
	kMsgFolderChosen		= 'afch',
	kMsgFolderConfirmed		= 'afcf',
	kMsgOpenFolder			= 'aopf',
	kMsgSignInAgain			= 'asia',
	kMsgSettingChanged		= 'sett',
	// from the sign-in window: "id" of the account to show
	kMsgShowAccount			= 'asho'
};


#endif	// CLOUD_STORAGE_MESSAGES_H
