/*
 * Copyright 2026 air/OS contributors.
 * Distributed under the terms of the MIT License.
 */


#include <map>
#include <memory>

#include <Application.h>
#include <Bitmap.h>
#include <IconUtils.h>
#include <Resources.h>

#include <CloudStorage.h>

#include "CloudStorageWindow.h"
#include "Providers.h"
#include "Utilities.h"


static std::unique_ptr<BBitmap>
load_icon(type_code type, const char* name)
{
	size_t size;
	const uint8* data = static_cast<const uint8*>(
		be_app->AppResources()->LoadResource(type, name, &size));
	if (data == NULL)
		return nullptr;

	// app_server retains the original artwork and renders larger sizes at
	// the drawing density. Start with a small, area-averaged list icon.
	auto bitmap = std::make_unique<BBitmap>(BRect(0, 0, 15, 15), B_RGBA32);
	if (BIconUtils::GetVectorIcon(data, size, bitmap.get()) != B_OK)
		return nullptr;
	return bitmap;
}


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
		for (int32 i = 0; i < CountCloudProviders(); i++) {
			const char* id = CloudProviderAt(i)->id;
			fIcons[id] = load_icon('PNG ', id);
		}
		fFallback = load_icon(B_VECTOR_ICON_TYPE, "BEOS:ICON");
		fWindow = new CloudStorageWindow;
		fWindow->Show();
	}

	const BBitmap* IconFor(const char* providerID) const
	{
		auto icon = fIcons.find(providerID);
		if (icon == fIcons.end() || icon->second == NULL)
			return fFallback.get();
		return icon->second.get();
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
	std::map<BString, std::unique_ptr<BBitmap> > fIcons;
	std::unique_ptr<BBitmap> fFallback;
};


const BBitmap*
ProviderIconFor(const char* providerID)
{
	return static_cast<CloudStorageApplication*>(be_app)->IconFor(providerID);
}


int
main()
{
	CloudStorageApplication app;
	app.Run();
	return 0;
}
