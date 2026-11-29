// The child window kept on a list of rectangles (window/Window.h SetRedraw, docs/window/redraw.md), on Linux, under
// xvfb-run: a window nobody has asked paints one bounding rectangle, as it always did, and the same pixels as a whole
// paint; asked for rectangles it paints the views that changed and nothing between them; the environment's word keeps
// it on one; an Expose paints the strip the server damaged and a show paints the whole window; and the window's own
// check counts what no view asked for. Colors are read through Skia's accessors, never as raw words.
#include <gtest/gtest.h>

#include <poll.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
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
        std::vector<pollfd> descriptors;
        for (const Watch &watch : watches_)
        {
            descriptors.push_back({watch.fd, POLLIN, 0});
        }
        poll(descriptors.data(), descriptors.size(), milliseconds);
        for (std::size_t i = 0; i < watches_.size(); ++i)
        {
            watches_[i].ready();
        }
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
} // namespace
