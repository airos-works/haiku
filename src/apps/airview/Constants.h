/*
 * Copyright 2026, air/OS. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef CONSTANTS_H
#define CONSTANTS_H


#include <SupportDefs.h>


extern const char* kApplicationSignature;


enum {
	// file
	kMsgOpen					= 'open',
	kMsgOpenWith				= 'opwt',
	kMsgSave					= 'save',
	kMsgSaveAs					= 'svas',
	kMsgSavePanel				= 'svpn',
	kMsgMoveToTrash				= 'mvtr',
	kMsgUseAsBackground			= 'usbg',
	kMsgShowInTracker			= 'gtin',
	kMsgSetRating				= 'srat',
	kMsgPageSetup				= 'pgsu',
	kMsgPreparePrint			= 'prpr',
	kMsgPrint					= 'prnt',

	// edit
	kMsgSelectionTool			= 'slct',
	kMsgClearSelection			= 'clsl',
	kMsgDragSelection			= 'drsl',
	kMsgDeleteAnnotation		= 'dlan',

	// view
	kMsgZoomIn					= 'zmin',
	kMsgZoomOut					= 'zmot',
	kMsgZoomToFit				= 'zmft',
	kMsgActualSize				= 'zmac',
	kMsgSetZoom					= 'zmst',
	kMsgEnlargeToFit			= 'enft',
	kMsgSmoothScaling			= 'smsc',
	kMsgTranslucent				= 'trlc',
	kMsgFullScreen				= 'flsc',
	kMsgLeaveFullScreen			= 'xfsc',
	kMsgShowCaption				= 'shcp',
	kMsgShowToolBar				= 'shtb',
	kMsgSlideShow				= 'slsh',
	kMsgSlideShowDelay			= 'ssdl',
	kMsgSlideShowNext			= 'ssnx',

	// go
	kMsgPreviousFile			= 'prvf',
	kMsgNextFile				= 'nxtf',
	kMsgFirstPage				= 'fstp',
	kMsgLastPage				= 'lstp',
	kMsgPreviousPage			= 'prvp',
	kMsgNextPage				= 'nxtp',
	kMsgGoToPage				= 'gopg',

	// image
	kMsgRotateLeft				= 'rotl',
	kMsgRotateRight				= 'rotr',
	kMsgRotateAround			= 'rot2',
	kMsgFlipHorizontal			= 'flph',
	kMsgFlipVertical			= 'flpv',
	kMsgResize					= 'rsiz',
	kMsgApplyResize				= 'aprs',
	kMsgCropToSelection			= 'crsl',
	kMsgAutoEnhance				= 'enhc',
	kMsgResetAdjustments		= 'rsad',
	kMsgAdjustmentsChanged		= 'adch',
	kMsgAdjustmentsDone			= 'addn',

	// panels
	kMsgShowMarkup				= 'pmrk',
	kMsgShowAdjust				= 'padj',
	kMsgShowEffects				= 'peff',
	kMsgShowCrop				= 'pcrp',
	kMsgShowInfo				= 'pinf',
	kMsgClosePanel				= 'pcls',

	kMsgChooseEffect			= 'efch',
	kMsgEffectChanged			= 'efvl',
	kMsgApplyEffect				= 'efap',
	kMsgCancelEffect			= 'efcn',
	kMsgSetCropAspect			= 'crar',
	kMsgApplyCrop				= 'crap',
	kMsgCancelCrop				= 'crcn',

	// markup
	kMsgSetTool					= 'sttl',
	kMsgSetColor				= 'stcl',
	kMsgSetStrokeWidth			= 'stsw',
	kMsgSetFontSize				= 'stfs',
	kMsgSetFilled				= 'stfl',

	kMsgChooseColor				= 'cocl',
	kMsgChooseStrokeWidth		= 'cosw',
	kMsgChooseFontSize			= 'cofs',
	kMsgToolBase				= 'tl00',
		// plus a canvas_tool

	// from the canvas and the workers
	kMsgViewChanged				= 'vwch',
	kMsgToolChanged				= 'tlch',
	kMsgSelectionChanged		= 'slch',
	kMsgDocumentChanged			= 'dcch',
	kMsgShowToolBarIfHidden		= 'stbh',
	kMsgImageLoaded				= 'imld',
	kMsgLoadProgress			= 'impr',
	kMsgJobDone					= 'jbdn',
	kMsgPromptReply				= 'prrp',
	kMsgShowWindow				= 'shwn',
	kMsgIdle					= 'idle',
	kMsgWindowClosed			= 'wncl'
};


#endif	// CONSTANTS_H
