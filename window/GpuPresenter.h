#pragma once

// The seam between a platform's child window and its GPU back end (reckless_window_gpu): what the window asks of a
// presenter, and what a back end's attempt at one comes to. Nothing here names Skia's GPU, GL or Metal, so a window
// that includes it - and a binary that links the window and not the back end, as every plug-in and every app that does
// not ask does - carries none of it. The platform-neutral half of a presenter, the surface the views draw into and the
// loss bookkeeping, is SkiaGpuPresenter (GpuSurfacePresenter.h); each platform's back end derives from it and adds
// only its own context and present (window/win/GpuDrawingWin.cpp, window/mac/GpuDrawingMac.mm,
// window/linux/GpuDrawingLinux.cpp).

#include <memory>
#include <span>
#include <string>

#include "include/core/SkRefCnt.h"

#include "Geometry.h"
#include "GpuDrawing.h"

class SkSurface;

namespace reckless::window
{
/** How the last present went (GpuPresenter::LastPresent): for the window's counts and a suite. */
struct PresentOutcome
{
    /** Only what changed was copied over the back buffer (window/PartialPresent.h); false for the whole surface. */
    bool is_partial{false};
    /** The back buffer's age the partial present was drawn on, in presents ago, 1 and up; 0 for a whole present. */
    int back_buffer_age{0};
};

/** A window's GPU: its context on the window, Skia's GPU context on that, the surface the views draw into and the
    present. One per window, on the window's own thread, made current before each thing it does - so several windows on
    one thread, each with its own, do not draw into one another's. */
class GpuPresenter
{
  public:
    virtual ~GpuPresenter() = default;

    /** The surface the views draw into, `width` x `height` pixels on the GPU: made again where the size has changed,
        cleared, and the one there was kept where it has not. It keeps what is drawn into it from one present to the
        next, as the CPU raster does, so a paint that draws only the part that changed leaves the rest as it was.
        @param width   the width, in the window's pixels, 1 or more
        @param height  the height, in the window's pixels, 1 or more
        @return        the surface; null where Skia would not make one, or the GPU has been lost */
    virtual sk_sp<SkSurface> SurfaceOfSize(int width, int height) = 0;

    /** The GPU context made current on this thread, before the views draw: false where it cannot be - a GPU lost.
        @return  true when the window may draw */
    virtual bool BeginFrame() = 0;

    /** What has been drawn into the surface put on the window: drawn into the window's back buffer, Skia's work
        submitted and the buffers swapped, without waiting for the display - the frame callback's pacing is the
        display's clock, not the swap. False where the GPU has been lost: the driver reset, or Skia's context abandoned.
        @return  true when the frame was presented and the GPU is still there */
    virtual bool Present() = 0;

    /** Present, told which part of the surface changed since the last present: a back end that knows what its back
        buffer holds copies only the change it lacks and tells the platform which part changed, and every other
        present, wherever anything is in doubt, is the whole one (docs/window/gpu-drawing.md, "Presenting only what
        changed"). The window's own rectangles, the ones it painted this frame, are what it hands over.
        @param change  the parts of the surface drawn since the last present, in its pixels, top-down
        @return        true when the frame was presented and the GPU is still there */
    bool Present(std::span<const gfx::RectI> change)
    {
        return PresentChange(change);
    }

    /** Whether this presenter copies only what changed where it can: its platform says how old a back buffer is and
        the run has not turned it off (RECKLESS_GPU_PARTIAL_PRESENT=off). False, the default, for a back end that
        presents the whole surface every frame.
        @return  true when a present told its change may copy only that */
    virtual bool IsPresentPartial() const
    {
        return false;
    }

    /** How the last present went. The default, for a back end that presents the whole surface every frame, says so.
        @return  the last present's outcome */
    virtual PresentOutcome LastPresent() const
    {
        return {};
    }

    /** The back buffer taken now, before the product's frame runs, where a back end can: acquiring one blocks while
        the display has none free, and taken at the present that wait falls between the product sampling its input
        and the picture reaching the glass. **Taken here it falls before the input is sampled instead**, which is
        worth a refresh of input lag on a display the frames saturate (EarlyBackBuffer.h,
        docs/window/frame-pacing.md). Doing nothing is correct: the present takes one as it always did. */
    virtual void AcquireBackBuffer()
    {
    }

    /** Told whenever the window's full screen changes, and once the window is made if it is full screen already: a
        back end with a swap interval presents with 1 while the window is full screen, where the compositor would
        otherwise leave a tear, and 0 while it is windowed, where the compositor has already composed the frame
        (docs/window/gpu-drawing.md, "Pacing, and the swap interval"). Takes effect at the next Present. Nothing for a
        back end with no swap interval to set, which is the default.
        @param is_full_screen  whether the window is the app's full screen */
    virtual void SetFullScreen(bool is_full_screen)
    {
        static_cast<void>(is_full_screen);
    }

    /** The GPU's resource cache held as a product asked (DrawingRequest::gpu_cache_bytes and gpu_cache_idle_seconds):
        its limit set now, and the idle purge run from the presents after. Called by the window as soon as the
        presenter is made, and again where a product asks again with other numbers. The default, for a back end with no
        cache of its own, does nothing, and so does a request of two zeros on any back end that has one: Skia's own
        limit stands and nothing is let go for being old, as before this existed.
        @param cache  the limit and the idle time asked for */
    virtual void SetCache(const GpuCacheRequest &cache)
    {
        static_cast<void>(cache);
    }

  protected:
    /** Present(change)'s work. The default presents the whole surface, as Present does, for a back end that copies
        the whole surface every frame.
        @param change  the parts of the surface drawn since the last present, in its pixels, top-down
        @return        true when the frame was presented and the GPU is still there */
    virtual bool PresentChange(std::span<const gfx::RectI> change)
    {
        static_cast<void>(change);
        return Present();
    }
};

/** What a back end's attempt at a presenter came to: the presenter, or null and why not. */
struct GpuPresenterMade
{
    std::unique_ptr<GpuPresenter> presenter;                   ///< the presenter; null where none could be made.
    DrawingFallback               why{DrawingFallback::kNone}; ///< kNone with a presenter, else what refused.
    std::string                   renderer; ///< the GPU's renderer and version, where a context was made.
};
} // namespace reckless::window
