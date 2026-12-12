// The platform-neutral half of a GPU presenter (GpuSurfacePresenter.h): see there.
#include "GpuSurfacePresenter.h"

#include <utility>

#include "include/core/SkBlendMode.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkColor.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRect.h"
#include "include/core/SkSamplingOptions.h"
#include "include/gpu/GpuTypes.h"
#include "include/gpu/ganesh/GrTypes.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"

namespace reckless::window
{
SkiaGpuPresenter::SkiaGpuPresenter(sk_sp<GrDirectContext> context, SwapIntervalRequest request) noexcept
    : context_(std::move(context)), swap_request_(request),
      default_cache_bytes_(context_ ? context_->getResourceCacheLimit() : 0)
{
}

void SkiaGpuPresenter::SetCache(const GpuCacheRequest &cache)
{
    if (!context_ || context_->abandoned() || !MakeCurrent())
    {
        return;
    }
    cache_ = cache;
    if (cache.bytes > 0)
    {
        context_->setResourceCacheLimit(cache.bytes); // purges the least recently used down to it, if above
        has_cache_limit_set_ = true;
    }
    else if (has_cache_limit_set_)
    {
        context_->setResourceCacheLimit(default_cache_bytes_); // asked again for none: Skia's own, as it was made
        has_cache_limit_set_ = false;
    }
    last_cleanup_ = std::chrono::steady_clock::now();
}

void SkiaGpuPresenter::PurgeWhatHasGoneIdle() noexcept
{
    const std::chrono::milliseconds interval = GpuCacheCleanupInterval(cache_.idle_seconds);
    if (interval.count() == 0)
    {
        return; // not asked: nothing is let go for being old
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - last_cleanup_ < interval)
    {
        return;
    }
    last_cleanup_ = now;
    context_->performDeferredCleanup(GpuCacheIdleTime(cache_.idle_seconds));
}

void SkiaGpuPresenter::SetFullScreen(bool is_full_screen)
{
    early_back_buffer_.Release();     // the surface is remade either way; a buffer of the old one cannot be shown
    partial_present_.Forget();        // and what the back buffers hold is not known after
    is_full_screen_ = is_full_screen; // applied at the next Present, where the context is current
}

int SkiaGpuPresenter::BackBufferAge() noexcept
{
    return 0;
}

bool SkiaGpuPresenter::SwapBuffersWithDamage(std::span<const gfx::RectI>) noexcept
{
    return false;
}

PresentOutcome SkiaGpuPresenter::LastPresent() const
{
    return last_present_;
}

void SkiaGpuPresenter::SetSwapInterval(int) noexcept
{
}

void SkiaGpuPresenter::ApplySwapInterval() noexcept
{
    const int wanted = SwapIntervalWanted();
    if (wanted != swap_interval_)
    {
        SetSwapInterval(wanted);
        swap_interval_ = wanted;
    }
}

bool SkiaGpuPresenter::IsDeviceReset() const noexcept
{
    return false;
}

bool SkiaGpuPresenter::IsLost() const noexcept
{
    return context_->abandoned() || IsDeviceReset();
}

void SkiaGpuPresenter::ShutDownSkia(bool is_current) noexcept
{
    early_back_buffer_.Release(); // before the context goes, so the back end has its drawable back
    partial_present_.Forget();
    offscreen_.reset();
    if (context_)
    {
        if (is_current && !context_->abandoned())
        {
            context_->flushAndSubmit(GrSyncCpu::kYes);
        }
        context_->releaseResourcesAndAbandonContext();
        context_.reset();
    }
}

sk_sp<SkSurface> SkiaGpuPresenter::SurfaceOfSize(int width, int height)
{
    if (!MakeCurrent() || context_->abandoned())
    {
        return nullptr;
    }
    if (!offscreen_ || offscreen_->width() != width || offscreen_->height() != height)
    {
        offscreen_.reset();
        early_back_buffer_.Release(); // one taken at the old size can no longer be presented
        partial_present_.Forget();    // nor is anything a back buffer holds known
        // RGBA, as the GPU holds it, premultiplied as the CPU raster is; drawn top-down, as the views lay it out.
        offscreen_ =
            SkSurfaces::RenderTarget(context_.get(), skgpu::Budgeted::kNo,
                                     SkImageInfo::Make(width, height, kRGBA_8888_SkColorType, kPremul_SkAlphaType), 0,
                                     kTopLeft_GrSurfaceOrigin, nullptr);
        if (!offscreen_)
        {
            return nullptr;
        }
        offscreen_->getCanvas()->clear(SK_ColorTRANSPARENT);
    }
    return offscreen_;
}

void SkiaGpuPresenter::AcquireBackBuffer()
{
    if (!offscreen_ || !MakeCurrent() || context_->abandoned())
    {
        return;
    }
    const gfx::PointI size{offscreen_->width(), offscreen_->height()};
    early_back_buffer_.TakeNow(size, [this, size] { return BackBuffer(size.x, size.y); });
}

bool SkiaGpuPresenter::BeginFrame()
{
    return MakeCurrent() && !context_->abandoned();
}

bool SkiaGpuPresenter::Present()
{
    return PresentFrame(std::nullopt);
}

bool SkiaGpuPresenter::PresentChange(std::span<const gfx::RectI> change)
{
    return PresentFrame(change);
}

bool SkiaGpuPresenter::PresentFrame(std::optional<std::span<const gfx::RectI>> change)
{
    last_present_ = {};
    if (!offscreen_ || !MakeCurrent() || context_->abandoned())
    {
        early_back_buffer_.Release();
        partial_present_.Forget(); // this frame's change reaches no back buffer
        return !IsLost();
    }
    const gfx::PointI size{offscreen_->width(), offscreen_->height()};
    sk_sp<SkSurface>  back_buffer = early_back_buffer_.ForPresent(size);
    if (!back_buffer)
    {
        back_buffer = BackBuffer(size.x, size.y); // none taken early, or one of another size let go
    }
    if (!back_buffer)
    {
        partial_present_.Forget();
        return !IsLost();
    }
    // A back buffer of another size than the surface - a resize the window has not yet been told of - is drawn whole:
    // its own pixels outside the frame are nothing the accounting knows.
    const bool is_buffer_the_surfaces_size = back_buffer->width() == size.x && back_buffer->height() == size.y;
    if (!is_buffer_the_surfaces_size)
    {
        partial_present_.Forget();
    }
    const int         back_buffer_age = is_buffer_the_surfaces_size ? BackBufferAge() : 0;
    const PresentPlan plan            = partial_present_.Planned(size, change, back_buffer_age);
    // The frame, as it stands, over the back buffer: the swap leaves the back buffer's pixels undefined, or a frame
    // some presents old, so only the views' own surface keeps them, and the copy is the GPU's, a fraction of a
    // millisecond at 4K. Where the back buffer's age is known only what it lacks is copied, each part clipped from the
    // whole.
    SkPaint copy;
    copy.setBlendMode(SkBlendMode::kSrc);
    SkCanvas *const canvas = back_buffer->getCanvas();
    if (plan.is_whole)
    {
        offscreen_->draw(canvas, 0, 0, SkSamplingOptions(), &copy);
    }
    else
    {
        for (const gfx::RectI &part : plan.copied)
        {
            canvas->save();
            canvas->clipIRect(SkIRect::MakeXYWH(part.x(), part.y(), part.width(), part.height()));
            offscreen_->draw(canvas, 0, 0, SkSamplingOptions(), &copy);
            canvas->restore();
        }
    }
    context_->flushAndSubmit(back_buffer.get(), GrSyncCpu::kNo);
    PurgeWhatHasGoneIdle();
    ApplySwapInterval();
    if (plan.swap_damage.empty() || !SwapBuffersWithDamage(plan.swap_damage))
    {
        SwapBuffers();
    }
    last_present_ = {!plan.is_whole, plan.back_buffer_age};
    return !IsLost();
}
} // namespace reckless::window
