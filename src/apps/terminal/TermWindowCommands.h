/*
 * Copyright 2001-2025 Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef TERM_WINDOW_COMMANDS_H
#define TERM_WINDOW_COMMANDS_H


#include <SupportDefs.h>


// The window's own commands, sent by its menus and by its touch layout
// (TermWindowMobile.cpp) alike.
static const uint32 kNewTab = 'NTab';
static const uint32 kCloseView = 'ClVw';
static const uint32 kCloseOtherViews = 'CloV';
static const uint32 kIncreaseFontSize = 'InFs';
static const uint32 kDecreaseFontSize = 'DcFs';
static const uint32 kSetActiveTab = 'STab';
static const uint32 kUpdateTitles = 'UPti';
static const uint32 kEditTabTitle = 'ETti';
static const uint32 kEditWindowTitle = 'EWti';
static const uint32 kTabTitleChanged = 'TTch';
static const uint32 kWindowTitleChanged = 'WTch';
static const uint32 kUpdateSwitchTerminalsMenuItem = 'Ustm';
static const uint32 kSplitSideBySide = 'SPsb';
static const uint32 kSplitTopAndBottom = 'SPtb';
static const uint32 kClosePane = 'CPan';
static const uint32 kNextPane = 'NPan';
static const uint32 kPreviousPane = 'PPan';
static const uint32 kSelectPane = 'SPan';
static const uint32 kMaximizePane = 'MPan';
static const uint32 kEqualizePanes = 'EPan';
static const uint32 kFindNext = 'FNxt';
static const uint32 kFindPrevious = 'FPrv';
static const uint32 kFindSelection = 'FSel';
static const uint32 kAlertOnNextMark = 'AoNm';


#endif	// TERM_WINDOW_COMMANDS_H
