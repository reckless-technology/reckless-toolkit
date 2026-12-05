// The child window kept on a list of rectangles (window/Window.h SetRedraw, docs/window/redraw.md), on Windows: a
// window nobody has asked paints one bounding rectangle, the update region's, as it always did, and the same pixels as
// a whole paint; asked for rectangles it paints the views that changed and nothing between them; the environment's word
// keeps it on one; a part invalidated from outside the list (damage from the system) is painted with it, and a window
// restored from the taskbar is painted whole; and the window's own check counts what no view asked for. The window's
// pixels are read back through GDI from its own device context, which is what SetDIBitsToDevice drew; where they cannot
// be read here that check is said and left out, and where nothing is painted at all (a window station that shows
// nothing) each case skips, unless the run requires a window. Linux's half is test_redraw_window.cpp.
#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "include/core/SkBitmap.h"
#include "include/core/SkSurface.h"

#include "RegionPaint.h"
#include "TestHostWindow.h"
#include "View.h"
#include "Window.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace
{
using namespace reckless;
using gfx::Color;
using gfx::RectI;

constexpr std::uint32_t kGround = 0xff204060u;
constexpr int           kWidth  = 240;
constexpr int           kHeight = 160;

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

/** The thread's messages run until `is_done` says so, for `milliseconds` at most.
    @param is_done       asked after each batch
    @param milliseconds  the most to run them for
    @return              what `is_done` says at the end */
bool RunUntil(const std::function<bool()> &is_done, int milliseconds = 1500)
{
    const ULONGLONG until = GetTickCount64() + static_cast<ULONGLONG>(milliseconds);
    MSG             message{};
    while (!is_done() && GetTickCount64() < until)
    {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return is_done();
}

/** A test's start: the window made and drawn once, failed where it could not be made or where the run promises a
    window and nothing was painted, skipped where nothing was painted at all. A macro, because a skip leaves the test's
    own function. */
#define START_OR_RETURN(fixture)                                                           \
    do                                                                                     \
    {                                                                                      \
        if (!(fixture).Start())                                                            \
        {                                                                                  \
            if ((fixture).child == nullptr)                                                \
            {                                                                              \
                FAIL() << "the window was not made";                                       \
            }                                                                              \
            if (test::WindowRequired())                                                    \
            {                                                                              \
                FAIL() << "the run promises a window and nothing was painted";             \
            }                                                                              \
            GTEST_SKIP() << "nothing painted at all: a window station that shows nothing"; \
        }                                                                                  \
    } while (false)

/** An app's window, with two small views far apart, in a borderless window of the suite's own that never takes the
    focus. */
class Fixture
{
  public:
    Fixture() : root(kGround), a(0xff804020u), b(0xff208040u)
    {
        root.SetBounds({kWidth, kHeight});
        a.SetBounds({10, 10, 40, 20});
        b.SetBounds({180, 120, 40, 20});
        root.AddChild(a);
        root.AddChild(b);
    }

    ~Fixture()
    {
        child.reset(); // before the window it sits in
        if (top != nullptr)
        {
            DestroyWindow(top);
        }
    }

    Fixture(const Fixture &)            = delete;
    Fixture &operator=(const Fixture &) = delete;

    /** The window made and shown, and drawn once; false where it was not made or nothing was painted. Whether its
        pixels can be read back is learned here, from that first whole paint. */
    bool Start()
    {
        top = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 100, 100, kWidth, kHeight,
                              nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (top == nullptr)
        {
            return false;
        }
        ShowWindow(top, SW_SHOWNOACTIVATE);
        child = window::CreateChildWindow(top, root, kWidth, kHeight, 1.0f);
        if (child == nullptr)
        {
            return false;
        }
        if (!RunUntil([&] { return child->RedrawCountsNow().frames > 0; }))
        {
            return false;
        }
        Settle();
        std::string why;
        can_read = WindowIsAWholePaint(why);
        if (!can_read)
        {
            std::printf("[ redraw window ] the window's pixels are not read back here (%s): the counts are held, the "
                        "pixels not\n",
                        why.c_str());
            std::fflush(stdout);
        }
        return true;
    }

    /** Messages run until nothing more is painted for a while. */
    void Settle()
    {
        for (int quiet = 0; quiet < 15;)
        {
            const auto before = child->RedrawCountsNow().frames;
            RunUntil([] { return false; }, 10);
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

    /** @return the child window's own handle, the one window inside the suite's */
    HWND ChildHandle() const
    {
        return GetWindow(top, GW_CHILD);
    }

    /** Whether the window's pixels, read from its own device context, are what a whole paint of the tree draws now,
        pixel for pixel. */
    bool WindowIsAWholePaint(std::string &why)
    {
        SkBitmap whole;
        whole.allocPixels(SkImageInfo::MakeN32Premul(kWidth, kHeight));
        whole.eraseColor(SK_ColorTRANSPARENT);
        sk_sp<SkSurface> surface = SkSurfaces::WrapPixels(whole.info(), whole.getPixels(), whole.rowBytes());
        const RectI      all[]   = {{kWidth, kHeight}};
        window::PaintRectangles(*surface, root, 1.0f, all, false);

        const HWND handle    = ChildHandle();
        HDC        window_dc = GetDC(handle);
        if (window_dc == nullptr)
        {
            why = "no device context";
            return false;
        }
        BITMAPINFO info{};
        info.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth       = kWidth;
        info.bmiHeader.biHeight      = -kHeight; // top-down
        info.bmiHeader.biPlanes      = 1;
        info.bmiHeader.biBitCount    = 32;
        info.bmiHeader.biCompression = BI_RGB;
        void         *bits           = nullptr;
        const HBITMAP section        = CreateDIBSection(window_dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
        const HDC     memory         = CreateCompatibleDC(window_dc);
        bool          is_read        = false;
        if (section != nullptr && memory != nullptr && bits != nullptr)
        {
            const HGDIOBJ was = SelectObject(memory, section);
            is_read           = BitBlt(memory, 0, 0, kWidth, kHeight, window_dc, 0, 0, SRCCOPY) != FALSE;
            GdiFlush();
            SelectObject(memory, was);
        }
        bool is_same = is_read;
        if (!is_read)
        {
            why = "the window's device context could not be copied";
        }
        const auto *read = static_cast<const std::uint32_t *>(bits);
        for (int y = 0; y < kHeight && is_same; ++y)
        {
            for (int x = 0; x < kWidth && is_same; ++x)
            {
                const std::uint32_t got  = read[y * kWidth + x] & 0xffffffu;
                const std::uint32_t want = static_cast<std::uint32_t>(whole.getColor(x, y)) & 0xffffffu;
                if (got != want)
                {
                    is_same = false;
                    why     = "pixel " + std::to_string(x) + "," + std::to_string(y) + " is " + std::to_string(got) +
                              ", a whole paint's " + std::to_string(want);
                }
            }
        }
        if (memory != nullptr)
        {
            DeleteDC(memory);
        }
        if (section != nullptr)
        {
            DeleteObject(section);
        }
        ReleaseDC(handle, window_dc);
        return is_same;
    }

    /** That the window shows a whole paint, where its pixels can be read here. */
    void ExpectAWholePaint()
    {
        if (!can_read)
        {
            return;
        }
        std::string why;
        EXPECT_TRUE(WindowIsAWholePaint(why)) << why;
    }

    Plate                                root;
    Plate                                a;
    Plate                                b;
    HWND                                 top{nullptr};
    std::unique_ptr<window::ChildWindow> child;
    bool                                 can_read{false}; ///< the window's first whole paint was read back as one
};

/** The two views changed, as an app's frame does. */
void ChangeBoth(Fixture &f, std::uint32_t a_color, std::uint32_t b_color)
{
    f.a.SetColorValue(a_color);
    f.b.SetColorValue(b_color);
    f.a.Repaint();
    f.b.Repaint();
}

/** Sets an environment variable for a scope, and takes it away after. */
class ScopedEnvironment
{
  public:
    ScopedEnvironment(const char *name, const char *value) : name_(name)
    {
        _putenv_s(name, value);
    }

    ~ScopedEnvironment()
    {
        _putenv_s(name_, "");
    }

    ScopedEnvironment(const ScopedEnvironment &)            = delete;
    ScopedEnvironment &operator=(const ScopedEnvironment &) = delete;

  private:
    const char *name_;
};

// ---- a window not asked ---------------------------------------------------------------------------------------------

TEST(RedrawWindow, AWindowNotAskedPaintsOneBoundingRectangleAsItAlwaysDid)
{
    Fixture f;
    START_OR_RETURN(f);
    const auto counts = f.Step([&] { ChangeBoth(f, 0xffc08040u, 0xff40c080u); });
    EXPECT_EQ(counts.frames, 1u);
    EXPECT_EQ(counts.rectangles, 1u) << "one rectangle round the two";
    EXPECT_EQ(counts.pixels, 210u * 130u) << "their bounding box: (10,10) to (220,140)";
    f.ExpectAWholePaint();
    EXPECT_EQ(f.child->SetRedraw({}), window::Redraw::kBoundingRectangle) << "asking for what it does changes nothing";
}

// ---- a window asked -------------------------------------------------------------------------------------------------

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
    f.ExpectAWholePaint();

    EXPECT_EQ(f.child->SetRedraw({}), window::Redraw::kBoundingRectangle);
    f.Settle();
    const auto back = f.Step([&] { ChangeBoth(f, 0xff804020u, 0xff208040u); });
    EXPECT_EQ(back.rectangles, 1u) << "back to one rectangle";
    EXPECT_EQ(back.pixels, 210u * 130u);
    f.ExpectAWholePaint();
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

// ---- damage from the system and a show ------------------------------------------------------------------------------

TEST(RedrawWindow, APartInvalidatedFromOutsideTheListIsPainted)
{
    Fixture f;
    START_OR_RETURN(f);
    f.child->SetRedraw({window::Redraw::kRectangles, 0});
    f.Settle();
    const auto counts = f.Step([&] {
        const RECT strip{0, 60, kWidth, 70};
        RedrawWindow(f.ChildHandle(), &strip, nullptr, RDW_INVALIDATE); // as the system damages a window
    });
    EXPECT_EQ(counts.frames, 1u);
    EXPECT_EQ(counts.rectangles, 1u);
    EXPECT_EQ(counts.pixels, static_cast<std::uint64_t>(kWidth * 10)) << "that strip, no more";
}

TEST(RedrawWindow, AWindowMinimizedChangedAndRestoredIsPaintedWhole)
{
    Fixture f;
    START_OR_RETURN(f);
    // A child window is not told its top-level was minimized: it reads that at its frame ticks, as an app's window has
    // them (docs/window/hidden-windows.md), so it is given a frame callback that paints nothing.
    f.child->SetFrameCallback([] {});
    f.child->SetRedraw({window::Redraw::kRectangles, 0});
    f.Settle();
    ShowWindow(f.top, SW_SHOWMINNOACTIVE);
    if (!RunUntil([&] { return !f.child->IsVisibleOnScreen(); }))
    {
        const bool is_iconic = IsIconic(f.top) != FALSE;
        ShowWindow(f.top, SW_SHOWNOACTIVATE);
        GTEST_SKIP() << "the window did not go from the screen as it was minimized here (the top-level "
                     << (is_iconic ? "is" : "is not") << " iconic)";
    }
    f.Settle();
    const window::RedrawCounts before = f.child->RedrawCountsNow();
    f.a.SetColorValue(0xffc08040u);
    f.a.Repaint();
    f.Settle();
    EXPECT_EQ(f.child->RedrawCountsNow().frames, before.frames) << "nothing painted while minimized";
    ShowWindow(f.top, SW_SHOWNOACTIVATE);
    ASSERT_TRUE(RunUntil([&] { return f.child->RedrawCountsNow().frames > before.frames; }));
    const window::RedrawCounts first = f.child->RedrawCountsNow();
    EXPECT_GE(first.pixels - before.pixels, static_cast<std::uint64_t>(kWidth * kHeight))
        << "the window is painted whole as it shows, not only the view asked for while it was minimized";
    f.Settle();
    f.ExpectAWholePaint();
}

// ---- the window's own check -----------------------------------------------------------------------------------------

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
