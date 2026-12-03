/*
 * Copyright 2026, air/OS contributors.
 * Distributed under the terms of the MIT License.
 */
#ifndef FINGERPRINT_DEVICE_H
#define FINGERPRINT_DEVICE_H


#include <String.h>
#include <SupportDefs.h>


/*!	What a reader reports while it works. The calls come from the thread
	that runs the operation.
*/
class FingerprintListener {
public:
	virtual						~FingerprintListener();

	virtual	void				FingerNeeded() = 0;
	virtual	void				FingerState(bool down) = 0;
	virtual	void				Captured() = 0;
	virtual	void				EnrollProgress(int32 stage, int32 stages) = 0;
	virtual	void				Retry(int32 reason) = 0;
	virtual	void				IdentifyResult(status_t status,
									const char* id) = 0;
		// as soon as the reader knows; Identify() may still wait for the
		// finger to be lifted before it returns
};


/*!	A fingerprint reader that matches on its own chip: prints are stored in
	the reader under an ID that the server chooses, and identifying returns
	the ID of the print that matched. Operations block, one at a time, on a
	thread of the server's; Cancel() may be called from any thread.
*/
class FingerprintDevice {
public:
								FingerprintDevice(const char* path);
	virtual						~FingerprintDevice();

			const char*			Path() const { return fPath.String(); }
			const char*			Name() const { return fName.String(); }
			const char*			Serial() const { return fSerial.String(); }

	virtual	int32				EnrollStages() const = 0;
	virtual	size_t				MaxIDLength() const = 0;

	virtual	status_t			Open() = 0;
	virtual	void				Close() = 0;
	virtual	bool				IsOpen() const = 0;

	virtual	status_t			Enroll(const char* id,
									FingerprintListener* listener) = 0;
	virtual	status_t			Identify(BString& id,
									FingerprintListener* listener) = 0;
		// B_OK and the ID that matched, B_FINGERPRINT_NO_MATCH,
		// B_FINGERPRINT_NO_PRINTS, B_BUSY (a scan to retry), B_CANCELED
	virtual	status_t			Delete(const char* id) = 0;
	virtual	status_t			EraseAll() = 0;

			void				Cancel();
			void				ClearCancel();
			bool				IsCancelled() const;

			void				SetRemoved();
			bool				IsRemoved() const;

protected:
			BString				fPath;
			BString				fName;
			BString				fSerial;

private:
			int32				fCancelled;
			int32				fRemoved;
};


#endif	// FINGERPRINT_DEVICE_H
