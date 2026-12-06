#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "ProcessEnvironment.h"

namespace reckless::window
{
/**
    The rule for a window nobody can see (docs/window/hidden-windows.md), held apart from every platform so that one
    fake can test it: a window that is minimized, unmapped, ordered out or fully covered is **not drawn**, asks the
    platform for **no frames**, and still **remembers** what was invalidated, so that the moment it shows again it draws
    once, whole, with everything up to date.

    A platform feeds it the platform's own word on visibility (SetVisible) and asks it three questions: whether to
    arm or run its frame timer (ShouldRequestFrames), whether the frame callback is due (IsFrameCallbackDue), and
    whether a draw is owed (TakeDraw). The gate holds no handle, no clock and no thread: the time is handed to it.

    **Only drawing is gated.** Input, audio and the app's own timers are the platform's and the app's, never asked of
    this class. The frame callback is the app's to animate with, so what it does while hidden is the app's to choose
    (SetHiddenFrameInterval): by default it does not run.
*/
class VisibilityGate
{
  public:
    /** The environment variable that opts every window made while it is `1` in to drawing while hidden, as
        SetDrawsWhileHidden(true) does. For a separate host process (a test host loading a plugin) that cannot call
        into the plugin's own copy of the toolkit: it sets the variable for the plugin it loads. Read once, when the
        gate is made; any other value, or none, leaves shipping behavior as it is. */
    static constexpr const char *kDrawWhileHiddenEnvironmentVariable = "RECKLESS_DRAW_WHILE_HIDDEN";

    /** Whether the environment asks for windows to draw while hidden.
        @param value  the variable's value, as core::EnvironmentVariable reads it; empty where it is not set
        @return       true only for the value `1` */
    static bool IsDrawWhileHiddenAsked(const std::optional<std::string> &value)
    {
        return value == std::optional<std::string>("1");
    }

    /** How often a platform looks at the window again while it is hidden, in milliseconds: the watch that catches a
        change of visibility the platform's signals did not announce (a window above the one the toolkit is given), and
        the shortest hidden frame interval the gate honors. Slow on purpose: a hidden window costs a wake-up, never a
        frame. */
    static constexpr int kHiddenWatchMilliseconds = 250;

    /** A gate on a window that is visible, as every window is until the platform says otherwise. It starts with the
        opt-in to drawing while hidden on when the environment asks (kDrawWhileHiddenEnvironmentVariable); a later
        SetDrawsWhileHidden still wins.
        @param is_visible  whether the window starts visible */
    explicit VisibilityGate(bool is_visible = true)
        : is_visible_(is_visible), does_draw_while_hidden_(IsDrawWhileHiddenAsked(
                                       core::EnvironmentVariable(kDrawWhileHiddenEnvironmentVariable))),
          is_draw_pending_(is_visible)
    {
    }

    /** Whether a person can see the window now.
        @return  true while visible */
    bool IsVisible() const noexcept
    {
        return is_visible_;
    }

    /** The platform's word on whether the window is visible. A window that becomes visible owes a draw, whether or not
        anything was invalidated meanwhile: what the screen holds of it is not known to be current, and a minimized
        window's backing store may have been given up. A window that becomes hidden keeps what was owed.
        @param is_visible  the platform's answer: true when a person can see the window
        @return            true when this changed the state; on a change to visible the caller draws now (TakeDraw) */
    bool SetVisible(bool is_visible) noexcept
    {
        if (is_visible == is_visible_)
        {
            return false;
        }
        is_visible_ = is_visible;
        if (is_visible_)
        {
            is_draw_pending_          = true;
            is_last_hidden_frame_set_ = false;
        }
        return true;
    }

    /** A redraw asked for (Invalidate, Repaint): remembered, however many times and whether or not the window is
        visible. It is one draw owed, not a count: a hidden window invalidated a thousand times draws once when shown.
     */
    void RequestDraw() noexcept
    {
        is_draw_pending_ = true;
    }

    /** Whether the window keeps drawing and being given frames while hidden, as an app has asked (SetDrawsWhileHidden).
        @return  true when the gate is bypassed for drawing and frames */
    bool DoesDrawWhileHidden() const noexcept
    {
        return does_draw_while_hidden_;
    }

    /** The opt-in to keep drawing while hidden, **default off**: for a launch check or a capture that has to draw with
        nothing on a screen. While on, MayDraw, TakeDraw, ShouldRequestFrames and IsFrameCallbackDue answer as they do
        for a visible window; IsVisible still tells the truth, and the rest is untouched.
        @param does_draw  true to keep drawing while hidden */
    void SetDrawsWhileHidden(bool does_draw) noexcept
    {
        does_draw_while_hidden_ = does_draw;
        if (does_draw)
        {
            is_draw_pending_ = true; // what the screen holds is not known to be current
        }
    }

    /** Whether drawing is allowed now: the window is visible, or the app opted in to drawing while hidden. What a
        platform asks before it draws, never IsVisible.
        @return  true when the window may draw and be given frames */
    bool MayDraw() const noexcept
    {
        return is_visible_ || does_draw_while_hidden_;
    }

    /** Whether a draw is owed and may be made now: the window is visible and something was requested. Taking it
        clears it, so the draw is made once.
        @return  true when the caller draws now; never while hidden */
    bool TakeDraw() noexcept
    {
        if (!MayDraw() || !is_draw_pending_)
        {
            return false;
        }
        is_draw_pending_ = false;
        return true;
    }

    /** Whether a draw is owed, hidden or not; what a platform reads to know a request is being remembered.
        @return  true when something was requested and not yet drawn */
    bool IsDrawPending() const noexcept
    {
        return is_draw_pending_;
    }

    /** Whether the platform's frame timer or display clock should be running at the window's frame rate. A hidden
        window's runs at kHiddenWatchMilliseconds at most, and requests no frames.
        @return  true while visible */
    bool ShouldRequestFrames() const noexcept
    {
        return MayDraw();
    }

    /** How often the frame callback runs while the window is hidden, where the app wants it to: 0, the default, for
        never, which is the least surprising for a callback that animates (nothing is visible to animate), and a
        period for an app whose callback also carries logic it cannot move (it is held to kHiddenWatchMilliseconds at
        the fastest, since a hidden window is not to be ticked at a frame rate). Whatever the callback invalidates
        meanwhile is remembered, not drawn.
        @param milliseconds  0 for no frames while hidden, else the period in milliseconds, at least
                             kHiddenWatchMilliseconds */
    void SetHiddenFrameInterval(int milliseconds) noexcept
    {
        hidden_interval_milliseconds_ =
            milliseconds <= 0 ? 0 : (milliseconds < kHiddenWatchMilliseconds ? kHiddenWatchMilliseconds : milliseconds);
    }

    /** The period asked for while hidden, as held.
        @return  0 for none, else milliseconds */
    int HiddenFrameInterval() const noexcept
    {
        return hidden_interval_milliseconds_;
    }

    /** Whether the frame callback runs at this tick: always while visible, and while hidden only where the app asked
        for a hidden interval and it has passed since the last one.
        @param now_milliseconds  a steady clock's reading, in milliseconds
        @return                  true when the callback runs now */
    bool IsFrameCallbackDue(std::int64_t now_milliseconds) noexcept
    {
        if (MayDraw())
        {
            return true;
        }
        if (hidden_interval_milliseconds_ <= 0)
        {
            return false;
        }
        if (is_last_hidden_frame_set_ &&
            now_milliseconds - last_hidden_frame_milliseconds_ < hidden_interval_milliseconds_)
        {
            return false;
        }
        is_last_hidden_frame_set_       = true;
        last_hidden_frame_milliseconds_ = now_milliseconds;
        return true;
    }

  private:
    bool         is_visible_;                        ///< what the platform last said.
    bool         does_draw_while_hidden_;            ///< the app's opt-in to draw and have frames while hidden.
    bool         is_draw_pending_;                   ///< a draw is owed: requested, or the window just showed.
    int          hidden_interval_milliseconds_{0};   ///< the frame callback's period while hidden; 0 for never.
    bool         is_last_hidden_frame_set_{false};   ///< whether a hidden frame callback has run since hiding.
    std::int64_t last_hidden_frame_milliseconds_{0}; ///< when it last ran.
};
} // namespace reckless::window
