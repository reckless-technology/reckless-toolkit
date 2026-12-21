#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <vector>

#include "include/core/SkImageInfo.h"
#include "include/core/SkPixmap.h"

#include "Geometry.h"

namespace reckless::window
{
/**
    A move of a surface's kept pixels (View::MovePixels, docs/window/redraw.md, "Moving kept pixels"), in the surface's
    pixels. Made as DirtyRegion is: no platform, clock or handle in it, so a window surface and RetainedPicture move the
    same way and one suite holds the rule on every platform.

    The area a view names lies on its own pixels, and at a fractional scale its edges fall inside a surface pixel that
    the view shares with what is round it. So the move has two rectangles: `area`, the pixels the named area covers
    whole, which are moved (and nothing outside it is moved, or moved into it); and `touched`, the pixels it touches at
    all, of which every one that is not moved into is painted afresh (PixelsToPaintAfter).
*/
struct PixelMove
{
    gfx::RectI  area;    ///< the pixels that move, the named area cut inward to whole pixels; the move stays inside it
    gfx::RectI  touched; ///< the pixels the named area touches at all, rounded out; holds `area`
    gfx::PointI offset;  ///< how far the pixels move, in whole pixels
};

/** How near a whole pixel an offset must be for its pixels to be moved: a sixty-fourth of a pixel. An offset worked out
    in design pixels at a fractional scale (2/3 of a design pixel at 1.5) is a whole pixel only to a float's rounding.
 */
inline constexpr float kWholePixelSlack = 1.0f / 64.0f;

/** The move a view asks for, in the surface's pixels, or none where the surface must decline it.
    @param root_area     the area that moved, in the root's coordinates, in pixels
    @param root_offset   how far, in the root's pixels
    @param scale         surface pixels to a pixel of the root
    @param surface_area  the surface's own pixels, which the move is cut to
    @return              the move; none where the offset is not a whole number of surface pixels to within
                         kWholePixelSlack, or where the area covers no surface pixel whole */
inline std::optional<PixelMove> PixelMoveOf(gfx::RectF root_area, gfx::PointF root_offset, float scale,
                                            gfx::RectI surface_area)
{
    const float offset_x = root_offset.x * scale;
    const float offset_y = root_offset.y * scale;
    const float whole_x  = std::round(offset_x);
    const float whole_y  = std::round(offset_y);
    if (!(std::abs(offset_x - whole_x) <= kWholePixelSlack) || !(std::abs(offset_y - whole_y) <= kWholePixelSlack))
    {
        return std::nullopt;
    }
    const float left   = root_area.x() * scale;
    const float top    = root_area.y() * scale;
    const float right  = root_area.right() * scale;
    const float bottom = root_area.bottom() * scale;
    // Cut inward: a pixel is moved only where the area covers all of it. A float a hair over a whole number is that
    // number, so a whole design edge at a scale that should land on a pixel edge does not lose the pixel beside it.
    const auto inward_from = [](float edge) {
        const float whole = std::round(edge);
        return static_cast<int>(std::abs(edge - whole) <= kWholePixelSlack ? whole : std::ceil(edge));
    };
    const auto inward_to = [](float edge) {
        const float whole = std::round(edge);
        return static_cast<int>(std::abs(edge - whole) <= kWholePixelSlack ? whole : std::floor(edge));
    };
    PixelMove move;
    move.area = gfx::RectI::LeftTopRightBottom(inward_from(left), inward_from(top), inward_to(right), inward_to(bottom))
                    .Intersection(surface_area);
    move.touched = gfx::RectF::LeftTopRightBottom(left, top, right, bottom)
                       .SmallestIntegerContainer()
                       .Intersection(surface_area)
                       .Union(move.area);
    move.offset  = gfx::PointI{static_cast<int>(whole_x), static_cast<int>(whole_y)};
    if (move.area.IsEmpty())
    {
        return std::nullopt;
    }
    return move;
}

/** @param move  a move
    @return      the pixels the move fills from inside its area: the area moved by the offset, cut to the area; empty
                 where the offset is as wide or as tall as the area */
inline gfx::RectI MovedPixels(const PixelMove &move)
{
    return move.area.Translated(move.offset).Intersection(move.area);
}

/** What must be painted afresh after a move: every pixel the named area touches that the move does not fill - the
    strip that came in, and at a fractional scale the edge pixels the area shares with what is round it.
    @param move  a move
    @return      up to four rectangles, none of them empty, that together are `touched` less MovedPixels() */
inline std::vector<gfx::RectI> PixelsToPaintAfter(const PixelMove &move)
{
    const gfx::RectI        filled = MovedPixels(move);
    const gfx::RectI       &all    = move.touched;
    std::vector<gfx::RectI> paint;
    if (filled.IsEmpty())
    {
        if (!all.IsEmpty())
        {
            paint.push_back(all);
        }
        return paint;
    }
    const gfx::RectI bands[] = {
        gfx::RectI::LeftTopRightBottom(all.x(), all.y(), all.right(), filled.y()),
        gfx::RectI::LeftTopRightBottom(all.x(), filled.bottom(), all.right(), all.bottom()),
        gfx::RectI::LeftTopRightBottom(all.x(), filled.y(), filled.x(), filled.bottom()),
        gfx::RectI::LeftTopRightBottom(filled.right(), filled.y(), all.right(), filled.bottom()),
    };
    for (const gfx::RectI &band : bands)
    {
        if (!band.IsEmpty())
        {
            paint.push_back(band);
        }
    }
    return paint;
}

/** The design pixels that cover `pixels` at a scale, rounded out: what a surface that keeps its list in the root's
    coordinates owes for pixels of its own. What a design rectangle paints (DevicePixels) holds `pixels`.
    @param pixels  a rectangle, in the surface's pixels
    @param scale   surface pixels to a pixel of the root
    @return        the rectangle, in the root's coordinates, in pixels */
inline gfx::RectI DesignPixelsCovering(gfx::RectI pixels, float scale)
{
    return gfx::RectF{static_cast<float>(pixels.x()) / scale, static_cast<float>(pixels.y()) / scale,
                      static_cast<float>(pixels.width()) / scale, static_cast<float>(pixels.height()) / scale}
        .SmallestIntegerContainer();
}

/** The kept pixels of `move.area` moved by its offset, in place: every pixel of MovedPixels() takes the pixel `offset`
    before it, and nothing outside the area is read or written. The rows are taken in the order that reads each before
    it is written over, and each row moves as one block, which may overlap itself.
    @param pixels  the surface's pixels, written in place
    @param move    the move, inside the pixels' bounds */
inline void MoveKeptPixels(const SkPixmap &pixels, const PixelMove &move)
{
    const gfx::RectI to = MovedPixels(move).Intersection({pixels.width(), pixels.height()});
    if (to.IsEmpty() || (move.offset.x == 0 && move.offset.y == 0) || pixels.addr() == nullptr)
    {
        return;
    }
    const gfx::RectI  from = to.Translated(-move.offset.x, -move.offset.y);
    const std::size_t row_bytes =
        static_cast<std::size_t>(to.width()) * static_cast<std::size_t>(pixels.info().bytesPerPixel());
    const bool is_down = move.offset.y > 0;
    for (int i = 0; i < to.height(); ++i)
    {
        const int row = is_down ? to.height() - 1 - i : i;
        std::memmove(pixels.writable_addr(to.x(), to.y() + row), pixels.addr(from.x(), from.y() + row), row_bytes);
    }
}

/** How two surfaces' pixels differ over an area. */
struct PixelDifference
{
    std::uint64_t pixels{0};      ///< the pixels unlike by more than the levels allowed
    int           most_levels{0}; ///< the most any pixel differs on one channel, in levels of 255, allowed or not
    gfx::RectI    box;            ///< the bounding box of the pixels counted, in the surfaces' pixels; empty for none
};

/** How `kept` differs from `whole` over `area`, channel by channel: what a window's moved frame is held to.
    @param kept            the surface's pixels
    @param whole           a whole paint of the same root at the same scale; converted to `kept`'s color type where
                           it is another
    @param area            the pixels to compare, cut to both
    @param levels_allowed  a pixel unlike by at most this many levels on every channel is not counted
    @return                the count, the most levels and the box */
inline PixelDifference DifferenceOf(const SkPixmap &kept, const SkPixmap &whole, gfx::RectI area, int levels_allowed)
{
    PixelDifference  difference;
    const gfx::RectI cut =
        area.Intersection({kept.width(), kept.height()}).Intersection({whole.width(), whole.height()});
    if (cut.IsEmpty() || kept.info().bytesPerPixel() != 4)
    {
        return difference;
    }
    std::vector<std::uint32_t> converted;
    SkPixmap                   other = whole;
    if (whole.colorType() != kept.colorType() || whole.alphaType() != kept.alphaType())
    {
        converted.resize(static_cast<std::size_t>(whole.width()) * static_cast<std::size_t>(whole.height()));
        const SkImageInfo info = whole.info().makeColorType(kept.colorType()).makeAlphaType(kept.alphaType());
        if (!whole.readPixels(info, converted.data(), static_cast<std::size_t>(whole.width()) * 4u))
        {
            return difference;
        }
        other = SkPixmap(info, converted.data(), static_cast<std::size_t>(whole.width()) * 4u);
    }
    for (int y = cut.y(); y < cut.bottom(); ++y)
    {
        const auto *a = static_cast<const std::uint8_t *>(kept.addr(cut.x(), y));
        const auto *b = static_cast<const std::uint8_t *>(other.addr(cut.x(), y));
        for (int x = 0; x < cut.width(); ++x)
        {
            int levels = 0;
            for (int channel = 0; channel < 4; ++channel)
            {
                levels = std::max(levels, std::abs(static_cast<int>(a[x * 4 + channel]) - b[x * 4 + channel]));
            }
            difference.most_levels = std::max(difference.most_levels, levels);
            if (levels > levels_allowed)
            {
                ++difference.pixels;
                difference.box = difference.box.Union({cut.x() + x, y, 1, 1});
            }
        }
    }
    return difference;
}

/**
    The one move a surface owes at its next paint (View::MovePixels): one area a frame. A second move of the same
    area adds its offset; a move of another area is declined until the paint takes the first.
*/
class PendingPixelMove
{
  public:
    /** A move asked for.
        @param move  the move, in the surface's pixels
        @return      true where it is owed now: the first since the last paint, or the same area again; false for
                     another area, and then nothing changed */
    bool Add(const PixelMove &move)
    {
        if (!pending_)
        {
            pending_ = move;
            return true;
        }
        if (pending_->area != move.area || pending_->touched != move.touched)
        {
            return false;
        }
        pending_->offset = pending_->offset + move.offset;
        return true;
    }

    /** @return true while a move is owed */
    [[nodiscard]] bool IsPending() const noexcept
    {
        return pending_.has_value();
    }

    /** The move owed, for the paint, and none owed after.
        @return  the move; none where none was asked for */
    [[nodiscard]] std::optional<PixelMove> Take() noexcept
    {
        std::optional<PixelMove> taken = pending_;
        pending_.reset();
        return taken;
    }

    /** Nothing owed: a paint the surface makes whole for its own reasons, which paints every pixel the move would
        have moved. */
    void Clear() noexcept
    {
        pending_.reset();
    }

  private:
    std::optional<PixelMove> pending_; ///< the move owed; none until one is asked for
};
} // namespace reckless::window
