/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef DESKTOP_TRANSITION_H
#define DESKTOP_TRANSITION_H

#include <OS.h>
#include <Region.h>

class Desktop;
class MallocBuffer;
class RenderingBuffer;
class VulkanCompositor;
class Window;


// One short-lived transition per desktop. The compositor lock serializes
// frames. Only a server token and owned pixels can survive a window unlock.
class DesktopTransition {
public:
								~DesktopTransition();
			bool				Active() const { return fKind != kNone; }
			void				Cancel();
			RenderingBuffer*	StartWorkspace(Desktop* desktop, int32 destination);
			void				StartWindow(Desktop* desktop, Window* window,
									bool restoring);
			Window*				Prepare(Desktop* desktop, RenderingBuffer* target,
									BRegion& damage);
			BPoint				Offset() const { return fOffset; }
			BRect				Frame() const { return fFrame; }
			uint64				SourcePixels(Window* restored) const;
			bool				Draw(RenderingBuffer* target, Window* restored,
									VulkanCompositor* gpu, uint32& commands) const;

	static	bool				DrawWindow(RenderingBuffer* target, Window* window,
									BRect source, BRect destination, uint8 alpha,
									VulkanCompositor* gpu, uint32& commands);

private:
			enum Kind { kNone, kWorkspace, kMinimize, kRestore };
			bool				_Allocate(BRect frame);
			bool				_Slide(RenderingBuffer* target, VulkanCompositor* gpu,
									uint32& commands) const;

			Kind				fKind = kNone;
			int32				fWorkspace = -1;
			int32				fToken = -1;
			BRect				fBounds;
			bigtime_t			fStart = 0;
			uint64				fRevision = 0;
			MallocBuffer*		fSnapshot = NULL;
			BRegion				fRegion;
			BRect				fSource;
			BRect				fFrame;
			BPoint				fAnchor;
			BPoint				fOffset;
			BPoint				fTravel;
			uint8				fAlpha = 255;
};

#endif
