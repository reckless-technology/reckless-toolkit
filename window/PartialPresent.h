#pragma once

// Presenting only what changed (docs/window/gpu-drawing.md, "Presenting only what changed"): which part of the views'
// kept surface a GPU present copies over the back buffer, and which part it tells the platform changed, from the
// window's own rectangles and the back buffer's age. A swap leaves a back buffer holding whatever frame it last held,
// which on a driver that turns over two, three or four buffers is a frame two, three or four presents old, so a
// present that copies only this frame's change shows the change of the frames in between as they were before - a
// stale strip, on some drivers and not others. What is copied is therefore the change of every frame since the back
// buffer was last shown, and anything in doubt copies the whole surface, as every present did before.
//
// Held apart from any GPU, platform or handle, as DirtyRegion is, so one suite holds the accounting on every platform
// with no window and no GPU (tests/test_partial_present.cpp). The neutral half of a presenter (GpuSurfacePresenter.h)
// asks it once a present, and a back end only says the age and swaps with the damage.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "Geometry.h"

namespace reckless::window
{
/** The oldest back buffer a present copies only the change into, in presents ago: a driver that turns over more
    buffers than this (none measured does; double and triple buffering give 2 and 3) is presented whole. Four frames'
    rectangles are what a presenter keeps. A bound on what is worth keeping, not a tuning number. */
inline constexpr int kMostBackBufferAge = 4;

/** The environment variable that puts a run back on the whole present: set to `off`, every GPU present copies and
    swaps the whole surface whatever its platform offers, for a measurement of the two and for a driver that
    misbehaves. Any other value, and none, leaves it to the platform. */
inline constexpr const char *kPartialPresentEnvironmentVariable = "RECKLESS_GPU_PARTIAL_PRESENT";

/** Whether the environment turns the partial present off: RECKLESS_GPU_PARTIAL_PRESENT set to `off`.
    @param value  the variable's value, as core::EnvironmentVariable reads it; empty where it is not set
    @return       true when every present is to be whole */
inline bool IsPartialPresentForcedOff(const std::optional<std::string> &value)
{
    return value == std::optional<std::string>("off");
}

/** What one present does: the whole surface, or the rectangles of it that differ from what the back buffer holds. */
struct PresentPlan
{
    /** The whole surface copied over the back buffer and swapped with no damage, as every present did before there
        was a partial one. */
    bool is_whole{true};

    /** Where not whole: the parts of the surface to copy over the back buffer, in the surface's pixels, top-down - the
        change of this frame and of every frame since the back buffer was last shown. They may overlap, which costs a
        pixel copied twice and nothing else. Empty where the present is whole. */
    std::vector<gfx::RectI> copied;

    /** Where not whole: this frame's own change, in the surface's pixels, top-down, for a swap that tells the platform
        what changed since the frame it last showed. Empty where the present is whole, and where nothing changed. */
    std::vector<gfx::RectI> swap_damage;

    /** The back buffer's age the plan was made for, 1 to kMostBackBufferAge; 0 where the present is whole. */
    int back_buffer_age{0};
};

/**
    The accounting of a partial present: the change of the last kMostBackBufferAge frames presented, and the plan of
    each present from it. One a presenter, used on the presenter's thread.

    A back buffer of age N holds the frame presented N presents ago (EGL_EXT_buffer_age), so bringing it up to this
    frame takes this frame's change and the change of the N - 1 frames presented between, and the frame it holds must
    itself be one presented since the accounting last started over. **The whole surface is presented wherever anything
    is in doubt**: an age of 0 (unknown or undefined) or over kMostBackBufferAge, a first frame, a surface whose size
    changed, a present whose change is not known, and every present after Forget until enough frames are known again.
*/
class PartialPresent
{
  public:
    /** Everything known let go, so the next present is whole: for a surface made again, a present that did not reach
        the window, a lost GPU, a change of full screen - anything after which what a back buffer holds is not known. */
    void Forget() noexcept
    {
        previous_.clear();
    }

    /** The plan of a present, and this frame kept as the one presented last. A caller that then presents nothing
        calls Forget, so the next present does not count on this one.
        @param size             the surface's size, in pixels
        @param change           this frame's change since the last present, in the surface's pixels, top-down; empty
                                (nullopt) where it is not known, which presents the whole surface
        @param back_buffer_age  the back buffer's age as the platform says it: 0 where it is unknown or undefined, or
                                the platform says nothing
        @return                 the plan */
    PresentPlan Planned(gfx::PointI size, std::optional<std::span<const gfx::RectI>> change, int back_buffer_age)
    {
        if (size.x != size_.x || size.y != size_.y)
        {
            Forget(); // a surface of another size: whatever a back buffer holds was another frame's
            size_ = size;
        }
        const gfx::RectI        whole{size.x, size.y};
        std::vector<gfx::RectI> now;
        if (change)
        {
            for (const gfx::RectI &rectangle : *change)
            {
                const gfx::RectI cut = rectangle.Intersection(whole);
                if (!cut.IsEmpty())
                {
                    now.push_back(cut);
                }
            }
        }
        else
        {
            now.push_back(whole);
        }
        PresentPlan plan;
        // A back buffer of age N holds the frame presented N presents ago: that frame must be one known here, which
        // takes N frames kept, and the N - 1 after it are the change it lacks besides this frame's.
        const bool is_age_known = back_buffer_age >= 1 && back_buffer_age <= kMostBackBufferAge &&
                                  previous_.size() >= static_cast<std::size_t>(back_buffer_age);
        if (is_age_known)
        {
            std::vector<gfx::RectI> copied = now;
            for (std::size_t frame = 0; frame + 1 < static_cast<std::size_t>(back_buffer_age); ++frame)
            {
                copied.insert(copied.end(), previous_[frame].begin(), previous_[frame].end());
            }
            if (!Covers(copied, whole))
            {
                plan.is_whole        = false;
                plan.copied          = std::move(copied);
                plan.swap_damage     = now;
                plan.back_buffer_age = back_buffer_age;
            }
        }
        previous_.push_front(std::move(now));
        if (previous_.size() > static_cast<std::size_t>(kMostBackBufferAge))
        {
            previous_.pop_back();
        }
        return plan;
    }

    /** How many frames' change is known now, 0 to kMostBackBufferAge: the oldest back buffer the next present can
        copy only the change into.
        @return  the frames known */
    int FramesKnown() const noexcept
    {
        return static_cast<int>(previous_.size());
    }

  private:
    /** Whether one of `rectangles` covers all of `whole`: a present that would copy the whole surface anyway is
        presented whole, swap and all.
        @param rectangles  the rectangles
        @param whole       the surface
        @return            true when one of them holds it */
    static bool Covers(const std::vector<gfx::RectI> &rectangles, gfx::RectI whole) noexcept
    {
        for (const gfx::RectI &rectangle : rectangles)
        {
            if (rectangle.Contains(whole))
            {
                return true;
            }
        }
        return false;
    }

    std::deque<std::vector<gfx::RectI>> previous_; ///< each frame's change, the last presented first: at most
                                                   ///< kMostBackBufferAge frames, all since the last Forget.
    gfx::PointI                         size_{};   ///< the surface's size at the last present.
};

/** A rectangle top-down in a buffer `height` pixels high, counted from the bottom left instead, as GL and EGL count:
    EGL_KHR_swap_buffers_with_damage's rectangles are.
    @param rectangle  the rectangle, y down from the top
    @param height     the buffer's height, in pixels
    @return           the same pixels, y up from the bottom: its y is the rows below it */
constexpr gfx::RectI BottomUp(gfx::RectI rectangle, int height) noexcept
{
    return {rectangle.x(), height - rectangle.bottom(), rectangle.width(), rectangle.height()};
}

/** A swap's damage as EGL_KHR_swap_buffers_with_damage takes it: four numbers a rectangle - x, y, width, height -
    each counted from the bottom left of the back buffer (BottomUp), which the frame is drawn at the top of.
    @param damage   the parts that changed, top-down in the back buffer's pixels
    @param height   the back buffer's height, in pixels
    @param numbers  set to the numbers, four a rectangle, in the order of `damage` */
inline void BottomUpDamage(std::span<const gfx::RectI> damage, int height, std::vector<std::int32_t> &numbers)
{
    numbers.clear();
    for (const gfx::RectI &part : damage)
    {
        const gfx::RectI from_bottom = BottomUp(part, height);
        numbers.insert(numbers.end(), {from_bottom.x(), from_bottom.y(), from_bottom.width(), from_bottom.height()});
    }
}
} // namespace reckless::window
