/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


/*!	cliptool: the clipboard from a shell, for testing vm_agent.

	cliptool show			what is on it (fields, text)
	cliptool text			prints the text
	cliptool set-text <text>
	cliptool set-image <file>	as Haiku's apps copy one
	cliptool get-image <file>	writes "image/png" out
	cliptool paste <folder>	asks for promised files
*/


#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Application.h>
#include <Bitmap.h>
#include <Clipboard.h>
#include <Entry.h>
#include <File.h>
#include <Message.h>
#include <Messenger.h>
#include <String.h>
#include <TranslationUtils.h>

#include <PromisedFiles.h>


static int
usage()
{
	fprintf(stderr, "usage: cliptool show | text | set-text <text> "
		"| set-image <file> | get-image <file> | paste <folder>\n");
	return 2;
}


int
main(int argc, char** argv)
{
	if (argc < 2)
		return usage();

	// bitmaps need the app_server
	BApplication application("application/x-vnd.airOS-cliptool");

	BClipboard clipboard("system");
	if (!clipboard.Lock()) {
		fprintf(stderr, "cannot lock the clipboard\n");
		return 1;
	}
	BMessage* data = clipboard.Data();
	const char* command = argv[1];

	if (strcmp(command, "show") == 0) {
		char* name;
		type_code type;
		int32 count;
		for (int32 i = 0; data->GetInfo(B_ANY_TYPE, i, &name, &type, &count)
				== B_OK; i++) {
			const void* bytes;
			ssize_t size = 0;
			data->FindData(name, type, 0, &bytes, &size);
			printf("%s: type %.4s, %" B_PRId32 " item(s), %zd bytes\n", name,
				(char*)&type, count, size);
		}
	} else if (strcmp(command, "text") == 0) {
		const char* text;
		ssize_t size;
		if (data->FindData("text/plain", B_MIME_TYPE, (const void**)&text,
				&size) != B_OK) {
			clipboard.Unlock();
			return 1;
		}
		fwrite(text, 1, size, stdout);
	} else if (strcmp(command, "set-text") == 0 && argc == 3) {
		clipboard.Clear();
		clipboard.Data()->AddData("text/plain", B_MIME_TYPE, argv[2],
			strlen(argv[2]));
		clipboard.Commit();
	} else if (strcmp(command, "set-image") == 0 && argc == 3) {
		clipboard.Unlock();
		// (GetBitmapFile() wants a BApplication)
		BFile file(argv[2], B_READ_ONLY);
		BBitmap* bitmap = BTranslationUtils::GetBitmap(&file);
		if (bitmap == NULL) {
			fprintf(stderr, "cannot read %s\n", argv[2]);
			return 1;
		}
		BMessage archive;
		bitmap->Archive(&archive);
		delete bitmap;
		clipboard.Lock();
		clipboard.Clear();
		clipboard.Data()->AddMessage("image/bitmap", &archive);
		clipboard.Commit();
	} else if (strcmp(command, "get-image") == 0 && argc == 3) {
		const void* bytes;
		ssize_t size;
		if (data->FindData("image/png", B_MIME_TYPE, &bytes, &size) != B_OK) {
			clipboard.Unlock();
			fprintf(stderr, "no image/png\n");
			return 1;
		}
		BFile file(argv[2], B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
		file.Write(bytes, size);
		printf("%zd bytes\n", size);
	} else if (strcmp(command, "paste") == 0 && argc == 3) {
		BMessenger originator;
		int64 token = 0;
		if (data->FindMessenger(B_PROMISED_FILES_ORIGINATOR, &originator)
				!= B_OK) {
			clipboard.Unlock();
			fprintf(stderr, "no promised files\n");
			return 1;
		}
		data->FindInt64(B_PROMISED_FILES_TOKEN, &token);
		clipboard.Unlock();

		entry_ref ref;
		if (get_ref_for_path(argv[2], &ref) != B_OK)
			return 1;
		BMessage request(B_PROMISED_FILES_PASTE);
		request.AddInt64("token", token);
		request.AddRef("directory", &ref);
		return originator.SendMessage(&request) == B_OK ? 0 : 1;
	} else {
		clipboard.Unlock();
		return usage();
	}

	clipboard.Unlock();
	return 0;
}
