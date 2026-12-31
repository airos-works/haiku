/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef WINDOW_OVERVIEW_H
#define WINDOW_OVERVIEW_H

#include <vector>

#include <OS.h>
#include <Rect.h>
#include <String.h>


class BitmapDrawingEngine;
class BMessage;
class BRegion;
class Desktop;
class GLESCompositor;
class RenderingBuffer;
class VulkanCompositor;
class Window;


// Input holds the desktop write lock. Rendering holds the read lock and
// compositor lock. Only server tokens, never Window pointers, survive a frame.
class WindowOverview {
public:
								~WindowOverview();
			bool				Active() const { return atomic_get(&fActive) != 0; }
			void				Close();
			void				DisplaysChanged();
			void				Cancel() { atomic_set(&fCancelled, 1); }
			bool				Key(Desktop* desktop, BMessage* message,
									int32 key, int32 modifiers, bool toggle);
			void				Mouse(Desktop* desktop, BMessage* message,
									BPoint where);
			bool				Prepare(Desktop* desktop, RenderingBuffer* target,
									std::vector<Window*>& windows, BRegion& damage,
									bool force);
			bool				Draw(RenderingBuffer* target,
									const std::vector<Window*>& windows,
									const BRegion& damage, VulkanCompositor* gpu,
									uint32& commands, GLESCompositor* gl = NULL);
			bool				Animating() const { return fClosing || fProgress < 1; }

private:
			struct Item {
				int32			token;
				uint64			revision;
				uint64			effects;
				bool			changed;
				BString			title;
				BRect			source;
				BRect			card;
				BRect			preview;
			};

			struct Space {
				BRect			frame;
				int32			index;
			};

			bool				_Layout(Desktop* desktop, const std::vector<Window*>& windows);
			bool				_LayoutDisplay(Desktop* desktop, BRect display,
									const std::vector<Item*>& items);
			int32				_Neighbor(int32 index, int32 character) const;
			void				_Redraw(Desktop* desktop);
			void				_Activate(Desktop* desktop, int32 token);
			void				_SwitchWorkspace(Desktop* desktop, int32 space);
			void				_MoveToWorkspace(Desktop* desktop, int32 token,
									int32 space);

	mutable	int32				fActive = 0;
			int32				fCancelled = 0;
			int32				fWorkspace = -1;
			team_id				fTeam = -1;
			int32				fSelection = -1;
			int32				fPressed = -1;
			int32				fPressedSpace = -1;
			int32				fHoverSpace = -1;
			int32				fColumns = 1;
			BPoint				fDown;
			BPoint				fDragPoint;
			BRect				fDragFrame;
			bool				fDragging = false;
			bool				fDirty = true;
			float				fScale = 1;
			int32				fWidth = 0;
			int32				fHeight = 0;
			bigtime_t			fStart = 0;
			float				fProgress = 0;
			bool				fClosing = false;
			float				fReturnFrom = 0;
			uint32				fDesktopColor = 0;
			uint64				fRevision = 0;
			BitmapDrawingEngine* fBackdrop = NULL;
			std::vector<Item>	fItems;
			std::vector<Space>	fSpaces;
			int32				fSpaceCount = 0;
			bool				fMultipleDisplays = false;
};

#endif
