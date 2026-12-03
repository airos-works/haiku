/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


/*!	fingerprint: the fingerprint reader from the command line, through
	fingerprint_server (docs/airos/FINGERPRINT.md).
*/


#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <Fingerprint.h>
#include <Looper.h>
#include <Message.h>
#include <Messenger.h>
#include <OS.h>
#include <String.h>


static const char* kFingerNames[] = {
	"unknown",
	"left-thumb", "left-index", "left-middle", "left-ring", "left-little",
	"right-thumb", "right-index", "right-middle", "right-ring",
	"right-little"
};


static const char*
finger_name(int32 finger)
{
	if (finger < 0 || finger > B_FINGER_RIGHT_LITTLE)
		return "unknown";
	return kFingerNames[finger];
}


static int32
parse_finger(const char* text)
{
	for (int32 i = 1; i <= B_FINGER_RIGHT_LITTLE; i++) {
		if (strcmp(text, kFingerNames[i]) == 0)
			return i;
	}
	char* end;
	long number = strtol(text, &end, 10);
	if (*end == '\0' && number >= 1 && number <= B_FINGER_RIGHT_LITTLE)
		return number;
	return -1;
}


static const char*
result_string(status_t status)
{
	switch (status) {
		case B_OK:
			return "OK";
		case B_FINGERPRINT_NO_READER:
			return "there is no fingerprint reader";
		case B_FINGERPRINT_NO_PRINTS:
			return "no fingerprint is enrolled";
		case B_FINGERPRINT_NO_MATCH:
			return "the finger was not recognized";
		case B_FINGERPRINT_READER_FULL:
			return "the reader has no room for another fingerprint";
		case B_FINGERPRINT_ALREADY_ENROLLED:
			return "that finger is enrolled already";
		case B_FINGERPRINT_READER_ERROR:
			return "the reader failed";
		case B_CANCELED:
			return "cancelled";
		case B_TIMED_OUT:
			return "timed out";
		default:
			return strerror(status);
	}
}


class EventLooper : public BLooper {
public:
	EventLooper()
		:
		BLooper("fingerprint events"),
		fDone(create_sem(0, "fingerprint done")),
		fStatus(B_ERROR)
	{
	}

	~EventLooper()
	{
		delete_sem(fDone);
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what != B_FINGERPRINT_EVENT) {
			BLooper::MessageReceived(message);
			return;
		}

		switch (message->GetInt32("event", 0)) {
			case B_FINGERPRINT_PLACE_FINGER:
				printf("Touch the fingerprint reader.\n");
				break;
			case B_FINGERPRINT_FINGER_DOWN:
				if (getenv("FINGERPRINT_VERBOSE") != NULL)
					printf("(finger down)\n");
				break;
			case B_FINGERPRINT_FINGER_UP:
				if (getenv("FINGERPRINT_VERBOSE") != NULL)
					printf("(finger up)\n");
				break;
			case B_FINGERPRINT_CAPTURED:
				if (getenv("FINGERPRINT_VERBOSE") != NULL)
					printf("(scanned)\n");
				break;
			case B_FINGERPRINT_ENROLL_PROGRESS:
			{
				int32 stage = message->GetInt32("stage", 0);
				int32 stages = message->GetInt32("stages", 0);
				if (stage < stages) {
					printf("Scan %d of %d done. Lift the finger and touch "
						"again.\n", (int)stage, (int)stages);
				} else
					printf("Scan %d of %d done.\n", (int)stage, (int)stages);
				break;
			}
			case B_FINGERPRINT_RETRY:
				switch (message->GetInt32("retry", 0)) {
					case B_FINGERPRINT_RETRY_SAME_PLACE:
						printf("That scan added nothing: move the finger a "
							"little and touch again.\n");
						break;
					case B_FINGERPRINT_RETRY_REMOVE_FINGER:
						printf("Lift the finger off the reader, then touch "
							"it again.\n");
						break;
					default:
						printf("That scan could not be used. Touch "
							"again.\n");
						break;
				}
				break;
			case B_FINGERPRINT_NOT_RECOGNIZED:
				printf("Not recognized (%d attempts left).\n",
					(int)message->GetInt32("attempts_left", 0));
				break;
			case B_FINGERPRINT_DONE:
				fStatus = message->GetInt32("status", B_ERROR);
				fFinger = message->GetInt32("finger", 0);
				fName = message->GetString("name", "");
				fID = message->GetString("id", "");
				release_sem(fDone);
				break;
		}
		fflush(stdout);
	}

	status_t Wait()
	{
		while (acquire_sem(fDone) == B_INTERRUPTED)
			;
		return fStatus;
	}

	sem_id		fDone;
	status_t	fStatus;
	int32		fFinger;
	BString		fName;
	BString		fID;
};


static EventLooper* sLooper;
static int32 sRequest = -1;


static status_t
send_request(BMessage& request, BMessage& reply,
	bigtime_t timeout = 10000000)
{
	BMessenger server(B_FINGERPRINT_SERVER_SIGNATURE);
	if (!server.IsValid())
		return B_FINGERPRINT_NO_READER;
	status_t status = server.SendMessage(&request, &reply, 10000000,
		timeout);
	if (status != B_OK)
		return status;
	return reply.GetInt32("status", B_ERROR);
}


static void
cancel_on_signal(int)
{
	if (sRequest < 0)
		exit(1);
	BMessage cancel(B_FINGERPRINT_CANCEL);
	cancel.AddInt32("request", sRequest);
	BMessenger(B_FINGERPRINT_SERVER_SIGNATURE).SendMessage(&cancel);
}


static status_t
run_request(BMessage& request)
{
	sLooper = new EventLooper;
	sLooper->Run();
	request.AddMessenger("target", BMessenger(sLooper));

	BMessage reply;
	status_t status = send_request(request, reply);
	if (status != B_OK)
		return status;
	sRequest = reply.GetInt32("request", -1);
	signal(SIGINT, cancel_on_signal);
	return sLooper->Wait();
}


static int
usage(int exitCode)
{
	fprintf(exitCode == 0 ? stdout : stderr,
		"Usage: fingerprint [status]\n"
		"       fingerprint list\n"
		"       fingerprint enroll <finger> [<name>]\n"
		"       fingerprint verify [--no-prompt] [--timeout <seconds>] "
			"[<reason>]\n"
		"       fingerprint rename <finger> <name>\n"
		"       fingerprint delete <finger>\n"
		"       fingerprint erase --yes\n"
		"\n"
		"Fingers: left-thumb, left-index, left-middle, left-ring, "
			"left-little,\n"
		"right-thumb, right-index, right-middle, right-ring, right-little "
			"(or 1-10).\n"
		"\"erase\" removes every print the reader holds, also those other "
			"systems\nput there.\n");
	return exitCode;
}


int
main(int argc, char** argv)
{
	const char* command = argc > 1 ? argv[1] : "status";

	if (strcmp(command, "-h") == 0 || strcmp(command, "--help") == 0)
		return usage(0);

	if (strcmp(command, "status") == 0) {
		BMessage request(B_FINGERPRINT_GET_STATUS);
		BMessage reply;
		status_t status = send_request(request, reply);
		if (status != B_OK) {
			fprintf(stderr, "fingerprint: %s\n", result_string(status));
			return 1;
		}
		if (!reply.GetBool("available", false)) {
			printf("There is no fingerprint reader.\n");
			return 1;
		}
		printf("Reader: %s\n", reply.GetString("reader", "?"));
		int32 enrolled = reply.GetInt32("enrolled", 0);
		printf("Enrolled: %d", (int)enrolled);
		for (int32 i = 0; i < enrolled; i++) {
			printf("%s%s", i == 0 ? " (" : ", ",
				finger_name(reply.GetInt32("finger", i, 0)));
		}
		printf("%s\n", enrolled > 0 ? ")" : "");
		return 0;
	}

	if (strcmp(command, "list") == 0) {
		BMessage request(B_FINGERPRINT_LIST_PRINTS);
		BMessage reply;
		status_t status = send_request(request, reply);
		if (status != B_OK) {
			fprintf(stderr, "fingerprint: %s\n", result_string(status));
			return 1;
		}
		BMessage print;
		for (int32 i = 0; reply.FindMessage("print", i, &print) == B_OK;
				i++) {
			time_t created = print.GetInt64("created", 0);
			char date[64];
			strftime(date, sizeof(date), "%Y-%m-%d %H:%M",
				localtime(&created));
			printf("%-13s %s  %s%s%s\n",
				finger_name(print.GetInt32("finger", 0)), date,
				print.GetString("id", ""),
				print.GetString("name", "")[0] != '\0' ? "  " : "",
				print.GetString("name", ""));
		}
		return 0;
	}

	if (strcmp(command, "enroll") == 0) {
		if (argc < 3)
			return usage(1);
		int32 finger = parse_finger(argv[2]);
		if (finger < 0) {
			fprintf(stderr, "fingerprint: unknown finger \"%s\"\n", argv[2]);
			return 1;
		}
		BMessage request(B_FINGERPRINT_ENROLL);
		request.AddInt32("finger", finger);
		if (argc > 3)
			request.AddString("name", argv[3]);
		status_t status = run_request(request);
		if (status != B_OK) {
			fprintf(stderr, "fingerprint: %s\n", result_string(status));
			return 1;
		}
		printf("Enrolled the %s finger (%s).\n", finger_name(finger),
			sLooper->fID.String());
		return 0;
	}

	if (strcmp(command, "verify") == 0) {
		BMessage request(B_FINGERPRINT_VERIFY);
		int32 flags = 0;
		for (int i = 2; i < argc; i++) {
			if (strcmp(argv[i], "--no-prompt") == 0)
				flags |= B_FINGERPRINT_NO_PROMPT;
			else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
				request.AddInt64("timeout",
					(bigtime_t)(atof(argv[++i]) * 1000000));
			} else
				request.AddString("reason", argv[i]);
		}
		request.AddInt32("flags", flags);
		status_t status = run_request(request);
		if (status != B_OK) {
			fprintf(stderr, "fingerprint: %s\n", result_string(status));
			return 1;
		}
		printf("Recognized: %s finger%s%s.\n", finger_name(sLooper->fFinger),
			sLooper->fName.IsEmpty() ? "" : ", ", sLooper->fName.String());
		return 0;
	}

	if (strcmp(command, "delete") == 0) {
		if (argc < 3)
			return usage(1);
		BMessage request(B_FINGERPRINT_DELETE_PRINT);
		int32 finger = parse_finger(argv[2]);
		if (finger > 0)
			request.AddInt32("finger", finger);
		else
			request.AddString("id", argv[2]);
		BMessage reply;
		status_t status = send_request(request, reply, 60000000);
		if (status != B_OK) {
			fprintf(stderr, "fingerprint: %s\n", result_string(status));
			return 1;
		}
		printf("Deleted.\n");
		return 0;
	}

	if (strcmp(command, "rename") == 0) {
		if (argc < 4)
			return usage(1);
		BMessage request(B_FINGERPRINT_RENAME_PRINT);
		int32 finger = parse_finger(argv[2]);
		if (finger > 0)
			request.AddInt32("finger", finger);
		else
			request.AddString("id", argv[2]);
		request.AddString("name", argv[3]);
		BMessage reply;
		status_t status = send_request(request, reply);
		if (status != B_OK) {
			fprintf(stderr, "fingerprint: %s\n", result_string(status));
			return 1;
		}
		printf("Renamed.\n");
		return 0;
	}

	if (strcmp(command, "erase") == 0) {
		if (argc < 3 || strcmp(argv[2], "--yes") != 0) {
			fprintf(stderr, "fingerprint: \"erase --yes\" removes every "
				"print from the reader\n");
			return 1;
		}
		BMessage request(B_FINGERPRINT_ERASE_READER);
		BMessage reply;
		status_t status = send_request(request, reply, 120000000);
		if (status != B_OK) {
			fprintf(stderr, "fingerprint: %s\n", result_string(status));
			return 1;
		}
		printf("The reader is empty.\n");
		return 0;
	}

	return usage(1);
}
