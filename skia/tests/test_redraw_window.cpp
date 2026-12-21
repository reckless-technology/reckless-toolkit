// The child window kept on a list of rectangles (window/Window.h SetRedraw, docs/window/redraw.md), on Linux, under
// xvfb-run: a window nobody has asked paints one bounding rectangle, as it always did, and the same pixels as a whole
// paint; asked for rectangles it paints the views that changed and nothing between them; the environment's word keeps
// it on one; an Expose paints the strip the server damaged and a show paints the whole window; and the window's own
// check counts what no view asked for. Colors are read through Skia's accessors, never as raw words.
#include <gtest/gtest.h>

#include <poll.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "include/core/SkBitmap.h"
#include "include/core/SkSurface.h"

#include "DirtyRegion.h"
#include "RegionPaint.h"
#include "TestHostWindow.h"
#include "View.h"
#include "Window.h"
#include "ZoomView.h"

// Xlib last: its macros (None, Bool, Status) would reach into the headers above.
#include <X11/Xlib.h>
#include <X11/Xutil.h>

namespace
{
using namespace reckless;
using gfx::Color;
using gfx::RectI;

constexpr std::uint32_t kGround = 0xff204060u;
constexpr int           kWidth  = 240;
constexpr int           kHeight = 160;

/** The run loop a plug-in's window is given, turned by the suite: every watched descriptor read and its timer ticked on
    each turn. */
class TurnedLoop final : public window::RunLoop
{
  public:
    bool WatchFd(int fd, std::function<void()> ready) override
    {
        watches_.push_back({fd, std::move(ready)});
        return true;
    }

    bool StartTimer(int, std::function<void()> tick) override
    {
        tick_ = std::move(tick);
        return true;
    }

    /** Up to `milliseconds` waited for a watched descriptor, then every watch read and the timer ticked. */
    void Turn(int milliseconds = 3)
    {
        WaitOnWatches(milliseconds);
        TurnTimer();
    }

    /** Up to `milliseconds` waited for a watched descriptor to have something to read, then every watch read: what a
        host's loop does as a batch of events arrives between its timer's ticks.
        @param milliseconds  the longest wait
        @return              true where a descriptor had something to read before the wait ended */
    bool WaitOnWatches(int milliseconds)
    {
        std::vector<pollfd> descriptors;
        for (const Watch &watch : watches_)
        {
            descriptors.push_back({watch.fd, POLLIN, 0});
        }
        const bool is_readable = poll(descriptors.data(), descriptors.size(), milliseconds) > 0;
        for (std::size_t i = 0; i < watches_.size(); ++i)
        {
            watches_[i].ready();
        }
        return is_readable;
    }

    /** The timer ticked, and no descriptor read: a frame, where the window is paced on the loop's timer. */
    void TurnTimer()
    {
        if (tick_)
        {
            tick_();
        }
    }

  private:
    struct Watch
    {
        int                   fd;
        std::function<void()> ready;
    };

    std::vector<Watch>    watches_;
    std::function<void()> tick_;
};

/** A view that fills itself with one color, which a test changes. */
class Plate final : public view::View
{
  public:
    explicit Plate(std::uint32_t color) : color_(color)
    {
    }

    void SetColorValue(std::uint32_t color)
    {
        color_ = color;
    }

    void Paint(gfx::Canvas &c) override
    {
        c.SetColor(Color(color_));
        c.FillRect(LocalBounds());
    }

    void MouseDown(const view::MouseEvent &) override
    {
        if (on_press)
        {
            on_press();
        }
    }

    std::function<void()> on_press; ///< run on a press on the view; nothing where empty

  private:
    std::uint32_t color_;
};

/** A test's start: skipped where there is no display, failed where the run promises one, else the window made and
   drawn. A macro, because a skip leaves the test's own function. */
#define START_OR_RETURN(fixture)                                               \
    do                                                                         \
    {                                                                          \
        if (!(fixture).top.Valid())                                            \
        {                                                                      \
            if (test::WindowRequired())                                        \
            {                                                                  \
                FAIL() << "the run promises a window and there is no display"; \
            }                                                                  \
            GTEST_SKIP() << "no display";                                      \
        }                                                                      \
        if (!(fixture).Start())                                                \
        {                                                                      \
            return;                                                            \
        }                                                                      \
    } while (false)

/** An app's window, with two small views far apart. */
class Fixture
{
  public:
    Fixture() : root(kGround), a(0xff804020u), b(0xff208040u), top(kWidth, kHeight)
    {
        root.SetBounds({kWidth, kHeight});
        a.SetBounds({10, 10, 40, 20});
        b.SetBounds({180, 120, 40, 20});
        root.AddChild(a);
        root.AddChild(b);
    }

    ~Fixture()
    {
        child.reset();
        if (display != nullptr)
        {
            XCloseDisplay(display);
        }
    }

    /** The window made and shown, and drawn once; false where it could not be (the display is checked first,
        by START_OR_RETURN). */
    bool Start()
    {
        auto loop = std::make_unique<TurnedLoop>();
        turns     = loop.get();
        child     = window::CreateChildWindow(top.Parent(), root, kWidth, kHeight, 1.0f, std::move(loop));
        EXPECT_NE(child, nullptr);
        if (child == nullptr)
        {
            return false;
        }
        top.Show(true);
        display = XOpenDisplay(nullptr);
        EXPECT_NE(display, nullptr);
        EXPECT_TRUE(TurnUntil([&] { return child->IsVisibleOnScreen() && child->RedrawCountsNow().frames > 0; }))
            << "drawn once as it shows";
        Settle();
        return display != nullptr;
    }

    /** Turn until `done`, for a second at most. */
    bool TurnUntil(const std::function<bool()> &done)
    {
        for (int i = 0; i < 300 && !done(); ++i)
        {
            turns->Turn();
        }
        return done();
    }

    /** Turn until nothing more is painted for a while. */
    void Settle()
    {
        for (int quiet = 0; quiet < 15;)
        {
            const auto before = child->RedrawCountsNow().frames;
            turns->Turn();
            quiet = child->RedrawCountsNow().frames == before ? quiet + 1 : 0;
        }
    }

    /** What `action` made the window paint: the counts after it less those before. */
    window::RedrawCounts Step(const std::function<void()> &action)
    {
        const window::RedrawCounts before = child->RedrawCountsNow();
        action();
        Settle();
        const window::RedrawCounts after = child->RedrawCountsNow();
        window::RedrawCounts       delta = after;
        delta.frames -= before.frames;
        delta.rectangles -= before.rectangles;
        delta.pixels -= before.pixels;
        delta.checked_frames -= before.checked_frames;
        delta.unasked_frames -= before.unasked_frames;
        return delta;
    }

    /** One event sent to the child's window from the suite's own connection, which the window reads and does nothing
        with: a client message of a type it does not know, so a batch of events arrives and changes nothing.
        @param type  the message's type, an atom interned on the suite's connection */
    void Nudge(Atom type)
    {
        XEvent event{};
        event.xclient.type         = ClientMessage;
        event.xclient.display      = display;
        event.xclient.window       = ChildWindow();
        event.xclient.message_type = type;
        event.xclient.format       = 32;
        XSendEvent(display, event.xclient.window, False, NoEventMask, &event);
        XSync(display, False);
    }

    /** An expose of `area` sent to the child's window, as the server sends one where a window was uncovered.
        @param area  the part to paint again, in the window's pixels */
    void SendExpose(RectI area)
    {
        XEvent event{};
        event.xexpose.type    = Expose;
        event.xexpose.display = display;
        event.xexpose.window  = ChildWindow();
        event.xexpose.x       = area.x();
        event.xexpose.y       = area.y();
        event.xexpose.width   = area.width();
        event.xexpose.height  = area.height();
        XSendEvent(display, event.xexpose.window, False, ExposureMask, &event);
        XSync(display, False);
    }

    /** A press and a release of the first button at `at`, sent to the child's window as the server sends them.
        @param at  where, in the window's pixels */
    void Click(gfx::PointI at)
    {
        for (const int type : {ButtonPress, ButtonRelease})
        {
            XEvent event{};
            event.xbutton.type        = type;
            event.xbutton.display     = display;
            event.xbutton.window      = ChildWindow();
            event.xbutton.root        = DefaultRootWindow(display);
            event.xbutton.x           = at.x;
            event.xbutton.y           = at.y;
            event.xbutton.button      = Button1;
            event.xbutton.same_screen = True;
            XSendEvent(display, event.xbutton.window, False, type == ButtonPress ? ButtonPressMask : ButtonReleaseMask,
                       &event);
        }
        XSync(display, False);
    }

    /** Every event the window has coming read - the server's word that it has read the last put among them - so the
        next batch the suite waits on is the one it sends. */
    void Drain()
    {
        while (turns->WaitOnWatches(20))
        {
        }
    }

    /** The paints made so far.
        @return  the window's count of frames painted */
    std::uint64_t Paints() const
    {
        return child->RedrawCountsNow().frames;
    }

    /** The X window the child is. */
    ::Window ChildWindow() const
    {
        ::Window   tree_root = 0, tree_parent = 0, *children = nullptr;
        unsigned   count    = 0;
        const auto toplevel = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(top.Parent()));
        XQueryTree(display, toplevel, &tree_root, &tree_parent, &children, &count);
        const ::Window found = count > 0 ? children[0] : 0;
        if (children != nullptr)
        {
            XFree(children);
        }
        return found;
    }

    /** Whether the window on the screen shows what a whole paint of the tree draws now, pixel for pixel. */
    bool ScreenIsAWholePaint(std::string &why) const
    {
        SkBitmap whole;
        whole.allocPixels(SkImageInfo::MakeN32Premul(kWidth, kHeight));
        whole.eraseColor(SK_ColorTRANSPARENT);
        sk_sp<SkSurface> surface = SkSurfaces::WrapPixels(whole.info(), whole.getPixels(), whole.rowBytes());
        const RectI      all[]   = {{kWidth, kHeight}};
        window::PaintRectangles(*surface, const_cast<Plate &>(root), 1.0f, all, false);
        XSync(display, False);
        XImage *screen = XGetImage(display, ChildWindow(), 0, 0, kWidth, kHeight, AllPlanes, ZPixmap);
        if (screen == nullptr)
        {
            why = "the window could not be read";
            return false;
        }
        bool is_same = true;
        for (int y = 0; y < kHeight && is_same; ++y)
        {
            for (int x = 0; x < kWidth && is_same; ++x)
            {
                const unsigned long got  = XGetPixel(screen, x, y) & 0xffffffUL;
                const unsigned long want = static_cast<unsigned long>(whole.getColor(x, y)) & 0xffffffUL;
                if (got != want)
                {
                    is_same = false;
                    why     = "pixel " + std::to_string(x) + "," + std::to_string(y) + " is " + std::to_string(got) +
                              ", a whole paint's " + std::to_string(want);
                }
            }
        }
        XDestroyImage(screen);
        return is_same;
    }

    Plate                                root;
    Plate                                a;
    Plate                                b;
    test::TestHostWindow                 top;
    TurnedLoop                          *turns{nullptr};
    std::unique_ptr<window::ChildWindow> child;
    Display                             *display{nullptr};
};

/** The two views changed, as an app's frame does. */
void ChangeBoth(Fixture &f, std::uint32_t a_color, std::uint32_t b_color)
{
    f.a.SetColorValue(a_color);
    f.b.SetColorValue(b_color);
    f.a.Repaint();
    f.b.Repaint();
}

/** Sets an environment variable for a scope. */
class ScopedEnvironment
{
  public:
    ScopedEnvironment(const char *name, const char *value) : name_(name)
    {
        setenv(name, value, 1);
    }

    ~ScopedEnvironment()
    {
        unsetenv(name_);
    }

  private:
    const char *name_;
};

// ---- a window not asked --------------------------------------------------------------------------------------------

TEST(RedrawWindow, AWindowNotAskedPaintsOneBoundingRectangleAsItAlwaysDid)
{
    Fixture f;
    START_OR_RETURN(f);
    const auto counts = f.Step([&] { ChangeBoth(f, 0xffc08040u, 0xff40c080u); });
    EXPECT_EQ(counts.frames, 1u);
    EXPECT_EQ(counts.rectangles, 1u) << "one rectangle round the two";
    EXPECT_EQ(counts.pixels, 210u * 130u) << "their bounding box: (10,10) to (220,140)";
    std::string why;
    EXPECT_TRUE(f.ScreenIsAWholePaint(why)) << why;
    EXPECT_EQ(f.child->SetRedraw({}), window::Redraw::kBoundingRectangle) << "asking for what it does changes nothing";
}

// ---- a window asked
// ---------------------------------------------------------------------------------------------------

TEST(RedrawWindow, AWindowAskedPaintsTheTwoViewsAndNothingBetweenAndAskingForTheDefaultPutsItBack)
{
    Fixture f;
    START_OR_RETURN(f);
    window::Redraw answer = window::Redraw::kBoundingRectangle;
    const auto     asking = f.Step([&] { answer = f.child->SetRedraw({window::Redraw::kRectangles, 0}); });
    EXPECT_EQ(answer, window::Redraw::kRectangles);
    EXPECT_EQ(asking.frames, 1u) << "the window is painted whole once on a change";
    EXPECT_EQ(asking.pixels, static_cast<std::uint64_t>(kWidth * kHeight));

    const auto counts = f.Step([&] { ChangeBoth(f, 0xffc08040u, 0xff40c080u); });
    EXPECT_EQ(counts.frames, 1u);
    EXPECT_EQ(counts.rectangles, 2u) << "one for each view";
    EXPECT_EQ(counts.pixels, 2u * 40u * 20u) << "the two views' pixels";
    std::string why;
    EXPECT_TRUE(f.ScreenIsAWholePaint(why)) << why;

    EXPECT_EQ(f.child->SetRedraw({}), window::Redraw::kBoundingRectangle);
    f.Settle();
    const auto back = f.Step([&] { ChangeBoth(f, 0xff804020u, 0xff208040u); });
    EXPECT_EQ(back.rectangles, 1u) << "back to one rectangle";
    EXPECT_EQ(back.pixels, 210u * 130u);
    EXPECT_TRUE(f.ScreenIsAWholePaint(why)) << why;
}

TEST(RedrawWindow, TheEnvironmentsBoundingKeepsOneRectangleWhateverIsAsked)
{
    ScopedEnvironment bounding(window::kRedrawEnvironmentVariable, "bounding");
    Fixture           f;
    START_OR_RETURN(f);
    EXPECT_EQ(f.child->SetRedraw({window::Redraw::kRectangles, 0}), window::Redraw::kBoundingRectangle);
    f.Settle();
    const auto counts = f.Step([&] { ChangeBoth(f, 0xffc08040u, 0xff40c080u); });
    EXPECT_EQ(counts.rectangles, 1u);
    EXPECT_EQ(counts.pixels, 210u * 130u);
}

// ---- damage from the system and a show
// -------------------------------------------------------------------------------

TEST(RedrawWindow, AnExposeOfAStripPaintsThatStrip)
{
    Fixture f;
    START_OR_RETURN(f);
    f.child->SetRedraw({window::Redraw::kRectangles, 0});
    f.Settle();
    const auto counts = f.Step([&] {
        XEvent event{};
        event.xexpose.type    = Expose;
        event.xexpose.display = f.display;
        event.xexpose.window  = f.ChildWindow();
        event.xexpose.x       = 0;
        event.xexpose.y       = 60;
        event.xexpose.width   = kWidth;
        event.xexpose.height  = 10;
        XSendEvent(f.display, event.xexpose.window, False, ExposureMask, &event);
        XFlush(f.display);
    });
    EXPECT_EQ(counts.frames, 1u);
    EXPECT_EQ(counts.rectangles, 1u);
    EXPECT_EQ(counts.pixels, static_cast<std::uint64_t>(kWidth * 10)) << "that strip, no more";
}

TEST(RedrawWindow, AWindowUnmappedChangedAndMappedAgainIsPaintedWholeOnce)
{
    Fixture f;
    START_OR_RETURN(f);
    f.child->SetRedraw({window::Redraw::kRectangles, 0});
    f.Settle();
    f.top.Show(false);
    ASSERT_TRUE(f.TurnUntil([&] { return !f.child->IsVisibleOnScreen(); }));
    f.Settle();
    const window::RedrawCounts before = f.child->RedrawCountsNow();
    f.a.SetColorValue(0xffc08040u);
    f.a.Repaint();
    f.Settle();
    EXPECT_EQ(f.child->RedrawCountsNow().frames, before.frames) << "nothing painted while unmapped";
    f.top.Show(true);
    ASSERT_TRUE(f.TurnUntil([&] { return f.child->RedrawCountsNow().frames > before.frames; }));
    f.Settle();
    const window::RedrawCounts after = f.child->RedrawCountsNow();
    EXPECT_EQ(after.frames - before.frames, 1u);
    EXPECT_EQ(after.rectangles - before.rectangles, 1u);
    EXPECT_EQ(after.pixels - before.pixels, static_cast<std::uint64_t>(kWidth * kHeight)) << "one whole paint";
    std::string why;
    EXPECT_TRUE(f.ScreenIsAWholePaint(why)) << why;
}

// ---- the window's own check ----------------------------------------------------------------------------------------

TEST(RedrawWindow, TheOwnCheckCountsAViewThatAsksForTooLittle)
{
    Fixture f;
    START_OR_RETURN(f);
    f.child->SetRedraw({window::Redraw::kRectangles, 1});
    f.Settle();
    ASSERT_GT(f.child->RedrawCountsNow().checked_frames, 0u);
    EXPECT_EQ(f.child->RedrawCountsNow().unasked_frames, 0u) << "nothing changed";
    const auto counts = f.Step([&] {
        f.a.SetColorValue(0xffc08040u);
        f.a.Repaint({0, 0, 20, 20}); // the left half of the view
    });
    EXPECT_GE(counts.checked_frames, 1u);
    EXPECT_GE(counts.unasked_frames, 1u);
    EXPECT_EQ(f.child->RedrawCountsNow().last_unasked, (RectI{30, 10, 20, 20})) << "the half not asked for";
}

TEST(RedrawWindow, TheOwnCheckKeepsTheRequestsBetweenTheFramesItChecksAt)
{
    Fixture f;
    START_OR_RETURN(f);
    f.child->SetRedraw({window::Redraw::kRectangles, 2});
    f.Settle(); // painted whole: the first of two frames
    f.b.Repaint();
    f.Settle(); // the second: a check, which keeps the baseline
    const std::uint64_t checked = f.child->RedrawCountsNow().checked_frames;
    ASSERT_GE(checked, 1u);
    f.a.SetColorValue(0xffc08040u);
    f.a.Repaint();
    f.Settle(); // asked for in full, in a frame that is not checked
    EXPECT_EQ(f.child->RedrawCountsNow().checked_frames, checked);
    f.b.Repaint();
    f.Settle(); // the check, one frame later
    EXPECT_EQ(f.child->RedrawCountsNow().checked_frames, checked + 1);
    EXPECT_EQ(f.child->RedrawCountsNow().unasked_frames, 0u) << "the change was asked for, a frame before the check";
}

TEST(RedrawWindow, TheEnvironmentsCheckGivesARequestForRectanglesItsCheckEvery)
{
    ScopedEnvironment check(window::kRedrawCheckEnvironmentVariable, "1");
    Fixture           f;
    START_OR_RETURN(f);
    f.child->SetRedraw({window::Redraw::kRectangles, 0});
    f.Settle();
    const auto counts = f.Step([&] { ChangeBoth(f, 0xffc08040u, 0xff40c080u); });
    EXPECT_GE(counts.checked_frames, 1u);
    EXPECT_EQ(counts.unasked_frames, 0u);
}

// ---- one paint a frame ---------------------------------------------------------------------------------------------
// A window that changed every frame painted about twice a frame on a real display (a consumer measured 116 to 122
// paints a second at 60 Hz, issue 206): a change made between frames - the product's own timer stepping its views -
// was painted by whichever batch of events came next, and the frame's own change again at the frame. Xvfb's clock
// names no rate, so here the loop's timer is the frame, as it is wherever the display's clock is not had; the rule is
// the same on the clock (window::DoesLoopTickBeginAFrame).

TEST(RedrawWindow, AWindowChangingEveryFramePaintsOnceAFrameWhateverBatchesOfEventsArriveBetween)
{
    Fixture f;
    START_OR_RETURN(f);
    const Atom    nudge = XInternAtom(f.display, "RECKLESS_TEST_NUDGE", False);
    std::uint32_t shade = 0;
    f.child->SetFrameCallback([&] {
        f.a.SetColorValue(0xff000000u | (++shade & 0xffu)); // the frame's own change, every frame
        f.a.Repaint();
    });
    constexpr int              kFrames        = 30;
    constexpr int              kBatchesAFrame = 3;
    int                        batches_read   = 0;
    std::vector<std::uint64_t> paints;
    for (int frame = 0; frame < kFrames; ++frame)
    {
        const std::uint64_t at_frame = f.Paints();
        f.turns->TurnTimer(); // a frame: its callback changes `a`, and the window paints
        f.b.SetColorValue(0xff000000u | ((shade & 0xffu) << 8)); // between frames, as a product's own timer does
        f.b.Repaint();
        for (int batch = 0; batch < kBatchesAFrame; ++batch)
        {
            f.Nudge(nudge);
            batches_read += f.turns->WaitOnWatches(1000) ? 1 : 0;
        }
        paints.push_back(f.Paints() - at_frame);
    }
    EXPECT_EQ(batches_read, kFrames * kBatchesAFrame) << "every batch of events arrived";
    std::map<std::uint64_t, int> frames_by_paints;
    for (const std::uint64_t count : paints)
    {
        ++frames_by_paints[count];
    }
    std::string histogram;
    for (const auto &[count, frames] : frames_by_paints)
    {
        histogram += " " + std::to_string(frames) + " frames of " + std::to_string(count) + " paints;";
    }
    std::printf("[ paints a frame ] %d frames, %d batches of events between each two:%s\n", kFrames, kBatchesAFrame,
                histogram.c_str());
    for (int frame = 1; frame < kFrames; ++frame) // the first frame paints what the last Settle left, if anything
    {
        EXPECT_EQ(paints[static_cast<std::size_t>(frame)], 1u) << "frame " << frame;
    }
    f.turns->TurnTimer(); // the last change between frames, held for this frame, is painted at it
    std::string why;
    EXPECT_TRUE(f.ScreenIsAWholePaint(why)) << why;
    f.child->SetFrameCallback(nullptr);
}

TEST(RedrawWindow, ABatchOfEventsPaintsNothingWhereNothingChangedOutsideTheFrame)
{
    // The batches alone never caused the second paint: a frame's change is painted at the frame, and a batch that
    // changes nothing finds nothing left to paint.
    Fixture f;
    START_OR_RETURN(f);
    const Atom    nudge = XInternAtom(f.display, "RECKLESS_TEST_NUDGE", False);
    std::uint32_t shade = 0;
    f.child->SetFrameCallback([&] {
        f.a.SetColorValue(0xff000000u | (++shade & 0xffu));
        f.a.Repaint();
    });
    f.turns->TurnTimer();
    for (int frame = 0; frame < 10; ++frame)
    {
        const std::uint64_t at_frame = f.Paints();
        f.turns->TurnTimer();
        for (int batch = 0; batch < 3; ++batch)
        {
            f.Nudge(nudge);
            EXPECT_TRUE(f.turns->WaitOnWatches(1000)) << "the batch arrived";
        }
        EXPECT_EQ(f.Paints() - at_frame, 1u) << "frame " << frame;
    }
    f.child->SetFrameCallback(nullptr);
}

TEST(RedrawWindow, AnIdleWindowPaintsAnExposeAndAPressAtTheBatchThatBringsThem)
{
    // Nothing is waiting for a frame: a window that has not painted since its last frame paints at once, as it always
    // did, so an expose or a press is shown with no frame's wait - and would be where no frame ever came.
    Fixture f;
    START_OR_RETURN(f);
    f.child->SetRedraw({window::Redraw::kRectangles, 0});
    f.Settle();
    f.turns->TurnTimer();
    f.turns->TurnTimer(); // frames with nothing to paint
    f.Drain();

    std::uint64_t before = f.Paints();
    f.SendExpose({0, 60, kWidth, 10});
    ASSERT_TRUE(f.turns->WaitOnWatches(1000));
    EXPECT_EQ(f.Paints() - before, 1u) << "the expose, painted at the batch that brought it";

    f.a.on_press = [&] {
        f.a.SetColorValue(0xffc08040u);
        f.a.Repaint();
    };
    f.turns->TurnTimer(); // a new frame: the window has painted nothing in it
    f.Drain();
    before = f.Paints();
    f.Click({20, 20});
    ASSERT_TRUE(f.turns->WaitOnWatches(1000));
    EXPECT_EQ(f.Paints() - before, 1u) << "the press, painted at the batch that brought it";
    std::string why;
    EXPECT_TRUE(f.ScreenIsAWholePaint(why)) << why;
}

TEST(RedrawWindow, AnExposeOrAPressAfterAFramesPaintIsPaintedAtTheNextFrameAndNotLost)
{
    // A window that has painted in this frame already holds what comes after, for the next frame: one frame's wait,
    // which is what a frame's limit costs a press while the window is changing every frame.
    Fixture f;
    START_OR_RETURN(f);
    f.child->SetRedraw({window::Redraw::kRectangles, 0});
    f.Settle();
    std::uint32_t shade = 0;
    f.child->SetFrameCallback([&] {
        f.b.SetColorValue(0xff000000u | (++shade & 0xffu));
        f.b.Repaint();
    });
    f.turns->TurnTimer(); // a frame, painted
    f.Drain();

    std::uint64_t before = f.Paints();
    f.SendExpose({0, 60, kWidth, 10});
    ASSERT_TRUE(f.turns->WaitOnWatches(1000));
    EXPECT_EQ(f.Paints() - before, 0u) << "held for the next frame";
    window::RedrawCounts at = f.child->RedrawCountsNow();
    f.turns->TurnTimer();
    window::RedrawCounts after = f.child->RedrawCountsNow();
    EXPECT_EQ(after.frames - at.frames, 1u) << "painted at the next frame, with the frame's own change";
    EXPECT_EQ(after.rectangles - at.rectangles, 2u) << "the strip and the view the frame changed";

    f.a.on_press = [&] {
        f.a.SetColorValue(0xffc08040u);
        f.a.Repaint();
    };
    f.Drain();
    before = f.Paints();
    f.Click({20, 20});
    ASSERT_TRUE(f.turns->WaitOnWatches(1000));
    EXPECT_EQ(f.Paints() - before, 0u) << "held for the next frame";
    f.turns->TurnTimer();
    EXPECT_EQ(f.Paints() - before, 1u) << "painted at the next frame";
    f.child->SetFrameCallback(nullptr);
    std::string why;
    EXPECT_TRUE(f.ScreenIsAWholePaint(why)) << why;
}

// ---- moving the kept pixels (View::MovePixels) ---------------------------------------------------------------------
// A timeline's lanes scrolled a few pixels a frame in a real window: the raster's pixels moved after the server has
// read the last frame and before the list is painted, the moved area put on screen with the frame; each frame read
// back off the server is a whole paint's bytes, at whole and fractional scales and interface zooms, left and right,
// with requests pending at the move, and across a resize. The scene is plain rectangles, on whole pixels and, at a
// fractional scale or zoom, inside them: the lanes' sides fall inside a pixel, so the half pixel at a scaled edge is
// painted and not moved. Their top and bottom lie on whole pixels at every scale here: where a view's edge inside a
// pixel is crossed by an edge drawn inside the view (the playhead), Skia draws the pixel where they cross a level off
// a whole paint's under a clip one pixel from that edge - a plain request does it too, with no move (redraw.md, "What
// is not promised").

/** A timeline's lanes: clips scrolled by whole pixels of the lanes, and a playhead standing at one column. */
class Lanes final : public view::View
{
  public:
    int scroll{0};    ///< how far the clips have scrolled left, in the lanes' pixels
    int playhead{57}; ///< the playhead's column, in the lanes' pixels
    int lit{-1};      ///< the clip drawn lit; none where negative

    void Paint(gfx::Canvas &c) override
    {
        c.SetColor(Color(0xff303438u));
        c.FillRect(LocalBounds());
        static constexpr std::uint32_t kClips[] = {0xffc08040u, 0xff40c080u, 0xff4080c0u, 0xffc0c040u, 0xff8040c0u};
        for (int clip = 0; clip < 60; ++clip)
        {
            c.SetColor(Color(clip == lit ? 0xffffffffu : kClips[clip % 5]));
            c.FillRect(ClipPlace(clip));
        }
        c.SetColor(Color(0xffff4040u));
        c.FillRect(RectI{playhead, 0, 2, height()});
    }

    RectI ClipPlace(int clip) const
    {
        return RectI{clip * 13 - scroll, 4 + (clip % 3) * 21, 9, 17};
    }

    /** The clips scrolled `step` pixels left (right where negative): moved where the window takes it, with the
        playhead asked for where it stands and where its pixels went; all painted again where it declines.
        @return  true where the window took the move */
    bool Scroll(int step)
    {
        const bool is_moved = MovePixels(LocalBounds(), gfx::PointF{static_cast<float>(-step), 0.0f});
        scroll += step;
        if (!is_moved)
        {
            Repaint();
            return false;
        }
        Repaint({playhead, 0, 2, height()});
        Repaint({playhead - step, 0, 2, height()});
        return true;
    }
};

/** An app's window at `scale` showing, through an interface zoom of `zoom`, the lanes with a toast over them. */
class MoveFixture
{
  public:
    MoveFixture(float scale_now, float zoom)
        : scale(scale_now), root(kGround), content(0xff181818u), toast(0xffe0e0e0u), zoom_view(content, zoom),
          top(600, 400)
    {
        content.SetBounds({180, 110});
        lanes.SetBounds({7, 8, 151, 80}); // its sides inside a pixel at a fractional scale; top and bottom on one
        toast.SetBounds({100, 60, 30, 12});
        content.AddChild(lanes);
        content.AddChild(toast);
        zoom_view.SetBounds(gfx::RectF{3.0f, 4.0f, 180.0f * zoom, 110.0f * zoom}.SmallestIntegerContainer());
        root.AddChild(zoom_view);
    }

    ~MoveFixture()
    {
        child.reset();
        if (display != nullptr)
        {
            XCloseDisplay(display);
        }
    }

    bool Start()
    {
        auto loop = std::make_unique<TurnedLoop>();
        turns     = loop.get();
        child     = window::CreateChildWindow(top.Parent(), root, kWidth, kHeight, scale, std::move(loop));
        EXPECT_NE(child, nullptr);
        if (child == nullptr)
        {
            return false;
        }
        top.Show(true);
        display = XOpenDisplay(nullptr);
        EXPECT_NE(display, nullptr);
        EXPECT_TRUE(TurnUntil([&] { return child->IsVisibleOnScreen() && child->RedrawCountsNow().frames > 0; }));
        Settle();
        return display != nullptr;
    }

    bool TurnUntil(const std::function<bool()> &done)
    {
        for (int i = 0; i < 300 && !done(); ++i)
        {
            turns->Turn();
        }
        return done();
    }

    void Settle()
    {
        for (int quiet = 0; quiet < 15;)
        {
            const auto before = child->RedrawCountsNow().frames;
            turns->Turn();
            quiet = child->RedrawCountsNow().frames == before ? quiet + 1 : 0;
        }
    }

    ::Window ChildWindow() const
    {
        ::Window   tree_root = 0, tree_parent = 0, *children = nullptr;
        unsigned   count    = 0;
        const auto toplevel = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(top.Parent()));
        XQueryTree(display, toplevel, &tree_root, &tree_parent, &children, &count);
        const ::Window found = count > 0 ? children[0] : 0;
        if (children != nullptr)
        {
            XFree(children);
        }
        return found;
    }

    /** Whether the window on the server shows what a whole paint of the tree draws now at the window's scale, byte for
        byte in each color channel. */
    ::testing::AssertionResult ScreenIsAWholePaint() const
    {
        const RectI pixels = window::DevicePixels(root.LocalBounds(), scale);
        SkBitmap    whole;
        whole.allocPixels(SkImageInfo::MakeN32Premul(pixels.width(), pixels.height()));
        whole.eraseColor(SK_ColorTRANSPARENT);
        sk_sp<SkSurface> surface = SkSurfaces::WrapPixels(whole.info(), whole.getPixels(), whole.rowBytes());
        const RectI      all[]   = {root.LocalBounds()};
        window::PaintRectangles(*surface, const_cast<Plate &>(root), scale, all, false);
        XSync(display, False);
        XImage *screen = XGetImage(display, ChildWindow(), 0, 0, static_cast<unsigned>(pixels.width()),
                                   static_cast<unsigned>(pixels.height()), AllPlanes, ZPixmap);
        if (screen == nullptr)
        {
            return ::testing::AssertionFailure() << "the window could not be read";
        }
        for (int y = 0; y < pixels.height(); ++y)
        {
            for (int x = 0; x < pixels.width(); ++x)
            {
                const unsigned long got  = XGetPixel(screen, x, y) & 0xffffffUL;
                const unsigned long want = static_cast<unsigned long>(whole.getColor(x, y)) & 0xffffffUL;
                if (got != want)
                {
                    XDestroyImage(screen);
                    return ::testing::AssertionFailure()
                           << "pixel " << x << "," << y << " is " << std::hex << got << ", a whole paint's " << want;
                }
            }
        }
        XDestroyImage(screen);
        return ::testing::AssertionSuccess();
    }

    float                                scale;
    Plate                                root;
    Plate                                content;
    Lanes                                lanes;
    Plate                                toast;
    view::ZoomView                       zoom_view;
    test::TestHostWindow                 top;
    TurnedLoop                          *turns{nullptr};
    std::unique_ptr<window::ChildWindow> child;
    Display                             *display{nullptr};
};

/** A window scale, an interface zoom and a step that is a whole number of the window's pixels at both. */
struct MoveCase
{
    float scale;
    float zoom;
    int   step;
};

const MoveCase kMoveCases[] = {{1.0f, 1.0f, 3}, {1.5f, 1.0f, 2}, {1.0f, 1.5f, 2}, {1.25f, 1.5f, 8}, {2.0f, 1.0f, 1}};

std::string Named(const MoveCase &c)
{
    return "scale " + std::to_string(c.scale) + ", zoom " + std::to_string(c.zoom);
}

TEST(RedrawWindow, AMovedFrameOnTheScreenIsAWholePaintLeftAndRight)
{
    for (const MoveCase &c : kMoveCases)
    {
        MoveFixture f(c.scale, c.zoom);
        START_OR_RETURN(f);
        f.child->SetRedraw({window::Redraw::kRectangles, 0});
        f.Settle();
        const window::RedrawCounts start = f.child->RedrawCountsNow();
        for (int frame = 0; frame < 10; ++frame)
        {
            ASSERT_TRUE(f.lanes.Scroll(frame < 5 ? c.step : -c.step)) << Named(c);
            f.Settle();
            ASSERT_TRUE(f.ScreenIsAWholePaint()) << Named(c) << ", frame " << frame;
        }
        const window::RedrawCounts after = f.child->RedrawCountsNow();
        EXPECT_EQ(after.moves - start.moves, 10u) << Named(c);
        EXPECT_GT(after.moved_pixels, start.moved_pixels) << Named(c);
        const RectI window_pixels = window::DevicePixels(f.root.LocalBounds(), c.scale);
        EXPECT_LT(after.pixels - start.pixels,
                  10u * static_cast<std::uint64_t>(window_pixels.width() * window_pixels.height()) / 2u)
            << "strips, the playhead and the toast painted, not the lanes: " << Named(c);
    }
}

TEST(RedrawWindow, AMoveWithRequestsPendingIsAWholePaint)
{
    // A clip lit and the toast changed before the lanes move in the same frame: owed again where their pixels went,
    // and where they are.
    for (const MoveCase &c : {MoveCase{1.5f, 1.0f, 2}, MoveCase{1.0f, 1.5f, 2}, MoveCase{1.25f, 1.5f, 8}})
    {
        MoveFixture f(c.scale, c.zoom);
        START_OR_RETURN(f);
        f.child->SetRedraw({window::Redraw::kRectangles, 0});
        f.Settle();
        for (int frame = 0; frame < 4; ++frame)
        {
            f.lanes.lit = 3 + frame;
            f.lanes.Repaint(f.lanes.ClipPlace(2 + frame));
            f.lanes.Repaint(f.lanes.ClipPlace(3 + frame));
            f.toast.SetColorValue(0xffe0e0e0u - static_cast<std::uint32_t>(frame) * 0x101010u);
            f.toast.Repaint();
            ASSERT_TRUE(f.lanes.Scroll(frame % 2 == 0 ? c.step : -2 * c.step)) << Named(c);
            f.Settle();
            ASSERT_TRUE(f.ScreenIsAWholePaint()) << Named(c) << ", frame " << frame;
        }
    }
}

TEST(RedrawWindow, AMoveFollowedByAResizeIsAWholePaint)
{
    MoveFixture f(1.0f, 1.5f);
    START_OR_RETURN(f);
    f.child->SetRedraw({window::Redraw::kRectangles, 0});
    f.Settle();
    // A move owed and the window resized before it is painted: the move is let go, the window painted whole.
    window::RedrawCounts before = f.child->RedrawCountsNow();
    ASSERT_TRUE(f.lanes.Scroll(2));
    f.root.SetBounds({260, 170});
    f.child->SetScale(1.5f);
    f.scale = 1.5f;
    f.Settle();
    EXPECT_EQ(f.child->RedrawCountsNow().moves, before.moves) << "a whole paint moves nothing";
    ASSERT_TRUE(f.ScreenIsAWholePaint()) << "the move owed, then the resize";
    // A move painted, then a resize: the next frame is whole, and moves go on after it.
    before = f.child->RedrawCountsNow();
    ASSERT_TRUE(f.lanes.Scroll(4)) << "4 pixels of the lanes at 1.5 times 1.5 is 9 of the window's";
    f.Settle();
    EXPECT_EQ(f.child->RedrawCountsNow().moves, before.moves + 1);
    f.root.SetBounds({240, 160});
    f.child->SetScale(1.25f);
    f.scale = 1.25f;
    f.Settle();
    ASSERT_TRUE(f.ScreenIsAWholePaint()) << "the move painted, then the resize";
    ASSERT_TRUE(f.lanes.Scroll(-8)) << "8 pixels of the lanes at 1.5 times 1.25 is 15 of the window's";
    f.Settle();
    ASSERT_TRUE(f.ScreenIsAWholePaint()) << "a move after the resize";
}

TEST(RedrawWindow, AWindowNotAskedDeclinesAMoveAndPaintsAsBefore)
{
    MoveFixture f(1.0f, 1.0f);
    START_OR_RETURN(f);
    const window::RedrawCounts before = f.child->RedrawCountsNow();
    EXPECT_FALSE(f.lanes.Scroll(3)) << "a window keeping one rectangle declines, and the lanes paint";
    f.Settle();
    const window::RedrawCounts after = f.child->RedrawCountsNow();
    EXPECT_EQ(after.moves, 0u);
    EXPECT_EQ(after.frames - before.frames, 1u);
    ASSERT_TRUE(f.ScreenIsAWholePaint());
    f.child->SetRedraw({window::Redraw::kRectangles, 0});
    f.Settle();
    EXPECT_FALSE(f.lanes.MovePixels(f.lanes.LocalBounds(), gfx::PointF{0.5f, 0.0f})) << "half a pixel";
}

TEST(RedrawWindow, TheOwnCheckHoldsEachMovedFrameToAWholePaint)
{
    MoveFixture f(1.5f, 1.0f);
    START_OR_RETURN(f);
    f.child->SetRedraw({window::Redraw::kRectangles, 1});
    f.Settle();
    for (int frame = 0; frame < 6; ++frame)
    {
        ASSERT_TRUE(f.lanes.Scroll(frame < 3 ? 2 : -2));
        f.Settle();
    }
    const window::RedrawCounts counts = f.child->RedrawCountsNow();
    EXPECT_EQ(counts.moves, 6u);
    EXPECT_GE(counts.moved_checked_frames, 6u);
    EXPECT_EQ(counts.moved_unlike_frames, 0u) << "the raster's moved pixels are a whole paint's";
    EXPECT_EQ(counts.moved_most_levels, 0);
    EXPECT_EQ(counts.unasked_frames, 0u) << "the move counts as asked for";
}

TEST(RedrawWindow, TheOwnCheckCountsAMovedFrameUnlikeAWholePaint)
{
    // The lanes move without asking for the playhead, which stands: its old pixels go with the move and smear.
    MoveFixture f(1.0f, 1.0f);
    START_OR_RETURN(f);
    f.child->SetRedraw({window::Redraw::kRectangles, 1});
    f.Settle();
    ASSERT_TRUE(f.lanes.MovePixels(f.lanes.LocalBounds(), gfx::PointF{-6.0f, 0.0f}));
    f.lanes.scroll += 6;
    f.Settle();
    const window::RedrawCounts counts = f.child->RedrawCountsNow();
    EXPECT_GE(counts.moved_unlike_frames, 1u);
    EXPECT_GT(counts.moved_most_levels, 30);
    EXPECT_EQ(counts.last_moved_unlike, (RectI{3 + 7 + 57 - 6, 4 + 8, 8, 80}))
        << "from the playhead's last pixels, moved 6 left, to where it stands and was not painted";
}
} // namespace
