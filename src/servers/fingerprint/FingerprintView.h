/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef FINGERPRINT_VIEW_H
#define FINGERPRINT_VIEW_H


#include <View.h>


/*!	A drawn fingerprint: the reader's state in the server's prompt, and the
	progress of an enrollment in the preferences (the ridges fill in as the
	scans are taken).
*/
class FingerprintView : public BView {
public:
	enum state {
		kIdle,
		kWaiting,
		kFingerDown,
		kMatched,
		kFailed
	};

								FingerprintView(float size);

			void				SetState(state newState);
			state				State() const { return fState; }
			void				SetProgress(int32 done, int32 total);
				// total 0: no progress shown

	virtual	void				Draw(BRect updateRect);
	virtual	BSize				MinSize();
	virtual	BSize				MaxSize();
	virtual	BSize				PreferredSize();

private:
			rgb_color			_Color() const;

			float				fSize;
			state				fState;
			int32				fDone;
			int32				fTotal;
};


#endif	// FINGERPRINT_VIEW_H
