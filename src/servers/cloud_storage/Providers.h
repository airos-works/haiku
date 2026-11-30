/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef CLOUD_STORAGE_PROVIDERS_H
#define CLOUD_STORAGE_PROVIDERS_H


/*!	The cloud storage services Cloud Storage offers, and what each needs to
	sign in. Shared by the server, which turns an account into an rclone
	remote, and the preferences, which show the list and ask for the fields.
*/


#include <GraphicsDefs.h>
#include <SupportDefs.h>


enum cloud_field_kind {
	kCloudFieldText,
	kCloudFieldPassword,
	kCloudFieldURL
};

struct cloud_provider_field {
	const char*			key;		// the rclone option
	const char*			label;		// B_TRANSLATE_MARKed, context "Providers"
	cloud_field_kind	kind;
	bool				required;
	const char*			hint;		// tool tip; B_TRANSLATE_MARKed or NULL
};

struct cloud_provider {
	const char*			id;
	const char*			backend;	// the rclone backend
	const char*			name;		// a brand name: not translated
	rgb_color			color;		// of its badge in lists
	bool				browser;	// signs in on a web page (OAuth)
	const char*			description;	// B_TRANSLATE_MARKed
	const cloud_provider_field* fields;	// ends with a NULL key; may be NULL
	const char* const*	options;	// key, value, ..., NULL: fixed rclone options
	const char*			help_url;	// more about its fields, or NULL
};


int32					CountCloudProviders();
const cloud_provider*	CloudProviderAt(int32 index);
const cloud_provider*	FindCloudProvider(const char* id);


#endif	// CLOUD_STORAGE_PROVIDERS_H
