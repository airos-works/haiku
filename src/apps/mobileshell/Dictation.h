/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef MOBILE_SHELL_DICTATION_H
#define MOBILE_SHELL_DICTATION_H

#include <Looper.h>
#include <MediaRecorder.h>
#include <Messenger.h>
#include <NeuralKit.h>
#include <String.h>


// One recording per looper. Loading a speech model and negotiating a
// microphone connection can both take time. The keyboard can discard this
// session immediately when the focused text field changes.
class Dictation : public BLooper {
public:
	Dictation(BMessenger target, int64 session, const BString& language);
	~Dictation();

	void MessageReceived(BMessage* message);

private:
	status_t _Start();
	void _StopMicrophone();
	void _Tell(const char* status, bool done = false, const char* text = NULL);
	static void _Record(void* cookie, bigtime_t when, void* data, size_t size,
		const media_format& format);

	BMessenger fTarget;
	int64 fSession;
	BString fLanguage;
	BSpeechRecognizer fSpeech;
	BMediaRecorder fRecorder;
	media_node fMic = media_node::null;
};

#endif
