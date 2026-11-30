/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include <Application.h>
#include <Catalog.h>

#include <CloudStorage.h>

#include "CloudStorageWindow.h"


class CloudStorageApplication : public BApplication {
public:
	CloudStorageApplication()
		:
		BApplication(kCloudStoragePreferencesSignature),
		fWindow(NULL)
	{
	}

	virtual void ReadyToRun()
	{
		fWindow = new CloudStorageWindow;
		fWindow->Show();
	}

	// started again, as from a notification: the window comes to the front
	virtual void RefsReceived(BMessage*)
	{
		_Activate();
	}

	virtual void ArgvReceived(int32, char**)
	{
		_Activate();
	}

	virtual void AppActivated(bool active)
	{
	}

private:
	void _Activate()
	{
		if (fWindow != NULL && fWindow->Lock()) {
			if (fWindow->IsMinimized())
				fWindow->Minimize(false);
			fWindow->Activate();
			fWindow->Unlock();
		}
	}

	CloudStorageWindow*	fWindow;
};


int
main()
{
	CloudStorageApplication app;
	app.Run();
	return 0;
}
