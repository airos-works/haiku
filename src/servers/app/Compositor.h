/*
 * Copyright 2026, Ian Dumych, idumych@gmail.com.
 * SPDX-License-Identifier: MIT
 */
#ifndef COMPOSITOR_H
#define COMPOSITOR_H


#include <atomic>
#include <vector>

#include <CompositorStats.h>
#include <GraphicsDefs.h>
#include <Locker.h>
#include <OS.h>
#include <Rect.h>
#include <Region.h>

#include "compositor/ColorTransform.h"
#include "DesktopTransition.h"
#include "WindowOverview.h"


class Desktop;
class DirectScan;
class RenderingBuffer;
class GLESCompositor;
class VulkanCompositor;
class WindowBuffer;
class ServerBitmap;
class Window;


/*!	Builds the screen from the windows' off-screen buffers.

	Windows draw into a WindowBuffer. Whatever they have drawn, and whatever
	changes on the desktop, is passed here as damage: the compositor draws these
	parts of the screen again from the buffers, and no application is involved.

	It does so on a thread of its own, at most once for every refresh of the
	screen, with presentation timed by the desktop HWInterface. So
	what is drawn many times per frame only reaches the screen once. Where
	much of the screen changes, it is cut into bands, which are drawn by one
	thread for each processor.
*/
class Compositor {
public:
								Compositor(Desktop* desktop, bool useGPU);
								~Compositor();

			status_t			InitCheck() const;
			bool				HasGPU(bool* direct = NULL, bool* gles = NULL,
									CompositorStats* stats = NULL,
									CompositorEffectStats* effects = NULL);
			void				RequestCacheTrim();
			bool				CopyBitmap(WindowBuffer& window, const ServerBitmap& bitmap,
									BPoint source, BRect destination);
			WindowOverview&		Overview() { return fOverview; }

			// Notes what has to be drawn again. This can be called from
			// anywhere, and doesn't wait for anything.
			void				Composite(const BRegion& damage, area_id paintSource = -1);

			// Draws what is due right now, for reading back what is on the
			// screen. No window lock may be held.
			void				Flush();

			// An application has taken over the screen, and this returns when
			// nothing will touch it anymore. What happens from now on is drawn
			// when it gives the screen back with ScreenReleased().
			void				ScreenTaken();
			void				ScreenReleased();
			void				DisplaysChanged();

			// To be called with the window lock held for writing, when the
			// clipping of the windows has been rebuilt: finds out what has
			// changed since the last time, and composites these parts.
			void				SceneChanged();

			// These requests hold the desktop write lock.
			struct SwitcherSlot {
				int32			token = -1;
				BRect			box;
				BRect			source;
				uint64			revision = 0;
				uint64			effects = 0;
				bool			visible = false;
				bool			selected = false;
				bigtime_t		start = 0;
			};
			void				EffectsChanged();
			bool				DesktopShown() const { return fDesktopShown; }
			bool				ToggleDesktop();
			void				EndDesktop();
	static	bool				Revealed(Window* window);
			void				SetSnapPreview(BRect frame);
			void				SetSwitcher(Window* panel, const SwitcherSlot* slots,
									int32 count);
			void				SwitchWorkspace(int32 destination);
			void				AnimateWindow(Window* window, bool restoring,
									bool lifecycle = false);
			void				FocusChanged(Window* window);

private:
			struct BandTarget {
				uint8*			bits;
				uint32			pitch;
				int32			x;
				int32			y;

				uint8* PixelAt(int32 left, int32 top) const
				{
					return bits + (top + y) * pitch + (left + x) * 4;
				}
			};
			struct SceneEntry {
				const Window*	window;
				BRect			frame;
				std::vector<BRect> shadowRects;
				area_id			key = -1;
				BPoint			origin;
				BRect			interior;
			};
			struct Glass {
				Window*			window;
				BRect			frame;
				bool			active;
			};
			struct SurfaceParts {
				BRegion			opaque;
				BRegion			clear;
				BRegion			edge;
				ColorTransform	color = {};
			};
			struct Layer : SurfaceParts {
				uint64			sourceKey;
				uint32			sharedSlot;
				bool			padded;
				BRect			blur;
				Window*			window;
				BRegion			region;
				BRegion			shadow;
				uint8			alpha;
				uint8			shadowAlpha;
				std::vector<SurfaceParts> filtered;

				const SurfaceParts& Part(size_t i) const
				{
					if (i == 0)
						return *this;
					return filtered[i - 1];
				}
			};

	static	status_t			_ThreadEntry(void* data);
			void				_Run();
			void				_InstallGPU(VulkanCompositor* gpu);
			void				_FallbackToCPU();
			void				_RetireGPU(VulkanCompositor* gpu);
	static	status_t			_RecoveryEntry(void* data);
			void				_RecoverGPU();
			void				_WaitForFrame(sem_id retrace);
			bool				_CompositeDamage(bigtime_t* pollInterval = NULL,
									bool* pace = NULL, sem_id* retrace = NULL,
									bool* retry = NULL, int retries = 0);
			void				_PresentPending();
			void				_DiscardPending();
			void				_Composite(const BRegion& damage, bool useGPU = true,
									bool* retry = NULL);


			bool				_TrimDirectDamage(Window* window, int32 workspace,
									BRegion& pixels);
			void				_RunDirectScan(DirectScan& scan);
	static	status_t			_HelperEntry(void* data);
			void				_Help();
			void				_PrepareDesktop(BRegion& damage, BRect bounds,
									DesktopTransition::ScaledLayers& layers);
			void				_RedrawScreen();
			bool				_DrawSnapPreview(RenderingBuffer* target,
									VulkanCompositor* gpu);
			Window*				_PrepareSwitcher(RenderingBuffer* target, BRegion& damage,
									DesktopTransition::ScaledLayers& layers, bool force,
									BRect& backdrop);
			void				_PrepareGlass(BRegion& damage, BRect bounds,
									std::vector<Glass>& glass);
			void				_DrawGlassBands(const BRegion& damage, BRegion& background,
									const DesktopTransition::ScaledLayers& scaled);
			void				_FilterLayer(Layer& layer, bigtime_t now);
			void				_BuildLayers(RenderingBuffer* target, BRegion& remaining,
									const std::vector<Glass>* glass = NULL);
			bool				_DrawGLES(const BRegion& damage,
									const DesktopTransition::ScaledLayers& scaled,
									const std::vector<Window*>* overview = NULL);
			bool				_FinishGLES(const BRegion& damage, uint32 generation,
									bool buffered);
			bool				_DrawVulkan(const BRegion& damage,
									const DesktopTransition::ScaledLayers& scaled);
			bool				_FinishVulkan(const BRegion& damage, uint32 commands);
			void				_RecordFrame(bigtime_t start, bool gpu);
			void				_DrawBands(const BRegion& damage);
			void				_DrawNextBands(
									std::vector<uint8>& shadowColumns);
			void				_DrawBand(const BRect& band,
									std::vector<uint8>& shadowColumns);

			void				_Fill(const BandTarget& target,
									const BRegion& region, const rgb_color& color);
			void				_Copy(const BandTarget& target, Window* window,
									const BRegion& region);
			void				_Blend(const BandTarget& target, Window* window,
									const BRegion& region, uint8 alpha);
			void				_BlendPixels(const BandTarget& target,
									Window* window, const BRegion& region,
									uint8 alpha);
			void				_Filter(const BandTarget& target, Window* window,
									const BRegion& region, uint8 alpha, bool perPixel,
									const ColorTransform& color);
			void				_BlendEdges(const BandTarget& target,
									Window* window, const BRegion& region,
									uint8 alpha, const ColorTransform& color);
			void				_DrawShadow(const BandTarget& target,
									Window* window, const BRegion& region,
									uint8 strength, std::vector<uint8>& columns);

private:
			Desktop*			fDesktop;
			WindowOverview		fOverview;
			int32				fSwitcherToken = -1;
			bool				fDesktopShown = false;
			int32				fDesktopFocus = -1;
			bigtime_t			fFocusStart = 0;
			int32				fFocusToken = -1;
			uint8				fFocusShadow = 255;
			bigtime_t			fDesktopStart = 0;
			float				fDesktopFrom = 0;
			float				fDesktopProgress = 0;
			BRect				fSnapPreview;
			BRect				fSwitcherFrame;
			BRect				fBlurredPanel;
			BRect				fBlurredBounds;
			std::vector<SwitcherSlot> fSwitcherSlots;
			DesktopTransition	fTransition;
			BLocker				fLock;
			CompositorStats		fStats;
			CompositorEffectStats fEffects;
			CompositorStats::Reason fReason = CompositorStats::kUnavailable;
			bool				fLowerHalf = false;

			BLocker				fDamageLock;
			BRegion				fDamage;
			area_id				fPaintSource = -1;
			bool				fWakePending;
			sem_id				fWakeSem;
			thread_id			fThread;
			std::atomic<bool>	fQuit;
			bigtime_t			fNextFrame;
			std::atomic<bigtime_t> fTrimAt{B_INFINITE_TIMEOUT};
			std::atomic<bigtime_t> fSnapshotTrimAt{B_INFINITE_TIMEOUT};
			const bool			fUseGPU;
			VulkanCompositor*	fGPU;
			VulkanCompositor*	fRetiredGPU = NULL;
			thread_id			fRecoveryThread = -1;
			sem_id				fRecoverySem = -1;
			uint32				fGPUFrames;
			area_id				fSpareArea = -1;
			uint8*				fSparePixels = NULL;
			uint32				fBitmapCopies = 0;
			bool				fTryScanout = false;
			bool				fLastDirect = false;
			bool				fCheckDirect = false;
			bool				fSmallUpdate = false;
			bigtime_t			fLastDirectChange = 0;
			bigtime_t			fNextDirectPoll = 0;
			uint32				fDirectFrames = 0;
			BRegion				fPendingPresent;
			sem_id				fPendingRetrace = -1;
			struct {
				area_id			key = -1;
				uint32			generation = 0;
				uint64			revision = 0;
				BRect			frame;
				BRegion			visible;
			}					fOpaquePaint;

			std::vector<Layer*>	fLayers;
			std::vector<SceneEntry>
								fScene;
			std::vector<SceneEntry>	fPolled;
			std::vector<uint8>	fShadowColumns;

			// Threads that draw bands of the screen together with the
			// compositor's own, and what they draw
			std::vector<thread_id>
								fHelpers;
			DirectScan*			fDirectScan = NULL;
			sem_id				fHelpSem;
			sem_id				fHelpDoneSem;
			RenderingBuffer*	fBandTarget;
			const BRegion*		fBandBackground;
			const DesktopTransition::ScaledLayers* fBandScaled = NULL;
			rgb_color			fBandColor;
			size_t				fBandLayerCount;
			size_t				fBandFirstLayer = 0;
			bool				fBandHasBlur = false;
			bool				fAnimatingEffects = false;
			bool				fBandHasColor = false;
			BRect				fBandBounds;
			int32				fBandCount;
			int32				fNextBand;

			const void*			fSceneBits;
			uint32				fSceneWidth;
			uint32				fSceneHeight;
			GLESCompositor*		fGLES = NULL;
};


#endif	// COMPOSITOR_H
