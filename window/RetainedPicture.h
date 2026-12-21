#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "include/core/SkBitmap.h"
#include "include/core/SkColor.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkSurface.h"

#include "DirtyRegion.h"
#include "Geometry.h"
#include "PixelMove.h"
#include "Redraw.h"
#include "RegionPaint.h"
#include "View.h"

namespace reckless::window
{
/**
    A window with no window, for suites: what a window would hold of a root of views - an image the root's size at a
    scale, painted only where it was asked (Invalidate, Paint) - and the check of the views' promise to ask for every
    pixel whose look they change (UnaskedChanges). Nothing here is a platform's: no display, handle or thread.

    A suite's host forwards its Invalidate to this and answers view::Host::DoesClipInvalidations true, so the requests
    reach it as a window that keeps a list is given them. The region it keeps is in the root's coordinates, so what is
    painted is DevicePixels() of each of its rectangles. The root's size is read when the picture is made.

    **It moves its pixels as a window does** (View::MovePixels): a host that forwards view::Host::MovePixels to
    MovePixels has the image's pixels moved at the next Paint, before the list is painted, with what came in asked for;
    so a suite holds a moved picture to a whole paint (WholePaint) as a window's frame would be.
*/
class RetainedPicture
{
  public:
    /** A picture of `root`, blank, with nothing owed.
        @param root             the root of the views, whose bounds hold the area to keep; outlives the picture
        @param scale            image pixels to a pixel of the root
        @param most_rectangles  the longest list kept (DirtyRegion) */
    explicit RetainedPicture(view::View &root, float scale = 1.0f, int most_rectangles = DirtyRegion::kMostRectangles)
        : root_(root), scale_(scale), region_(most_rectangles)
    {
        root_area_ = gfx::RectI{root.bounds().width(), root.bounds().height()};
        region_.SetBounds(root_area_);
        const gfx::RectI pixels = DevicePixels(root_area_, scale_);
        image_.allocPixels(SkImageInfo::MakeN32Premul(std::max(1, pixels.width()), std::max(1, pixels.height())));
        image_.eraseColor(SK_ColorTRANSPARENT);
        surface_ = SkSurfaces::WrapPixels(image_.info(), image_.getPixels(), image_.rowBytes());
    }

    RetainedPicture(const RetainedPicture &)            = delete;
    RetainedPicture &operator=(const RetainedPicture &) = delete;

    /** A part of the root to paint again: what the root's host hands on from its own Invalidate. It is also what the
        views asked for, which UnaskedChanges holds them to.
        @param root_area  the part, in the root's coordinates, in pixels */
    void Invalidate(gfx::RectI root_area)
    {
        const gfx::RectI cut = root_area.Intersection(root_area_);
        if (cut.IsEmpty())
        {
            return;
        }
        asked_.push_back(cut);
        region_.Add(cut);
    }

    /** What a view drew in `root_area` moved by `root_offset` (view::Host::MovePixels): the image's pixels moved at the
        next Paint, as a window that keeps a list moves its own. What was owed inside the area is owed again where it
        went (DirtyRegion::Move); what came in, and the edges the area shares with what is round it, are asked for; and
        the whole area counts as asked for, for UnaskedChanges.
        @param root_area    the area, in the root's coordinates, in pixels, cut to what shows
        @param root_offset  how far, in the root's pixels
        @return             true where the move is owed; false, with nothing done, where a window would decline: a
                            picture kept on one rectangle, an offset that is not a whole number of image pixels, an
                            area that covers no image pixel whole, or another area moved since the last Paint */
    bool MovePixels(gfx::RectF root_area, gfx::PointF root_offset)
    {
        if (region_.MostRectangles() == 1)
        {
            return false;
        }
        const std::optional<PixelMove> move = PixelMoveOf(root_area, root_offset, scale_, ImageArea());
        if (!move || !pending_move_.Add(*move))
        {
            return false;
        }
        // The list is in the root's coordinates and the move in the image's pixels: what is owed is moved as pixels
        // and owed again as the design pixels that cover them, which paints the same pixels or more.
        std::vector<gfx::RectI> owed;
        for (const gfx::RectI &held : region_.Rectangles())
        {
            const gfx::RectI part = DevicePixels(held, scale_).Intersection(move->area);
            if (!part.IsEmpty())
            {
                owed.push_back(part.Translated(move->offset).Intersection(move->area));
            }
        }
        for (const gfx::RectI &pixels : PixelsToPaintAfter(*move))
        {
            owed.push_back(pixels);
        }
        for (const gfx::RectI &pixels : owed)
        {
            if (!pixels.IsEmpty())
            {
                region_.Add(DesignPixelsCovering(pixels, scale_));
            }
        }
        asked_.push_back(DesignPixelsCovering(move->touched, scale_).Intersection(root_area_));
        return true;
    }

    /** The move owed and the list painted, as a window paints them, and both emptied.
        @return  this paint's counts: one frame, its rectangles and the pixels they cover, and the move with the pixels
                 it filled; all zero when nothing was owed */
    RedrawCounts Paint()
    {
        RedrawCounts                   counts;
        const std::optional<PixelMove> move       = pending_move_.Take();
        const auto                     rectangles = region_.Take();
        if (move && (move->offset.x != 0 || move->offset.y != 0))
        {
            SkPixmap pixels;
            if (image_.peekPixels(&pixels))
            {
                MoveKeptPixels(pixels, *move);
                const gfx::RectI filled = MovedPixels(*move);
                counts.moves            = 1;
                counts.moved_pixels =
                    static_cast<std::uint64_t>(filled.width()) * static_cast<std::uint64_t>(filled.height());
            }
        }
        if (rectangles.empty())
        {
            return counts;
        }
        PaintRectangles(*surface_, root_, scale_, rectangles, false);
        counts.frames     = 1;
        counts.rectangles = rectangles.size();
        for (const gfx::RectI &rectangle : rectangles)
        {
            const gfx::RectI pixels = DevicePixels(rectangle, scale_).Intersection(ImageArea());
            counts.pixels += static_cast<std::uint64_t>(pixels.width()) * static_cast<std::uint64_t>(pixels.height());
        }
        return counts;
    }

    /**
        The views' promise: the whole tree painted afresh, and compared with the whole paint of the last call (the
        first call only keeps one). Every pixel that differs must lie inside a rectangle asked for (Invalidate) since
        that call: both are whole paints, under the same clip, so a difference is a change of look.

        Every request since the last call is kept exactly until this is called, so a suite calls it after each step.
        @return  the bounding boxes, in image pixels, of the pixels that changed and lie in no rectangle asked for;
                 empty when every change was asked for */
    [[nodiscard]] std::vector<gfx::RectI> UnaskedChanges()
    {
        const gfx::RectI        area = ImageArea();
        const SkBitmap          now  = WholePaint();
        std::vector<gfx::RectI> unasked;
        if (has_whole_)
        {
            std::vector<char> asked(static_cast<std::size_t>(area.width()) * static_cast<std::size_t>(area.height()),
                                    0);
            for (const gfx::RectI &rectangle : asked_)
            {
                const gfx::RectI pixels = DevicePixels(rectangle, scale_).Intersection(area);
                for (int y = pixels.y(); y < pixels.bottom(); ++y)
                {
                    std::fill_n(asked.begin() + static_cast<std::ptrdiff_t>(y) * area.width() + pixels.x(),
                                pixels.width(), 1);
                }
            }
            DirtyRegion found(DirtyRegion::kMostRectangles);
            found.SetBounds(area);
            for (int y = 0; y < area.height(); ++y)
            {
                const std::uint32_t *before = whole_.getAddr32(0, y);
                const std::uint32_t *after  = now.getAddr32(0, y);
                for (int x = 0; x < area.width();)
                {
                    if (before[x] == after[x] || asked[static_cast<std::size_t>(y) * area.width() + x] != 0)
                    {
                        ++x;
                        continue;
                    }
                    const int start = x;
                    while (x < area.width() && before[x] != after[x] &&
                           asked[static_cast<std::size_t>(y) * area.width() + x] == 0)
                    {
                        ++x;
                    }
                    found.Add(gfx::RectI{start, y, x - start, 1});
                }
            }
            unasked = found.Take();
        }
        whole_     = now;
        has_whole_ = true;
        asked_.clear();
        return unasked;
    }

    /** The whole tree painted afresh into an image of its own, the picture's size and scale: what the picture must hold
        after any paint, moved or not, where every view asked for what it changed.
        @return  the whole paint, premultiplied N32 pixels */
    [[nodiscard]] SkBitmap WholePaint() const
    {
        SkBitmap now;
        now.allocPixels(image_.info());
        now.eraseColor(SK_ColorTRANSPARENT);
        sk_sp<SkSurface> whole        = SkSurfaces::WrapPixels(now.info(), now.getPixels(), now.rowBytes());
        const gfx::RectI everything[] = {root_area_};
        PaintRectangles(*whole, root_, scale_, everything, false);
        return now;
    }

    /** Fill every pixel of the image with one color, for a suite's sentinel: a color no view draws, to find what a
        paint left alone.
        @param color  the color */
    void Fill(SkColor color)
    {
        image_.eraseColor(color);
    }

    /** @return what the window would hold: the image, premultiplied N32 pixels, the root's size at the scale */
    [[nodiscard]] const SkBitmap &image() const noexcept
    {
        return image_;
    }

  private:
    /** @return the image's whole area, in its pixels */
    [[nodiscard]] gfx::RectI ImageArea() const noexcept
    {
        return gfx::RectI{image_.width(), image_.height()};
    }

    view::View             &root_;             ///< the views
    float                   scale_;            ///< image pixels to a pixel of the root
    gfx::RectI              root_area_;        ///< the root's area, which a request is cut to
    DirtyRegion             region_;           ///< what is owed, in the root's coordinates
    SkBitmap                image_;            ///< what a window would hold
    sk_sp<SkSurface>        surface_;          ///< image_, as a surface to paint into
    std::vector<gfx::RectI> asked_;            ///< every request since the last UnaskedChanges(), exactly
    SkBitmap                whole_;            ///< the whole paint of the last UnaskedChanges()
    bool                    has_whole_{false}; ///< whether whole_ is one
    PendingPixelMove        pending_move_;     ///< the move owed at the next Paint
};
} // namespace reckless::window
