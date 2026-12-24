/*
 * Copyright 2026, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	The registrar remembers which applications it has in the MIME database, as
	every application asks for that when it starts. This checks with a file of
	its own that it still notices when something has to be done: after the type or
	a part of it was deleted, and after the application was changed or replaced.
	Then it measures the request.

	Exit status 0 when all was right, 1 otherwise. The type used is deleted at
	the end.
*/


#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <Application.h>
#include <AppFileInfo.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <Message.h>
#include <Mime.h>
#include <OS.h>
#include <Path.h>
#include <String.h>


static const char* const kSignature = "application/x-vnd.haiku-app-meta-test";
static const char* const kOtherSignature
	= "application/x-vnd.haiku-app-meta-test-2";
static const char* const kFileType = "application/x-vnd.haiku-app-meta-data";

static int32 sFailures;


static void
check(bool condition, const char* what)
{
	printf("%s: %s\n", condition ? "ok  " : "FAIL", what);
	if (!condition)
		sFailures++;
}


static status_t
write_application(const char* path, const char* signature,
	const char* supportedType)
{
	BFile file(path, B_READ_WRITE | B_CREATE_FILE);
	status_t status = file.InitCheck();
	if (status != B_OK)
		return status;
	file.Write("not really a program", 20);

	BAppFileInfo info(&file);
	info.SetInfoLocation(B_USE_ATTRIBUTES);
	status = info.SetSignature(signature);
	if (status == B_OK && supportedType != NULL) {
		BMessage types;
		types.AddString("types", supportedType);
		status = info.SetSupportedTypes(&types, false);
	}
	return status;
}


static status_t
create(const char* path)
{
	return create_app_meta_mime(path, false, true, false);
}


static bool
supports_file_type()
{
	BMessage apps;
	BMimeType(kFileType).GetSupportingApps(&apps);
	const char* signature;
	for (int32 i = 0; apps.FindString("applications", i, &signature) == B_OK;
			i++) {
		if (strcasecmp(signature, kSignature) == 0)
			return true;
	}
	return false;
}


int
main()
{
	disable_debugger(1);
	alarm(60);
	BApplication app("application/x-vnd.haiku-app-meta-mime-test");

	BPath path;
	if (find_directory(B_USER_CACHE_DIRECTORY, &path, true) != B_OK)
		return 1;
	path.Append("app_meta_mime_test_file");
	unlink(path.Path());

	BMimeType type(kSignature);
	BMimeType otherType(kOtherSignature);
	type.Delete();
	otherType.Delete();

	check(write_application(path.Path(), kSignature, NULL) == B_OK,
		"write the application");
	check(create(path.Path()) == B_OK && type.IsInstalled(),
		"the type is created");
	char name[B_MIME_TYPE_LENGTH] = "";
	type.GetShortDescription(name);
	check(strcmp(name, path.Leaf()) == 0, "it has a description");
	check(create(path.Path()) == B_OK && create(path.Path()) == B_OK
		&& type.IsInstalled(), "asking again changes nothing");

	type.Delete();
	check(!type.IsInstalled(), "the type is deleted");
	create(path.Path());
	check(type.IsInstalled(), "and created again");

	create(path.Path());
	type.SetShortDescription(NULL);
	name[0] = '\0';
	check(type.GetShortDescription(name) != B_OK || name[0] == '\0',
		"the description is deleted");
	create(path.Path());
	name[0] = '\0';
	type.GetShortDescription(name);
	check(strcmp(name, path.Leaf()) == 0, "and created again");

	create(path.Path());
	check(!supports_file_type(), "no other types are supported");
	write_application(path.Path(), kSignature, kFileType);
	create(path.Path());
	check(supports_file_type(),
		"new supported types of a changed application are noticed");

	create(path.Path());
	write_application(path.Path(), kOtherSignature, NULL);
	create(path.Path());
	check(otherType.IsInstalled(), "a changed signature is noticed");

	create(path.Path());
	unlink(path.Path());
	create(path.Path());
	otherType.Delete();
	write_application(path.Path(), kOtherSignature, NULL);
	create(path.Path());
	check(otherType.IsInstalled(), "a new file with the same name is noticed");

	bigtime_t start = system_time();
	for (int32 i = 0; i < 1000; i++)
		create(path.Path());
	printf("asking again takes %.1f us\n", (system_time() - start) / 1000.0);
	start = system_time();
	for (int32 i = 0; i < 100; i++)
		create_app_meta_mime(path.Path(), false, true, true);
	printf("doing it again (force) takes %.1f us\n",
		(system_time() - start) / 100.0);

	unlink(path.Path());
	type.Delete();
	otherType.Delete();
	BMimeType(kFileType).Delete();

	printf("%s\n", sFailures == 0 ? "PASS" : "FAIL");
	return sFailures == 0 ? 0 : 1;
}
