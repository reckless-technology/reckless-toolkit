#pragma once

#include <algorithm>
#include <vector>

#include "Geometry.h"

namespace reckless::window
{
/**
    The parts of a window to paint again: one bounding rectangle, as a window has always kept, or a short list of
    rectangles (docs/window/redraw.md). Held apart from every platform, made as VisibilityGate is: no platform, clock or
    handle in it, so one suite tests the rule on every platform, with no window.

    **With one rectangle** (a limit of 1) Add is a union, uncut, and Take cuts the one rectangle to the bounds: to the
    pixel what a window kept before there was a list.

    **With more**, Add cuts the request to the bounds and ends if nothing is left; ends if a rectangle of the list
    already contains it; removes every rectangle it contains and appends it; **joins** any two rectangles whose
    bounding box covers at most kJoinSlack pixels more than the two do (the first such pair in list order, until no
    pair is left); and **holds the limit** by joining the pair whose box wastes the fewest pixels (the first such in
    list order), then joining again. Two rectangles that cross without either rule holding stay two, and the part they
    share is painted twice, which is safe (RegionPaint.h).

    The units are the caller's: the unit its surface keeps a rectangle in. The bounds start empty, so a window sets them
    (SetBounds) before anything is added.
*/
class DirtyRegion
{
  public:
    static constexpr int       kMostRectangles = 16;   ///< the longest list a window keeps
    static constexpr long long kJoinSlack      = 4096; ///< two rectangles are joined when their bounding box covers
                                                       ///< at most this many pixels more than the two do

    /** An empty region.
        @param most_rectangles  1 for one bounding rectangle; up to kMostRectangles for a list; anything else is
                                brought into that range */
    explicit DirtyRegion(int most_rectangles = 1) noexcept : most_rectangles_(Clamped(most_rectangles))
    {
    }

    /** Change the limit. A shorter one joins the list down at once.
        @param most_rectangles  1 for one bounding rectangle; up to kMostRectangles for a list; anything else is
                                brought into that range */
    void SetMostRectangles(int most_rectangles)
    {
        most_rectangles_ = Clamped(most_rectangles);
        if (most_rectangles_ == 1)
        {
            gfx::RectI box;
            for (const gfx::RectI &rectangle : list_)
            {
                box = box.Union(rectangle);
            }
            list_.clear();
            if (!box.IsEmpty())
            {
                list_.push_back(box);
            }
            return;
        }
        HoldLimit();
    }

    /** @return the limit now in force */
    [[nodiscard]] int MostRectangles() const noexcept
    {
        return most_rectangles_;
    }

    /** The window's area, which the list is cut to.
        @param bounds  the area, in the region's units */
    void SetBounds(gfx::RectI bounds) noexcept
    {
        bounds_ = bounds;
    }

    /** A part to paint again.
        @param area  the part, in the region's units */
    void Add(gfx::RectI area)
    {
        if (most_rectangles_ == 1)
        {
            const gfx::RectI box = (list_.empty() ? gfx::RectI{} : list_.front()).Union(area);
            list_.clear();
            if (!box.IsEmpty())
            {
                list_.push_back(box);
            }
            return;
        }
        area = area.Intersection(bounds_);
        if (area.IsEmpty())
        {
            return;
        }
        for (const gfx::RectI &held : list_)
        {
            if (held.Contains(area))
            {
                return;
            }
        }
        std::erase_if(list_, [&area](const gfx::RectI &held) { return area.Contains(held); });
        list_.push_back(area);
        JoinNear();
        HoldLimit();
    }

    /** Everything: the bounds. */
    void AddWhole()
    {
        Add(bounds_);
    }

    /** The pixels inside `area` moved by `offset` (View::MovePixels): what is owed there is owed where it went too.
        The part of each rectangle that lies in the area is added again at its new place, cut to the area, and every
        rectangle is kept where it is, for a request made before the move and one made after it alike. Nothing is
        owed outside the area that was not before. With one rectangle, the moved part joins the one.
        @param area    the pixels that moved, in the region's units
        @param offset  how far, in the region's units */
    void Move(gfx::RectI area, gfx::PointI offset)
    {
        std::vector<gfx::RectI> moved;
        for (const gfx::RectI &held : list_)
        {
            const gfx::RectI part = held.Intersection(area);
            if (!part.IsEmpty())
            {
                moved.push_back(part.Translated(offset).Intersection(area));
            }
        }
        for (const gfx::RectI &went : moved)
        {
            if (!went.IsEmpty())
            {
                Add(went);
            }
        }
    }

    /** @return the rectangles held now, uncut, in the order kept: for a surface that keeps the list in other units than
                its pixels (RetainedPicture) to move it */
    [[nodiscard]] const std::vector<gfx::RectI> &Rectangles() const noexcept
    {
        return list_;
    }

    /** @return true when nothing is to be painted again */
    [[nodiscard]] bool IsEmpty() const noexcept
    {
        return list_.empty();
    }

    /** @return the bounding box of the list, uncut; empty for none */
    [[nodiscard]] gfx::RectI Bounds() const noexcept
    {
        gfx::RectI box;
        for (const gfx::RectI &rectangle : list_)
        {
            box = box.Union(rectangle);
        }
        return box;
    }

    /** @return the areas of the rectangles summed, in the region's units; a part two rectangles share counts twice */
    [[nodiscard]] long long Area() const noexcept
    {
        long long sum = 0;
        for (const gfx::RectI &rectangle : list_)
        {
            sum += AreaOf(rectangle);
        }
        return sum;
    }

    /** The list, cut to the bounds, and emptied.
        @return  the rectangles to paint, none of them empty */
    [[nodiscard]] std::vector<gfx::RectI> Take()
    {
        std::vector<gfx::RectI> taken;
        taken.reserve(list_.size());
        for (const gfx::RectI &rectangle : list_)
        {
            const gfx::RectI cut = rectangle.Intersection(bounds_);
            if (!cut.IsEmpty())
            {
                taken.push_back(cut);
            }
        }
        list_.clear();
        return taken;
    }

  private:
    /** @param most_rectangles  a limit as asked
        @return                 it, brought into 1 to kMostRectangles */
    static int Clamped(int most_rectangles) noexcept
    {
        return std::clamp(most_rectangles, 1, kMostRectangles);
    }

    /** @param rectangle  a rectangle
        @return           its area, 0 for an empty one */
    static long long AreaOf(const gfx::RectI &rectangle) noexcept
    {
        return rectangle.IsEmpty() ? 0LL : static_cast<long long>(rectangle.width()) * rectangle.height();
    }

    /** @param a  a rectangle
        @param b  another
        @return   the pixels their bounding box covers beyond the two (the two counted apart) */
    static long long Waste(const gfx::RectI &a, const gfx::RectI &b) noexcept
    {
        return AreaOf(a.Union(b)) - AreaOf(a) - AreaOf(b);
    }

    /** Join pairs whose bounding box wastes at most kJoinSlack, the first in list order each time, until none is
        left. */
    void JoinNear()
    {
        for (bool joined = true; joined;)
        {
            joined = false;
            for (std::size_t i = 0; i < list_.size() && !joined; ++i)
            {
                for (std::size_t j = i + 1; j < list_.size(); ++j)
                {
                    if (Waste(list_[i], list_[j]) <= kJoinSlack)
                    {
                        JoinPair(i, j);
                        joined = true;
                        break;
                    }
                }
            }
        }
    }

    /** Join the cheapest pair, the first in list order among equals, while the list is longer than the limit, and
        join the near pairs again after each. */
    void HoldLimit()
    {
        while (list_.size() > static_cast<std::size_t>(most_rectangles_))
        {
            std::size_t best_i = 0;
            std::size_t best_j = 1;
            long long   best   = Waste(list_[0], list_[1]);
            for (std::size_t i = 0; i < list_.size(); ++i)
            {
                for (std::size_t j = i + 1; j < list_.size(); ++j)
                {
                    const long long waste = Waste(list_[i], list_[j]);
                    if (waste < best)
                    {
                        best   = waste;
                        best_i = i;
                        best_j = j;
                    }
                }
            }
            JoinPair(best_i, best_j);
            JoinNear();
        }
    }

    /** Replace two rectangles by their bounding box, in the first one's place.
        @param i  the index of the first
        @param j  the index of the second, after the first */
    void JoinPair(std::size_t i, std::size_t j)
    {
        list_[i] = list_[i].Union(list_[j]);
        list_.erase(list_.begin() + static_cast<std::ptrdiff_t>(j));
    }

    std::vector<gfx::RectI> list_;               ///< the rectangles; one at most with a limit of 1
    gfx::RectI              bounds_;             ///< what the list is cut to
    int                     most_rectangles_{1}; ///< the limit
};
} // namespace reckless::window
