/*
 * Distributed under the terms of the MIT License.
 */


// Run in the background from UserBootscript on a test image. See
// docs/airos/BOOT-MEASUREMENTS.md for the clock and the readiness criterion.
#include <Message.h>
#include <Messenger.h>
#include <OS.h>

#include <stdio.h>


static int32
window_count(const char* signature)
{
	BMessenger app(signature);
	if (!app.IsValid())
		return -1;

	BMessage request(B_COUNT_PROPERTIES);
	BMessage reply;
	request.AddSpecifier("Window");
	if (app.SendMessage(&request, &reply, 500000, 1000000) != B_OK)
		return -1;

	int32 count;
	return reply.FindInt32("result", &count) == B_OK ? count : -1;
}


int
main()
{
	const char* tracker = "application/x-vnd.Be-TRAK";
	const char* deskbar = "application/x-vnd.Be-TSKB";

	setbuf(stdout, NULL);
	bigtime_t start = system_time();
	printf("BOOT_PROBE start %" B_PRIdBIGTIME "\n", start);
	int32 trackerWindows = -1;
	int32 deskbarWindows = -1;
	while (system_time() - start < 600000000) {
		if (trackerWindows <= 0) {
			trackerWindows = window_count(tracker);
			if (trackerWindows > 0) {
				printf("BOOT_PROBE tracker %" B_PRIdBIGTIME " %" B_PRId32 "\n",
					system_time(), trackerWindows);
			}
		}
		if (deskbarWindows <= 0) {
			deskbarWindows = window_count(deskbar);
			if (deskbarWindows > 0) {
				printf("BOOT_PROBE deskbar %" B_PRIdBIGTIME " %" B_PRId32 "\n",
					system_time(), deskbarWindows);
			}
		}
		if (trackerWindows > 0 && deskbarWindows > 0) {
			printf("BOOT_PROBE ready %" B_PRIdBIGTIME "\n", system_time());
			snooze(3000000);
			trackerWindows = window_count(tracker);
			deskbarWindows = window_count(deskbar);
			if (trackerWindows > 0 && deskbarWindows > 0) {
				printf("BOOT_PROBE healthy %" B_PRIdBIGTIME "\n", system_time());
				return 0;
			}
			break;
		}
		snooze(25000);
	}
	printf("BOOT_PROBE failed %" B_PRIdBIGTIME " %" B_PRId32 " %" B_PRId32 "\n",
		system_time(), trackerWindows, deskbarWindows);
	return 1;
}
