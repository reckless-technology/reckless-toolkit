// The rule for a window nobody can see (window/VisibilityGate.h), held on every platform against a fake one: hidden
// asks for no frames and draws nothing, remembers what was invalidated, and draws once, at once, as it shows again;
// visible draws as it always did. The real windows' own signals are held by the child window's suite
// (skia/tests/test_child_window.cpp, on X11 under Xvfb).
#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>

#include "VisibilityGate.h"

namespace
{
using reckless::window::VisibilityGate;

/** Sets the draw-while-hidden environment variable for one scope, and puts back what was there (nothing, here). */
class ScopedDrawWhileHiddenVariable
{
  public:
    explicit ScopedDrawWhileHiddenVariable(const char *value)
    {
        Set(value);
    }

    ~ScopedDrawWhileHiddenVariable()
    {
        Set(nullptr);
    }

    ScopedDrawWhileHiddenVariable(const ScopedDrawWhileHiddenVariable &)            = delete;
    ScopedDrawWhileHiddenVariable &operator=(const ScopedDrawWhileHiddenVariable &) = delete;

  private:
    static void Set(const char *value)
    {
        const char *name = VisibilityGate::kDrawWhileHiddenEnvironmentVariable;
#if defined(_WIN32)
        _putenv_s(name, value == nullptr ? "" : value);
#else
        if (value == nullptr)
        {
            unsetenv(name);
        }
        else
        {
            setenv(name, value, 1);
        }
#endif
    }
};

/** A window as a platform drives the gate: a frame timer that asks for a frame when the gate lets it, a frame callback
    that invalidates, and a paint that happens only when a draw is owed and allowed. Counts what the platform did. */
class FakeWindow
{
  public:
    /** One tick of the platform's frame timer, at `now_milliseconds`: a frame requested (and its callback run, which
        invalidates) only where the gate lets it. */
    void Tick(std::int64_t now_milliseconds)
    {
        if (gate.ShouldRequestFrames())
        {
            ++frames_requested;
        }
        if (gate.IsFrameCallbackDue(now_milliseconds))
        {
            ++callbacks;
            Invalidate();
        }
        Paint();
    }

    /** A redraw asked for by the app. */
    void Invalidate()
    {
        gate.RequestDraw();
    }

    /** The platform's word that the window is on screen or not, and the paint it owes at once on showing. */
    void SetVisible(bool is_visible)
    {
        gate.SetVisible(is_visible);
        Paint();
    }

    /** The platform's paint pass: draws when the gate says one is owed. */
    void Paint()
    {
        if (gate.TakeDraw())
        {
            ++draws;
            if (!gate.IsVisible())
            {
                ++draws_while_hidden;
            }
        }
    }

    VisibilityGate gate;
    int            frames_requested{0};
    int            callbacks{0};
    int            draws{0};
    int            draws_while_hidden{0};
};
} // namespace

TEST(VisibilityGate, AVisibleWindowDrawsOnEveryRequestAndEveryFrameAsItAlwaysDid)
{
    FakeWindow window;
    window.Paint(); // the first draw owed to a window made visible
    EXPECT_EQ(window.draws, 1);
    for (int i = 0; i < 5; ++i)
    {
        window.Tick(i * 16);
    }
    EXPECT_EQ(window.frames_requested, 5) << "a frame every tick";
    EXPECT_EQ(window.callbacks, 5);
    EXPECT_EQ(window.draws, 6) << "the callback invalidates each frame and each is drawn";
    window.Invalidate();
    window.Paint();
    EXPECT_EQ(window.draws, 7);
    window.Paint();
    EXPECT_EQ(window.draws, 7) << "nothing requested, nothing drawn";
}

TEST(VisibilityGate, AHiddenWindowRequestsNoFramesAndRunsNoCallback)
{
    FakeWindow window;
    window.Paint();
    window.SetVisible(false);
    for (int i = 0; i < 100; ++i)
    {
        window.Tick(i * 16);
    }
    EXPECT_EQ(window.frames_requested, 0) << "no frame requested while hidden";
    EXPECT_EQ(window.callbacks, 0) << "the frame callback does not run while hidden by default";
}

TEST(VisibilityGate, AHiddenWindowInvalidatedManyTimesDrawsNothingThenExactlyOnceAsItShows)
{
    FakeWindow window;
    window.Paint();
    ASSERT_EQ(window.draws, 1);
    window.SetVisible(false);
    for (int i = 0; i < 50; ++i)
    {
        window.Invalidate();
        window.Paint();
    }
    EXPECT_EQ(window.draws, 1) << "nothing drawn while hidden";
    EXPECT_EQ(window.draws_while_hidden, 0);
    EXPECT_TRUE(window.gate.IsDrawPending()) << "the requests are remembered";
    window.SetVisible(true);
    EXPECT_EQ(window.draws, 2) << "drawn once, at once, as it shows";
    window.Paint();
    window.Tick(0);
    EXPECT_EQ(window.draws, 3) << "and then as before: one more for the tick's own frame, none for the 50 requests";
}

TEST(VisibilityGate, AWindowThatShowsAgainDrawsOnceEvenWhereNothingWasInvalidatedWhileHidden)
{
    FakeWindow window;
    window.Paint();
    window.SetVisible(false);
    window.SetVisible(true);
    EXPECT_EQ(window.draws, 2) << "what the screen holds of a window that was hidden is not known to be current";
}

TEST(VisibilityGate, SayingTheSameVisibilityTwiceChangesNothingAndDrawsNothing)
{
    FakeWindow window;
    window.Paint();
    window.SetVisible(true);
    EXPECT_EQ(window.draws, 1);
    window.SetVisible(false);
    window.SetVisible(false);
    window.SetVisible(true);
    EXPECT_EQ(window.draws, 2);
}

TEST(VisibilityGate, AnAppThatAsksForAHiddenIntervalGetsTheCallbackAtThatRateAndNoDrawing)
{
    FakeWindow window;
    window.Paint();
    window.gate.SetHiddenFrameInterval(1000);
    window.SetVisible(false);
    for (int i = 0; i < 300; ++i) // 4.8 seconds of 16 ms ticks
    {
        window.Tick(i * 16);
    }
    EXPECT_EQ(window.callbacks, 5) << "once at the start and once a second after";
    EXPECT_EQ(window.frames_requested, 0);
    EXPECT_EQ(window.draws_while_hidden, 0) << "what the callback invalidated is remembered, not drawn";
    window.SetVisible(true);
    EXPECT_EQ(window.draws, 2);
}

TEST(VisibilityGate, AHiddenIntervalIsHeldToTheWatchPeriodAndZeroMeansNever)
{
    VisibilityGate gate;
    gate.SetHiddenFrameInterval(16);
    EXPECT_EQ(gate.HiddenFrameInterval(), VisibilityGate::kHiddenWatchMilliseconds);
    gate.SetHiddenFrameInterval(-5);
    EXPECT_EQ(gate.HiddenFrameInterval(), 0);
    gate.SetHiddenFrameInterval(2000);
    EXPECT_EQ(gate.HiddenFrameInterval(), 2000);
}

TEST(VisibilityGate, AnAppThatOptsInToDrawingWhileHiddenIsDrawnAndGivenFramesAsIfVisible)
{
    FakeWindow window;
    window.Paint();
    window.gate.SetDrawsWhileHidden(true);
    window.SetVisible(false);
    EXPECT_FALSE(window.gate.IsVisible()) << "the truth about the window is not changed by the opt-in";
    for (int i = 0; i < 5; ++i)
    {
        window.Tick(i * 16);
    }
    EXPECT_EQ(window.frames_requested, 5) << "a frame every tick, hidden or not";
    EXPECT_EQ(window.callbacks, 5);
    EXPECT_GE(window.draws, 5) << "and each one drawn";
    EXPECT_GT(window.draws_while_hidden, 0) << "while the window is hidden";
}

TEST(VisibilityGate, TheOptInIsOffByDefaultAndTurningItOffHidesTheWindowAgain)
{
    FakeWindow window;
    EXPECT_FALSE(window.gate.DoesDrawWhileHidden());
    window.gate.SetDrawsWhileHidden(true);
    window.SetVisible(false);
    window.Tick(0);
    const int drawn = window.draws;
    window.gate.SetDrawsWhileHidden(false);
    for (int i = 1; i < 10; ++i)
    {
        window.Tick(i * 16);
    }
    EXPECT_EQ(window.draws, drawn) << "drawing stops with the opt-in";
    EXPECT_EQ(window.frames_requested, 1);
}

TEST(VisibilityGate, TheEnvironmentVariableIsOnlyTheValueOne)
{
    EXPECT_TRUE(VisibilityGate::IsDrawWhileHiddenAsked(std::string("1")));
    EXPECT_FALSE(VisibilityGate::IsDrawWhileHiddenAsked(std::nullopt));
    EXPECT_FALSE(VisibilityGate::IsDrawWhileHiddenAsked(std::string("")));
    EXPECT_FALSE(VisibilityGate::IsDrawWhileHiddenAsked(std::string("0")));
    EXPECT_FALSE(VisibilityGate::IsDrawWhileHiddenAsked(std::string("true")));
}

TEST(VisibilityGate, WithTheEnvironmentVariableSetAHiddenWindowDrawsAsIfOptedIn)
{
    const ScopedDrawWhileHiddenVariable variable("1");
    FakeWindow                          window;
    EXPECT_TRUE(window.gate.DoesDrawWhileHidden());
    window.Paint();
    window.SetVisible(false);
    EXPECT_FALSE(window.gate.IsVisible());
    for (int i = 0; i < 5; ++i)
    {
        window.Tick(i * 16);
    }
    EXPECT_EQ(window.frames_requested, 5);
    EXPECT_GT(window.draws_while_hidden, 0) << "a hidden window draws";
}

TEST(VisibilityGate, WithTheEnvironmentVariableUnsetOrNotOneAHiddenWindowDrawsNothing)
{
    for (const char *value : {static_cast<const char *>(nullptr), "", "0", "yes"})
    {
        const ScopedDrawWhileHiddenVariable variable(value);
        FakeWindow                          window;
        EXPECT_FALSE(window.gate.DoesDrawWhileHidden());
        window.Paint();
        window.SetVisible(false);
        for (int i = 0; i < 5; ++i)
        {
            window.Tick(i * 16);
        }
        EXPECT_EQ(window.frames_requested, 0);
        EXPECT_EQ(window.draws_while_hidden, 0) << "a hidden window draws nothing";
    }
}

TEST(VisibilityGate, AnExplicitCallAfterCreationWinsOverTheEnvironmentVariable)
{
    const ScopedDrawWhileHiddenVariable variable("1");
    FakeWindow                          window;
    ASSERT_TRUE(window.gate.DoesDrawWhileHidden());
    window.gate.SetDrawsWhileHidden(false);
    window.SetVisible(false);
    window.Tick(0);
    EXPECT_FALSE(window.gate.DoesDrawWhileHidden());
    EXPECT_EQ(window.draws_while_hidden, 0);
    EXPECT_EQ(window.frames_requested, 0);
}
