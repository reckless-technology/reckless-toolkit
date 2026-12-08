#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

#include "include/core/SkImageInfo.h"
#include "include/core/SkSurface.h"

#include "Geometry.h"
#include "Redraw.h"
#include "RegionPaint.h"
#include "View.h"

namespace reckless::window
{
/**
    A window's own check of the views' promise (docs/window/redraw.md): every view asks for every pixel whose look it
    changes. Every `check_every` painted frames the whole tree is painted into a raster of its own and compared with the
    one made at the last check, and every pixel that changed is held to the rectangles asked for in between. A pixel
    nobody asked for is counted (RedrawCounts::unasked_frames, last_unasked, in the root's pixels) and said on standard
    error with its rectangle, once a second at most. The first check, and the first after a paint the window made whole
    for its own reasons (Restart), only keeps a raster.

    Made as DirtyRegion is: no platform, clock source or handle in it, so each window surface keeps one and one suite
    tests it on every platform. It is run on a CPU raster only, and costs a whole paint each time; off until asked.
*/
class RedrawCheck
{
  public:
    /** The most requests the check keeps between two checks. Past it the check collapses to the state a whole paint
        sets (Restart): a window that is asked but does not paint (hidden, minimized) cannot make the check grow
        without end. A placeholder until it is measured from a busy playing view, as requests per second times the
        longest gap worth checking across. */
    static constexpr std::size_t kMostAsked = 4096;

    /** How often the check runs, and the check started again.
        @param check_every  every how many painted frames; 0 (or less) for never */
    void SetEvery(int check_every) noexcept
    {
        every_ = std::max(0, check_every);
        Restart();
    }

    /** @return every how many painted frames the check runs; 0 for never */
    [[nodiscard]] int Every() const noexcept
    {
        return every_;
    }

    /** A request to paint again, kept for the next check while the check is on. A request that would make the check
        hold more than kMostAsked drops them all instead and starts the check again (Restart), so the next check only
        keeps a raster and no pixel is reported unasked across the gap.
        @param pixels  the part asked for, in the surface's pixels
        @param counts  the window's counts: asked and most_asked for every request kept, asked_overflows for a drop
                       (what kMostAsked is measured from) */
    void Asked(gfx::RectI pixels, RedrawCounts &counts)
    {
        if (every_ <= 0)
        {
            return;
        }
        ++counts.asked;
        if (asked_.size() >= kMostAsked)
        {
            ++counts.asked_overflows;
            Restart();
            return;
        }
        asked_.push_back(pixels);
        counts.most_asked = std::max<std::uint64_t>(counts.most_asked, asked_.size());
    }

    /** @return how many requests the check holds for its next check; never more than kMostAsked */
    [[nodiscard]] std::size_t AskedCount() const noexcept
    {
        return asked_.size();
    }

    /** A paint made whole for the window's own reasons (a resize, a new scale, a show, a change of drawing): it changes
        pixels no view asked about, so the last check's raster is given up, the requests since it dropped and the
        frames counted again from none. */
    void Restart() noexcept
    {
        has_baseline_ = false;
        asked_.clear();
        frames_since_check_ = 0;
    }

    /** After a frame painted on the CPU raster: every `Every()` such frames, the check.
        @param root          the root of the views
        @param scale         surface pixels to a pixel of the root
        @param pixel_width   the surface's width, in pixels
        @param pixel_height  the surface's height, in pixels
        @param counts        the window's counts: checked_frames, and unasked_frames and last_unasked where a pixel
                             changed that nobody asked for
        @return              true when this frame was checked */
    bool AfterPaint(view::View &root, float scale, int pixel_width, int pixel_height, RedrawCounts &counts)
    {
        if (every_ <= 0 || ++frames_since_check_ < every_ || pixel_width <= 0 || pixel_height <= 0)
        {
            return false;
        }
        frames_since_check_              = 0;
        const std::size_t          width = static_cast<std::size_t>(pixel_width);
        std::vector<std::uint32_t> whole(width * static_cast<std::size_t>(pixel_height), 0u);
        {
            sk_sp<SkSurface> second = SkSurfaces::WrapPixels(
                SkImageInfo::Make(pixel_width, pixel_height, kBGRA_8888_SkColorType, kPremul_SkAlphaType), whole.data(),
                width * 4u);
            const gfx::RectI everything[] = {{root.width(), root.height()}};
            PaintRectangles(*second, root, scale, everything, false);
        }
        ++counts.checked_frames;
        if (has_baseline_ && baseline_.size() == whole.size())
        {
            const gfx::RectI unasked = UnaskedPixels(whole, pixel_width, pixel_height);
            if (!unasked.IsEmpty())
            {
                ++counts.unasked_frames;
                counts.last_unasked = gfx::RectF{unasked.x() / scale, unasked.y() / scale, unasked.width() / scale,
                                                 unasked.height() / scale}
                                          .SmallestIntegerContainer();
                Report(counts.last_unasked);
            }
        }
        baseline_     = std::move(whole);
        has_baseline_ = true;
        asked_.clear();
        return true;
    }

  private:
    /** The bounding box of the pixels of `whole` unlike the last check's and in no rectangle asked for since.
        @param whole         this check's whole paint
        @param pixel_width   its width, in pixels
        @param pixel_height  its height, in pixels
        @return              the box, in the surface's pixels; empty where every change was asked for */
    gfx::RectI UnaskedPixels(const std::vector<std::uint32_t> &whole, int pixel_width, int pixel_height) const
    {
        const std::size_t width = static_cast<std::size_t>(pixel_width);
        std::vector<char> is_asked(whole.size(), 0);
        for (const gfx::RectI &rectangle : asked_)
        {
            const gfx::RectI cut = rectangle.Intersection({pixel_width, pixel_height});
            for (int y = cut.y(); y < cut.bottom(); ++y)
            {
                std::fill_n(is_asked.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(y) * width) +
                                cut.x(),
                            cut.width(), 1);
            }
        }
        gfx::RectI unasked;
        for (int y = 0; y < pixel_height; ++y)
        {
            for (int x = 0; x < pixel_width; ++x)
            {
                const std::size_t at = static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x);
                if (whole[at] != baseline_[at] && is_asked[at] == 0)
                {
                    unasked = unasked.Union({x, y, 1, 1});
                }
            }
        }
        return unasked;
    }

    /** A pixel nobody asked for said on standard error, once a second at most.
        @param design  the bounding box of such pixels, in the root's pixels */
    void Report(gfx::RectI design)
    {
        const auto now = std::chrono::steady_clock::now();
        if (has_reported_ && now - last_report_ < std::chrono::seconds(1))
        {
            return;
        }
        has_reported_ = true;
        last_report_  = now;
        std::fprintf(stderr,
                     "reckless: a view changed pixels it did not ask to paint again: %d,%d %dx%d (design pixels)\n",
                     design.x(), design.y(), design.width(), design.height());
    }

    int                                   every_{0};              ///< every how many painted frames; 0 for never
    std::vector<gfx::RectI>               asked_;                 ///< the requests since the last check, in pixels
    std::vector<std::uint32_t>            baseline_;              ///< the whole paint of the last check
    bool                                  has_baseline_{false};   ///< whether baseline_ holds one nothing made stale
    int                                   frames_since_check_{0}; ///< painted frames since the last check
    bool                                  has_reported_{false};   ///< whether a pixel nobody asked for has been said
    std::chrono::steady_clock::time_point last_report_;           ///< when it was last said
};
} // namespace reckless::window
