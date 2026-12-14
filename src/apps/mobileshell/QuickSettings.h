/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef MOBILE_QUICK_SETTINGS_H
#define MOBILE_QUICK_SETTINGS_H

#include <Looper.h>
#include <Messenger.h>


class BContinuousParameter;
class BMessageRunner;
class BParameter;
class BParameterWeb;


// The drawer never waits for a display driver or the media server. Keep the
// mixer's parameter web for the duration of the drag, not across output changes.
class QuickSettings : public BLooper {
public:
	enum {
		kRefresh = 'qsRf',
		kBrightness = 'qsBr',
		kVolume = 'qsVo',
		kOutput = 'qsOu',
		kState = 'qsSt'
	};

	explicit QuickSettings(BMessenger target);
	~QuickSettings();

	virtual void MessageReceived(BMessage* message);

private:
	void _ConnectMixer();
	int32 _Volume() const;
	status_t _SetVolume(int32 percent);
	void _Refresh();
	void _ScheduleRefresh(bigtime_t delay);

	BMessenger fTarget;
	BMessageRunner* fRefresh = NULL;
	int64 fRevision = 0;
	bool fOutputFailed = false;
	BParameterWeb* fWeb = NULL;
	BContinuousParameter* fGain = NULL;
	BParameter* fMute = NULL;
};


#endif
