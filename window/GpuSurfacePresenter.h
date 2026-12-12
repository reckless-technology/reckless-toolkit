#pragma once

// The platform-neutral half of a GPU presenter (GpuPresenter.h), in reckless_window_gpu: the offscreen surface the
// views draw into, which keeps its pixels from frame to frame as the CPU raster does; its copy over the window's back
// buffer, whole or only the part that changed (PartialPresent.h); and the bookkeeping of a GPU lost. What a platform
// adds is four things - its context made current, its back buffer wrapped for Skia, its swap, and its word that the
// device was reset - and, where its API has them, two more: the back buffer's age and a swap told what changed. The
// Windows back end (WGL) is the first, Metal on macOS (GpuDrawingMac.mm) the second and EGL on X11 on Linux
// (GpuDrawingLinux.cpp) the third, which alone says an age and so alone presents only what changed.

#include "include/core/SkRefCnt.h"
#include "include/core/SkSurface.h"
#include "include/gpu/ganesh/GrDirectContext.h"

#include <chrono>
#include <optional>
#include <span>

#include "EarlyBackBuffer.h"
#include "GpuPresenter.h"
#include "GpuSwapInterval.h"
#include "PartialPresent.h"

namespace reckless::window
{
/** A presenter over a Skia GPU context, with everything that does not depend on the platform's API. A back end derives
    from it, hands it the Skia context, and implements MakeCurrent, BackBuffer, SwapBuffers, (where its API reports
    one) IsDeviceReset and (where its API has them) BackBufferAge and SwapBuffersWithDamage. Its destructor must call
    ShutDownSkia while its own context is still there. */
class SkiaGpuPresenter : public GpuPresenter
{
  public:
    // Present(change) too, which Present() below would otherwise hide.
    using GpuPresenter::Present;

    sk_sp<SkSurface> SurfaceOfSize(int width, int height) final;
    bool             BeginFrame() final;
    bool             Present() final;
    void             AcquireBackBuffer() final;
    void             SetFullScreen(bool is_full_screen) final;
    PresentOutcome   LastPresent() const final;
    void             SetCache(const GpuCacheRequest &cache) final;

  private:
    /// The back buffer taken before the frame was drawn, held until that frame is presented (EarlyBackBuffer.h).
    EarlyBackBuffer<sk_sp<SkSurface>> early_back_buffer_;

    /** The present, whole or of the change: the plan made from the back buffer's age (PartialPresent), the part it
        names copied over the back buffer, Skia's work submitted and the buffers swapped, with the damage where the
        back end can.
        @param change  the change since the last present; nullopt where it is not known, which presents whole
        @return        true when the frame was presented and the GPU is still there */
    bool PresentFrame(std::optional<std::span<const gfx::RectI>> change);

  protected:
    /** @param context  Skia's GPU context on the platform's context; not null
        @param request  what decides the swap interval; the environment's word (SwapIntervalRequestOf) from a back end
                        that reads it. A back end that gives its context an interval of 0 when it is made is in step
                        with the presenter's first. */
    explicit SkiaGpuPresenter(sk_sp<GrDirectContext> context,
                              SwapIntervalRequest    request = SwapIntervalRequest::kAuto) noexcept;

    /** Skia's GPU resources let go while the context is current - and abandoned, so a surface someone still holds makes
        no GPU call after. A derived destructor calls it first, with its back buffer already released, and then releases
        its own context.
        @param is_current  whether the context could be made current */
    void ShutDownSkia(bool is_current) noexcept;

    /** The platform's context made current on this thread, where it is not already.
        @return  true when it is current */
    virtual bool MakeCurrent() const noexcept = 0;

    /** The window's back buffer wrapped as a Skia surface, `width` x `height`, bottom-up or top-down as the platform
        holds it. Called on each Present, so a back end that wraps a buffer once keeps the surface and returns it again
        while the size holds.
        @param width   the offscreen surface's width
        @param height  the offscreen surface's height
        @return        the surface; null where it could not be wrapped */
    virtual sk_sp<SkSurface> BackBuffer(int width, int height) = 0;

    /** The buffers swapped, without waiting for the display. Called after Skia's work on the back buffer is submitted.
     */
    virtual void SwapBuffers() noexcept = 0;

    /** The swap interval set on the platform's context, called with the context current and only when the interval
       wanted has changed from the one last set (0 at the start). The default sets nothing, for a platform whose swap
       has no interval to set (Metal's, EGL's today).
        @param interval  0 to swap without waiting for the display, 1 to wait for a blank */
    virtual void SetSwapInterval(int interval) noexcept;

    /** Whether the platform's API says the device was reset. The default, for an API that reports none, is no.
        @return  true when the driver reported a reset */
    virtual bool IsDeviceReset() const noexcept;

    bool PresentChange(std::span<const gfx::RectI> change) final;

    /** How many presents ago the back buffer about to be drawn on was the one shown (EGL_EXT_buffer_age): 1 for the
        frame presented last, 0 where it is unknown or undefined - a new buffer, a platform that does not say, or a
        run that has turned the partial present off. Asked once a present, with the context current and the back
        buffer taken, before anything is drawn on it, as EGL's specification requires. The default says 0, so every
        present of a back end that does not override it is whole.
        @return  the age, 0 for unknown */
    virtual int BackBufferAge() noexcept;

    /** The buffers swapped, the platform told which part changed since the frame it last showed - so a compositor
        and an X server redraw only that - where its API can be told (EGL_KHR_swap_buffers_with_damage). Called after
        Skia's work on the back buffer is submitted, in place of SwapBuffers; the default swaps nothing and says false,
        and SwapBuffers is called instead.
        @param damage  the parts that changed, in the back buffer's pixels, top-down from its top left, not empty
        @return        true when the swap was made here (or the device was lost making it); false where the back end
                       cannot, or the platform refused and swapped nothing, and SwapBuffers is to swap instead */
    virtual bool SwapBuffersWithDamage(std::span<const gfx::RectI> damage) noexcept;

    /** Whether the GPU has gone: Skia has abandoned its context, or the platform reports a reset.
        @return  true when it is lost */
    bool IsLost() const noexcept;

    /** @return  Skia's GPU context, null once ShutDownSkia has run */
    GrDirectContext *Context() const noexcept
    {
        return context_.get();
    }

    /** The interval to present with now.
        @return  0 or 1 (SwapIntervalFor) */
    int SwapIntervalWanted() const noexcept
    {
        return SwapIntervalFor(swap_request_, is_full_screen_);
    }

    /** SetSwapInterval called with the interval wanted now, where it differs from the last one set. Present does this
        before it swaps; it is here for a test that cannot swap. */
    void ApplySwapInterval() noexcept;

  private:
    sk_sp<GrDirectContext> context_;                ///< Skia's GPU context on the platform's.
    sk_sp<SkSurface>       offscreen_;              ///< the surface the views draw into, which keeps its pixels.
    SwapIntervalRequest    swap_request_;           ///< what decides the interval.
    bool                   is_full_screen_{false};  ///< the window is the app's full screen.
    int                    swap_interval_{0};       ///< the interval last set.
    PartialPresent         partial_present_;        ///< the change of the frames presented, for a partial present.
    PresentOutcome         last_present_;           ///< how the last present went.
    GpuCacheRequest        cache_;                  ///< what the product asked of the cache; two zeros before it asks.
    std::size_t            default_cache_bytes_{0}; ///< the context's limit as Skia made it, before any was asked.
    bool                   has_cache_limit_set_{false};  ///< a limit of the product's is on the context.
    std::chrono::steady_clock::time_point last_cleanup_; ///< when the idle purge last ran.

    /** The idle purge, where the product asked for one and its interval has passed since the last: Skia lets go of
        every unlocked resource not used within the idle time. Called with the context current, after the frame's work
        is submitted, so what the frame drew with is the freshest there is. */
    void PurgeWhatHasGoneIdle() noexcept;
};
} // namespace reckless::window
