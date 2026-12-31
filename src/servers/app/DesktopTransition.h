/*
 * Copyright 2026, air/OS contributors. Distributed under the MIT License.
 */
#ifndef DESKTOP_TRANSITION_H
#define DESKTOP_TRANSITION_H

#include <vector>

#include <OS.h>
#include <Region.h>

#include "compositor/ColorRegion.h"

class Desktop;
class GLESCompositor;
class MallocBuffer;
class RenderingBuffer;
class VulkanCompositor;
class VulkanSourcePlan;
class Window;


// The compositor lock serializes frames. Only tokens, timing and owned
// pixels survive a window unlock. Live restore layers belong to one frame.
class DesktopTransition {
public:
			struct ScaledLayer {
				Window*			window;
				BRect			source;
				BRect			frame;
				uint8			alpha;
			};
			typedef std::vector<ScaledLayer> ScaledLayers;

								~DesktopTransition();
			bool				Active() const { return fKind != kNone; }
			void				Cancel();
			void				Trim();
			RenderingBuffer*	StartWorkspace(Desktop* desktop, int32 destination,
									bool reuse);
			void				StartWindow(Desktop* desktop, Window* window,
									bool restoring, bool lifecycle, bool reuse);
			void				Prepare(Desktop* desktop, RenderingBuffer* target,
									BRegion& damage, ScaledLayers& scaled);
			bool				IsRestoring(Window* window) const;
			BPoint				Offset() const { return fOffset; }
			BRect				Frame() const { return fFrame; }
			uint64				SourcePixels(const ScaledLayers& scaled,
									VulkanSourcePlan* plan = NULL) const;
			void				ExcludeCovered(BRegion& remaining,
									const ScaledLayers& scaled) const;
			bool				Sliding() const { return fKind == kWorkspace; }
			bool				ScalingSnapshot() const
									{ return fKind == kMinimize || fKind == kClose; }
			bool				WaitingForWorkspace(Desktop* desktop);
			bool				PreloadSlide(GLESCompositor& gpu, uint32 generation,
									bigtime_t until) const;
			void				RetrySlide() { fRetrySlide = true; }
			bool				DeferRestoreAtAnchor();
			bool				DrawSlide(GLESCompositor& gpu) const;
			void				DrawSlideBand(RenderingBuffer* target, BRect band) const;
			bool				Draw(RenderingBuffer* target, const ScaledLayers& scaled,
									VulkanCompositor* gpu, uint32& commands,
									const BRect* band = NULL, GLESCompositor* gl = NULL) const;

	static	bool				DrawWindow(RenderingBuffer* target, Window* window,
									BRect source, BRect destination, uint8 alpha,
									VulkanCompositor* gpu, uint32& commands,
									const BRect* band = NULL, GLESCompositor* gl = NULL);

private:
			enum Kind { kNone, kWorkspace, kMinimize, kRestore, kOpen, kClose };
			struct Restore {
				int32			token;
				bigtime_t		requested;
				bigtime_t		start;
				bigtime_t		elapsed;
			};
			bool				_PrepareRestores(Desktop* desktop, bigtime_t now,
									ScaledLayers& scaled);
			bool				_Allocate(BRect frame);
			bool				_Slide(VulkanCompositor* gpu,
									uint32& commands) const;

			Kind				fKind = kNone;
			int32				fWorkspace = -1;
			std::vector<Restore> fRestores;
			BRect				fBounds;
			bigtime_t			fStart = 0;
			bigtime_t			fElapsed = 0;
			int32				fWaitFrames = 0;
			bool				fRetrySlide = false;
			uint64				fRevision = 0;
			int64				fSnapshotTexture = -1;
			uint64				fTextureRevision = 0;
			MallocBuffer*		fSnapshot = NULL;
			MallocBuffer*		fSpare = NULL;
			bool				fReuse = false;
			BRegion				fRegion;
			std::vector<ColorRegion> fSnapshotColors;
			BRect				fSource;
			BRect				fFrame;
			BPoint				fAnchor;
			BPoint				fOffset;
			BPoint				fTravel;
			uint8				fAlpha = 255;
};

#endif
