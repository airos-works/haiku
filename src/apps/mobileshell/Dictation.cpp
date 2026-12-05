/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */

#include "Dictation.h"

#include <MediaRoster.h>
#include <Path.h>


Dictation::Dictation(BMessenger target, int64 session, const BString& language)
	:
	BLooper("keyboard dictation"),
	fTarget(target),
	fSession(session),
	fLanguage(language),
	fRecorder("Keyboard microphone", B_MEDIA_RAW_AUDIO)
{
}


Dictation::~Dictation()
{
	_StopMicrophone();
	fSpeech.Cancel();
}


void
Dictation::_StopMicrophone()
{
	if (fRecorder.IsRunning())
		fRecorder.Stop();
	if (fRecorder.IsConnected())
		fRecorder.Disconnect();
	if (fMic.node >= 0) {
		BMediaRoster::CurrentRoster()->ReleaseNode(fMic);
		fMic = media_node::null;
	}
}


void
Dictation::_Record(void* cookie, bigtime_t, void* data, size_t size, const media_format&)
{
	((Dictation*)cookie)->fSpeech.Feed(data, size);
}


status_t
Dictation::_Start()
{
	BPath path;
	status_t status = BSpeechRecognizer::FindModel(fLanguage == "en" ? NULL
		: "whisper-tiny", &path);
	if (status != B_OK)
		status = BSpeechRecognizer::FindModel(NULL, &path);
	if (status != B_OK) {
		_Tell("Install a speech model to dictate", true);
		return status;
	}
	status = fSpeech.SetTo(path.Path());
	if (status != B_OK)
		return status;
	status = fSpeech.SetLanguage(fLanguage.String());
	if (status != B_OK) {
		_Tell("This speech model does not support the keyboard language", true);
		return status;
	}
	BMediaRoster* roster = BMediaRoster::Roster(&status);
	if (roster == NULL)
		return status;
	status = roster->GetAudioInput(&fMic);
	if (status != B_OK)
		return status;
	media_output output;
	int32 count = 0;
	status = roster->GetFreeOutputsFor(fMic, &output, 1, &count, B_MEDIA_RAW_AUDIO);
	if (status != B_OK || count == 0)
		return status != B_OK ? status : B_BUSY;
	fRecorder.SetHooks(_Record, NULL, this);
	status = fRecorder.Connect(fMic, &output, &output.format);
	if (status == B_OK) {
		fSpeech.SetTarget(BMessenger(this));
		status = fSpeech.Start(&fRecorder.Format().u.raw_audio);
	}
	if (status == B_OK)
		status = fRecorder.Start();
	return status;
}


void
Dictation::_Tell(const char* status, bool done, const char* text)
{
	BMessage reply('kVoc');
	reply.AddInt64("session", fSession);
	reply.AddString("status", status);
	reply.AddBool("done", done);
	if (text != NULL)
		reply.AddString("text", text);
	fTarget.SendMessage(&reply);
}


void
Dictation::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case 'open':
		{
			status_t status = _Start();
			if (status != B_OK) {
				_Tell(strerror(status), true);
				PostMessage(B_QUIT_REQUESTED);
			} else
				_Tell("Listening… Tap Stop when finished");
			break;
		}
		case 'stop':
			_StopMicrophone();
			if (fSpeech.Finish() != B_OK) {
				_Tell("Recording ended", true);
				PostMessage(B_QUIT_REQUESTED);
			} else
				_Tell("Transcribing…");
			break;
		case B_SPEECH_RESULT:
			if (message->GetBool("speech:final", false))
				_Tell("Transcribing…", false, message->GetString("speech:text", ""));
			break;
		case B_SPEECH_FINISHED:
			_Tell(message->GetInt32("speech:status", B_OK) == B_OK ? ""
				: strerror(message->GetInt32("speech:status", B_ERROR)), true);
			PostMessage(B_QUIT_REQUESTED);
			break;
		default:
			BLooper::MessageReceived(message);
	}
}
