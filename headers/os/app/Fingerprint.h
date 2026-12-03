/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef _FINGERPRINT_H
#define _FINGERPRINT_H


/*!	air/OS: the computer's fingerprint reader, through fingerprint_server
	(docs/airos/FINGERPRINT.md).

	The server owns the reader. Applications send it the requests below with
	a BMessenger to B_FINGERPRINT_SERVER_SIGNATURE (a service the launch
	daemon starts on demand) and get every answer as a message, so nothing
	needs to be linked: an application that should also run where there is
	no such server (stock Haiku) only finds the messenger invalid.

	Every request is answered with a reply whose "status" (int32) says
	whether it was taken. Enrolling and verifying go on after that: their
	progress and their end are B_FINGERPRINT_EVENT messages sent to the
	request's "target" messenger, each with the "request" (int32) the reply
	named and an "event" (int32, fingerprint_event). The last one is always
	B_FINGERPRINT_DONE, whose "status" is the result.
*/


#include <Errors.h>


#define B_FINGERPRINT_SERVER_SIGNATURE \
	"application/x-vnd.Haiku-fingerprint_server"


// Requests
enum {
	B_FINGERPRINT_GET_STATUS		= 'fpGS',
		// reply: "available" (bool, a reader is there), "reader" (string),
		// "enrolled" (int32, prints of this reader), "finger" (int32, one
		// per enrolled print), "enroll_stages" (int32)
	B_FINGERPRINT_LIST_PRINTS		= 'fpLP',
		// reply: "print" (message, one per print of the reader): "id"
		// (string), "finger" (int32, finger_id), "name" (string),
		// "created" (int64, seconds since the epoch)
	B_FINGERPRINT_VERIFY			= 'fpVF',
		// "target" (messenger), "reason" (string, completes "<app> wants
		// to ..."), "flags" (int32, verify flags below), "timeout" (int64,
		// microseconds; default 60 s), "attempts" (int32, default 5).
		// Events: B_FINGERPRINT_PLACE_FINGER, FINGER_DOWN/UP,
		// NOT_RECOGNIZED ("attempts_left"), RETRY, then DONE: B_OK and the "finger" and
		// "name" of the print that matched, or B_FINGERPRINT_NO_MATCH (the
		// attempts are used up), B_CANCELED, B_TIMED_OUT, another error.
	B_FINGERPRINT_ENROLL			= 'fpEN',
		// "target" (messenger), "finger" (int32, finger_id), "name"
		// (string, optional). Events: PLACE_FINGER, FINGER_DOWN/UP,
		// ENROLL_PROGRESS ("stage", "stages"), RETRY, then DONE: B_OK with
		// the new print's "id", B_FINGERPRINT_READER_FULL,
		// B_FINGERPRINT_ALREADY_ENROLLED, B_CANCELED, another error.
	B_FINGERPRINT_CANCEL			= 'fpCN',
		// "request" (int32): ends that request with B_CANCELED
	B_FINGERPRINT_DELETE_PRINT		= 'fpDP',
		// "id" (string) or "finger" (int32): removes that print from the
		// reader and the list
	B_FINGERPRINT_ERASE_READER		= 'fpER',
		// removes every print the reader holds, including those other
		// systems put there
	B_FINGERPRINT_RENAME_PRINT		= 'fpRN',
		// "id" (string) or "finger" (int32), and "name" (string): the
		// print's new name (the list's only; the reader does not keep it)
	B_FINGERPRINT_START_WATCHING	= 'fpSW',
	B_FINGERPRINT_STOP_WATCHING		= 'fpXW',
		// "target" (messenger): B_FINGERPRINT_CHANGED is sent there when a
		// reader comes or goes, and when prints are added or removed
};

// Sent by the server
enum {
	B_FINGERPRINT_EVENT				= 'fpEV',
	B_FINGERPRINT_CHANGED			= 'fpCH'
};

// "event" of B_FINGERPRINT_EVENT
enum fingerprint_event {
	B_FINGERPRINT_PLACE_FINGER		= 1,
		// the reader waits for a finger
	B_FINGERPRINT_FINGER_DOWN,
	B_FINGERPRINT_FINGER_UP,
	B_FINGERPRINT_CAPTURED,
		// a scan was taken and is being looked at
	B_FINGERPRINT_ENROLL_PROGRESS,
		// "stage" of "stages" scans are done
	B_FINGERPRINT_RETRY,
		// the scan could not be used (too short, off centre, moved):
		// "retry" (int32, fingerprint_retry)
	B_FINGERPRINT_NOT_RECOGNIZED,
		// not an enrolled finger: "attempts_left" (int32)
	B_FINGERPRINT_DONE
		// "status" (int32) is the result
};

// "retry" of a B_FINGERPRINT_RETRY event
enum fingerprint_retry {
	B_FINGERPRINT_RETRY_GENERAL		= 0,
		// touch again
	B_FINGERPRINT_RETRY_SAME_PLACE,
		// enrolling: the scan added nothing; move the finger a little
	B_FINGERPRINT_RETRY_REMOVE_FINGER
		// lift the finger and touch again
};

// "flags" of B_FINGERPRINT_VERIFY
enum {
	B_FINGERPRINT_NO_PROMPT			= 0x0001
		// the application tells the user to touch the reader itself:
		// the server shows no window of its own
};

// Fingers, as fprintd and libfprint number them
enum finger_id {
	B_FINGER_UNKNOWN				= 0,
	B_FINGER_LEFT_THUMB,
	B_FINGER_LEFT_INDEX,
	B_FINGER_LEFT_MIDDLE,
	B_FINGER_LEFT_RING,
	B_FINGER_LEFT_LITTLE,
	B_FINGER_RIGHT_THUMB,
	B_FINGER_RIGHT_INDEX,
	B_FINGER_RIGHT_MIDDLE,
	B_FINGER_RIGHT_RING,
	B_FINGER_RIGHT_LITTLE
};

// Results
enum {
	B_FINGERPRINT_NO_READER			= B_ERRORS_END + 0x4600,
	B_FINGERPRINT_NO_PRINTS,
		// nothing is enrolled on the reader
	B_FINGERPRINT_NO_MATCH,
	B_FINGERPRINT_READER_FULL,
	B_FINGERPRINT_ALREADY_ENROLLED,
		// the finger has a print already
	B_FINGERPRINT_READER_ERROR
		// the reader did not do what it was asked
};


#endif	// _FINGERPRINT_H
