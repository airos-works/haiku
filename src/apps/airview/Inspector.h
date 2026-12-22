/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef INSPECTOR_H
#define INSPECTOR_H


#include <vector>

#include <GroupView.h>
#include <Slider.h>
#include <String.h>

#include "Effect.h"
#include "Filters.h"


class BButton;
class BCardLayout;
class BMenuField;
class BStringView;
class BTextView;
class PercentSlider;
struct LoadedImage;


enum inspector_page {
	kPageNone = -1,
	kPageAdjust = 0,
	kPageEffects,
	kPageCrop,
	kPageInfo
};


const char* effect_name(effect_type type);


// The panel beside the image. It sends what is set in it to the window.
class Inspector : public BGroupView {
public:
								Inspector();

	virtual	void				AttachedToWindow();

			void				UpdateColors();
			void				ShowPage(inspector_page page);
			inspector_page		Page() const { return fPage; }

			void				SetAdjustments(const Adjustments& adjustments,
									bool enabled);
			Adjustments			GetAdjustments() const;

			void				SetEffect(const Effect& effect,
									bool enabled);
			double				EffectStrength() const;
			double				EffectSize() const;

			void				SetCrop(const PixelRect& area, bool enabled);
			void				SetInfo(const LoadedImage* image,
									const char* name, int32 width,
									int32 height);

private:
			BView*				_BuildAdjustPage();
			BView*				_BuildEffectsPage();
			BView*				_BuildCropPage();
			BView*				_BuildInfoPage();
			void				_SetInfoLine(int32 index, const char* text);

			inspector_page		fPage;
			BStringView*		fTitle;
			BCardLayout*		fCards;

			std::vector<PercentSlider*> fSliders;
			BButton*			fReset;

			BMenuField*			fEffectField;
			PercentSlider*		fStrength;
			PercentSlider*		fSize;
			BTextView*			fHint;
			BButton*			fApplyEffect;
			BButton*			fCancelEffect;

			BMenuField*			fAspectField;
			BStringView*		fCropSize;
			BButton*			fApplyCrop;

			std::vector<BStringView*> fInfoLabels;
			std::vector<BStringView*> fInfoValues;
};


#endif	// INSPECTOR_H
