/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include "Providers.h"

#include <string.h>

#include <Catalog.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Providers"


static const cloud_provider_field kGoogleFields[] = {
	{ "client_id", B_TRANSLATE_MARK("Client ID:"), kCloudFieldText, false,
		B_TRANSLATE_MARK("Google wants every program that reaches Drive to "
			"have an OAuth client of its own. Create one in the Google Cloud "
			"console (type \"Desktop app\") and paste its ID and secret "
			"here. Without one, rclone's shared client is used while Google "
			"still allows it.") },
	{ "client_secret", B_TRANSLATE_MARK("Client secret:"), kCloudFieldPassword,
		false, NULL },
	{ NULL, NULL, kCloudFieldText, false, NULL }
};

static const cloud_provider_field kProtonFields[] = {
	{ "username", B_TRANSLATE_MARK("Proton account:"), kCloudFieldText, true,
		NULL },
	{ "password", B_TRANSLATE_MARK("Password:"), kCloudFieldPassword, true,
		NULL },
	{ "2fa", B_TRANSLATE_MARK("Two-factor code:"), kCloudFieldText, false,
		B_TRANSLATE_MARK("The current code from your authenticator app, if "
			"the account uses two-factor authentication.") },
	{ "mailbox_password", B_TRANSLATE_MARK("Mailbox password:"),
		kCloudFieldPassword, false,
		B_TRANSLATE_MARK("Only for accounts in two-password mode.") },
	{ NULL, NULL, kCloudFieldText, false, NULL }
};

static const cloud_provider_field kMegaFields[] = {
	{ "user", B_TRANSLATE_MARK("E-mail address:"), kCloudFieldText, true,
		NULL },
	{ "pass", B_TRANSLATE_MARK("Password:"), kCloudFieldPassword, true, NULL },
	{ "2fa", B_TRANSLATE_MARK("Two-factor code:"), kCloudFieldText, false,
		B_TRANSLATE_MARK("The current code from your authenticator app, if "
			"the account uses two-factor authentication.") },
	{ NULL, NULL, kCloudFieldText, false, NULL }
};

static const cloud_provider_field kICloudFields[] = {
	{ "apple_id", B_TRANSLATE_MARK("Apple Account:"), kCloudFieldText, true,
		NULL },
	{ "password", B_TRANSLATE_MARK("Password:"), kCloudFieldPassword, true,
		B_TRANSLATE_MARK("Your Apple Account password, not an app-specific "
			"one. Apple then sends a verification code to your devices.") },
	{ NULL, NULL, kCloudFieldText, false, NULL }
};

static const cloud_provider_field kWebDAVFields[] = {
	{ "url", B_TRANSLATE_MARK("Server address:"), kCloudFieldURL, true,
		B_TRANSLATE_MARK("The WebDAV address of the server, such as "
			"https://example.com/remote.php/dav/files/name") },
	{ "user", B_TRANSLATE_MARK("User name:"), kCloudFieldText, false, NULL },
	{ "pass", B_TRANSLATE_MARK("Password:"), kCloudFieldPassword, false,
		B_TRANSLATE_MARK("For Nextcloud, an app password from the account's "
			"security settings works best.") },
	{ NULL, NULL, kCloudFieldText, false, NULL }
};

static const cloud_provider_field kSFTPFields[] = {
	{ "host", B_TRANSLATE_MARK("Server:"), kCloudFieldText, true, NULL },
	{ "port", B_TRANSLATE_MARK("Port:"), kCloudFieldText, false,
		B_TRANSLATE_MARK("22 unless the server says otherwise.") },
	{ "user", B_TRANSLATE_MARK("User name:"), kCloudFieldText, true, NULL },
	{ "pass", B_TRANSLATE_MARK("Password:"), kCloudFieldPassword, false,
		B_TRANSLATE_MARK("Leave empty to sign in with the SSH keys in "
			"~/config/settings/ssh.") },
	{ NULL, NULL, kCloudFieldText, false, NULL }
};

static const char* const kGoogleOptions[] = { "scope", "drive", NULL };
static const char* const kICloudOptions[] = { "service", "drive", NULL };
static const char* const kNextcloudOptions[] = { "vendor", "nextcloud", NULL };
static const char* const kWebDAVOptions[] = { "vendor", "other", NULL };


static const cloud_provider kProviders[] = {
	{ "dropbox", "dropbox", "Dropbox", true,
		B_TRANSLATE_MARK("Sign in on Dropbox's web page."),
		NULL, NULL, NULL },
	{ "drive", "drive", "Google Drive", true,
		B_TRANSLATE_MARK("Sign in with Google in your browser. If you have an "
			"OAuth client, enter its details below."),
		kGoogleFields, kGoogleOptions,
		"https://rclone.org/drive/#making-your-own-client-id" },
	{ "onedrive", "onedrive", "OneDrive", true,
		B_TRANSLATE_MARK("Sign in with your personal, work or school Microsoft "
			"account in your browser."),
		NULL, NULL, NULL },
	{ "box", "box", "Box", true,
		B_TRANSLATE_MARK("Sign in on Box's web page."),
		NULL, NULL, NULL },
	{ "pcloud", "pcloud", "pCloud", true,
		B_TRANSLATE_MARK("Sign in on pCloud's web page."),
		NULL, NULL, NULL },
	{ "protondrive", "protondrive", "Proton Drive", false,
		B_TRANSLATE_MARK("End-to-end encrypted storage. Sign in with your "
			"Proton account."),
		kProtonFields, NULL, NULL },
	{ "mega", "mega", "MEGA", false,
		B_TRANSLATE_MARK("Sign in with your MEGA e-mail address and "
			"password."),
		kMegaFields, NULL, NULL },
	{ "icloud", "iclouddrive", "iCloud Drive", false,
		B_TRANSLATE_MARK("Sign in with your Apple Account and a verification "
			"code."),
		kICloudFields, kICloudOptions, NULL },
	{ "nextcloud", "webdav", "Nextcloud", false,
		B_TRANSLATE_MARK("Enter the WebDAV address from your Nextcloud Files settings."),
		kWebDAVFields, kNextcloudOptions, NULL },
	{ "webdav", "webdav", "WebDAV", false,
		B_TRANSLATE_MARK("Enter the WebDAV address provided by your server."),
		kWebDAVFields, kWebDAVOptions, NULL },
	{ "sftp", "sftp", "SFTP", false,
		B_TRANSLATE_MARK("Connect to your server with an SSH key or password."),
		kSFTPFields, NULL, NULL }
};


int32
CountCloudProviders()
{
	return sizeof(kProviders) / sizeof(kProviders[0]);
}


const cloud_provider*
CloudProviderAt(int32 index)
{
	if (index < 0 || index >= CountCloudProviders())
		return NULL;
	return &kProviders[index];
}


const cloud_provider*
FindCloudProvider(const char* id)
{
	if (id == NULL)
		return NULL;
	for (int32 i = 0; i < CountCloudProviders(); i++) {
		if (strcmp(kProviders[i].id, id) == 0)
			return &kProviders[i];
	}
	return NULL;
}
