/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */

#include "QuickSettings.h"

#include "AudioDevices.h"

#include <MediaRoster.h>
#include <MessageQueue.h>
#include <MessageRunner.h>
#include <ParameterWeb.h>
#include <Screen.h>

#include <algorithm>
#include <math.h>
#include <string.h>


QuickSettings::QuickSettings(BMessenger target)
	:
	BLooper("drawer settings"),
	fTarget(target)
{
}


QuickSettings::~QuickSettings()
{
	delete fRefresh;
	delete fWeb;
}


void
QuickSettings::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kRefresh:
			_Refresh();
			break;

		case kOutput:
			fRevision = message->GetInt64("revision", 0);
			fOutputFailed = AudioDevices().SetOutput(message->GetInt32("node", -1),
				message->GetInt32("input", -1)) != B_OK;
			fGain = NULL;
			// SetOutput returns before the server has reconnected the mixer.
			_ScheduleRefresh(300000);
			break;

		case kBrightness:
		case kVolume:
		{
			// Skip intermediate samples if the driver falls behind the finger.
			BMessageQueue* queue = MessageQueue();
			queue->Lock();
			bool pending = queue->FindMessage(message->what) != NULL;
			queue->Unlock();
			if (pending)
				break;

			int32 value = message->GetInt32("value", -1);
			if (value < 0 || value > 100)
				break;
			fRevision = message->GetInt64("revision", 0);
			status_t status = message->what == kBrightness
				? BScreen().SetBrightness(value / 100.0f) : _SetVolume(value);

			if (status != B_OK)
				_ScheduleRefresh(100000);
			break;
		}

		default:
			BLooper::MessageReceived(message);
	}
}


void
QuickSettings::_ConnectMixer()
{
	delete fWeb;
	fWeb = NULL;
	fGain = NULL;
	fMute = NULL;

	BMediaRoster* roster = BMediaRoster::Roster();
	media_node mixer;
	if (roster == NULL || roster->GetAudioMixer(&mixer) != B_OK)
		return;
	status_t status = roster->GetParameterWebFor(mixer, &fWeb);
	roster->ReleaseNode(mixer);
	if (status != B_OK)
		return;

	// As in setvolume, the master's mute precedes the master gain.
	for (int32 i = 0; i < fWeb->CountParameters(); i++) {
		BParameter* parameter = fWeb->ParameterAt(i);
		if (strcmp(parameter->Kind(), B_MUTE) == 0)
			fMute = parameter;
		if (strcmp(parameter->Kind(), B_MASTER_GAIN) == 0) {
			fGain = dynamic_cast<BContinuousParameter*>(parameter);
			break;
		}
	}
}


int32
QuickSettings::_Volume() const
{
	if (fGain == NULL || fGain->MaxValue() <= fGain->MinValue())
		return -1;

	bigtime_t when;
	int32 muted = 0;
	size_t size = sizeof(muted);
	if (fMute != NULL && fMute->GetValue(&muted, &size, &when) != B_OK)
		return -1;
	if (muted)
		return 0;

	float gain;
	size = sizeof(gain);
	if (fGain->GetValue(&gain, &size, &when) != B_OK)
		return -1;
	float level = (gain - fGain->MinValue())
		/ (fGain->MaxValue() - fGain->MinValue());
	return lroundf(100 * std::clamp(level, 0.0f, 1.0f));
}


status_t
QuickSettings::_SetVolume(int32 percent)
{
	if (fGain == NULL)
		return B_NO_INIT;

	float gain = fGain->MinValue()
		+ (fGain->MaxValue() - fGain->MinValue()) * percent / 100.0f;
	status_t status = fGain->SetValue(&gain, sizeof(gain), system_time());
	if (status == B_OK && fMute != NULL) {
		int32 muted = percent == 0;
		status = fMute->SetValue(&muted, sizeof(muted), system_time());
	}
	return status;
}


void
QuickSettings::_ScheduleRefresh(bigtime_t delay)
{
	delete fRefresh;
	fRefresh = new BMessageRunner(BMessenger(this), BMessage(kRefresh), delay, 1);
}


void
QuickSettings::_Refresh()
{
	BMessage state(kState);
	state.SetInt64("revision", fRevision);
	float brightness;
	if (BScreen().GetBrightness(&brightness) == B_OK) {
		state.SetInt32("brightness",
			lroundf(100 * std::clamp(brightness, 0.0f, 1.0f)));
	}
	// Reuse the parameter web until the output changes or the mixer goes away.
	int32 volume = _Volume();
	if (volume < 0) {
		_ConnectMixer();
		volume = _Volume();
	}
	state.SetInt32("volume", volume);
	state.SetBool("failed", fOutputFailed);
	fOutputFailed = false;

	std::vector<AudioDevices::Device> outputs;
	AudioDevices().GetOutputs(outputs);
	for (const auto& output : outputs) {
		BMessage choice(kOutput);
		choice.SetInt32("node", output.node);
		choice.SetInt32("input", output.inputID);
		choice.SetString("name", output.name);
		choice.SetBool("current", output.isDefault);
		state.AddMessage("output", &choice);
	}
	fTarget.SendMessage(&state, this);

	// Follow hardware keys, automatic brightness and hotplug while open.
	_ScheduleRefresh(2000000);
}
