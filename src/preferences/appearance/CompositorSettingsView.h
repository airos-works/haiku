/*
 * Copyright 2026, Ian Dumych, idumych@gmail.com.
 * SPDX-License-Identifier: MIT
 */
#ifndef COMPOSITOR_SETTINGS_VIEW_H
#define COMPOSITOR_SETTINGS_VIEW_H


#include <View.h>


class BCheckBox;


class CompositorSettingsView : public BView {
public:
								CompositorSettingsView(const char* name);
	virtual						~CompositorSettingsView();

	virtual	void				AttachedToWindow();
	virtual	void				MessageReceived(BMessage* message);

			bool				IsDefaultable();
			void				SetDefaults();

			bool				IsRevertable();
			void				Revert();

private:
			void				_OfferRestart();
			void				_SetComposited(bool composited);
			void				_SetOption(BCheckBox* checkBox, int32 code,
									bool value);

	static	bool				_Get(int32 code, bool defaultValue,
									bool* direct = NULL, bool* gles = NULL);
	static	void				_Set(int32 code, bool value);

			void				_SetEffects(uint32 effects);
			void				_UpdateEffects();

private:
			struct Option {
				BCheckBox*		box;
				uint32			mask;
			};
			Option				fOptions[9];
			uint32				fSavedEffects;
			uint32				fEffects;
			BCheckBox*			fCompositedCheckBox;
			BCheckBox*			fShadowsCheckBox;
			BCheckBox*			fVulkanCheckBox;
			BCheckBox*			fRoundedCornersCheckBox;
			BCheckBox*			fDragTransparencyCheckBox;
			BCheckBox*			fSwitcherPreviewsCheckBox;

			bool				fSavedComposited;
			bool				fSavedShadows;
			bool				fSavedVulkan;
			bool				fSavedRoundedCorners;
			bool				fSavedDragTransparency;
			bool				fSavedSwitcherPreviews;
};


#endif // COMPOSITOR_SETTINGS_VIEW_H
