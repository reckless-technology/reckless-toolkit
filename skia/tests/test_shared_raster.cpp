// The CPU raster put on screen through MIT-SHM (window/linux/SharedRaster.h, docs/window/shared-memory.md), on Linux,
// under xvfb-run, whose server offers the extension: the window's pixels read back from the server equal what a whole
// paint of the tree draws, through the shared segment and again with it forced off (RECKLESS_X_SHM=off, which is the
// XPutImage path); a resize makes the segment again with no stale pixels in it; the server has read the last put by the
// time its completion event is heard, which a segment drawn into earlier would spoil; the window waits for it before
// it draws into the segment again; and a segment the server cannot attach falls back with no error reaching anyone.
#include <gtest/gtest.h>

#include <poll.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "include/core/SkBitmap.h"
#include "include/core/SkSurface.h"

#include "RegionPaint.h"
#include "TestHostWindow.h"
#include "View.h"
#include "Window.h"
#include "linux/SharedRaster.h"

// Xlib last: its macros (None, Bool, Status) would reach into the headers above.
#include <X11/Xlib.h>
#include <X11/Xutil.h>

namespace
{
using namespace reckless;
using gfx::Color;
using gfx::RectI;

constexpr int kWidth  = 240;
constexpr int kHeight = 160;

/** The run loop a plug-in's window is given, turned by the suite. */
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
        for (const Watch &watch : watches_)
        {
            watch.ready();
        }
        Tick();
    }

    /** The frame callback alone, with no event read: two of these in a row are two frames with nothing heard between.
     */
    void Tick()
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

/** A view of horizontal bands of different colors with a diagonal across them, which a put at a wrong offset or a stale
    row cannot match, and a tint that changes between frames. */
class Bands final : public view::View
{
  public:
    void SetTint(std::uint32_t tint)
    {
        tint_ = tint;
    }

    void Paint(gfx::Canvas &c) override
    {
        const int rows   = 16;
        const int width  = LocalBounds().width();
        const int height = LocalBounds().height();
        for (int band = 0; band < rows; ++band)
        {
            const std::uint32_t red   = (static_cast<std::uint32_t>(band) * 16u + (tint_ & 0xffu)) & 0xffu;
            const std::uint32_t green = (static_cast<std::uint32_t>(255 - band * 15) ^ ((tint_ >> 8) & 0xffu)) & 0xffu;
            const std::uint32_t blue  = (tint_ >> 16) & 0xffu;
            c.SetColor(Color(0xff000000u | (red << 16) | (green << 8) | blue));
            c.FillRect(RectI{0, band * height / rows, width, height / rows + 1});
        }
        c.SetColor(Color(0xffffffffu));
        for (int step = 0; step < width; step += 3)
        {
            c.FillRect(RectI{step, step * height / width, 2, 2});
        }
    }

  private:
    std::uint32_t tint_{0x00402010u};
};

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

    ScopedEnvironment(const ScopedEnvironment &)            = delete;
    ScopedEnvironment &operator=(const ScopedEnvironment &) = delete;

  private:
    const char *name_;
};

/** The window's own X errors counted, to say that nothing a fallback does reaches a handler. */
int counted_errors = 0;

int CountXError(Display *, XErrorEvent *)
{
    ++counted_errors;
    return 0;
}

/** A test's start: skipped where there is no display, failed where the run promises one. A macro, because a skip leaves
    the test's own function. */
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

/** An app's window with one view of bands filling it. */
class Fixture
{
  public:
    Fixture() : top(kWidth, kHeight)
    {
        root.SetBounds({kWidth, kHeight});
    }

    ~Fixture()
    {
        child.reset();
        if (display != nullptr)
        {
            XCloseDisplay(display);
        }
    }

    /** The window made and shown and drawn once.
        @return false where it could not be */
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

    /** Draw the tree with `tint` and let the window put it on screen. */
    void ShowTint(std::uint32_t tint)
    {
        root.SetTint(tint);
        root.Repaint();
        Settle();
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

    /** Whether the window on the screen shows what a whole paint of the tree draws now at `scale`, pixel for pixel.
        @param scale  the window's scale
        @param why    the first difference, where there is one */
    bool ScreenIsAWholePaint(float scale, std::string &why) const
    {
        const int pixel_width  = static_cast<int>(kWidth * scale);
        const int pixel_height = static_cast<int>(kHeight * scale);
        SkBitmap  whole;
        whole.allocPixels(SkImageInfo::MakeN32Premul(pixel_width, pixel_height));
        whole.eraseColor(SK_ColorTRANSPARENT);
        sk_sp<SkSurface> surface = SkSurfaces::WrapPixels(whole.info(), whole.getPixels(), whole.rowBytes());
        const RectI      all[]   = {{kWidth, kHeight}};
        window::PaintRectangles(*surface, const_cast<Bands &>(root), scale, all, false);
        XSync(display, False);
        // The host's window is not resized with the scale, so what shows is the part of the child inside it.
        const int shown_width  = std::min(pixel_width, kWidth);
        const int shown_height = std::min(pixel_height, kHeight);
        XImage   *screen       = XGetImage(display, ChildWindow(), 0, 0, static_cast<unsigned>(shown_width),
                                           static_cast<unsigned>(shown_height), AllPlanes, ZPixmap);
        if (screen == nullptr)
        {
            why = "the window could not be read";
            return false;
        }
        bool is_same = true;
        for (int y = 0; y < shown_height && is_same; ++y)
        {
            for (int x = 0; x < shown_width && is_same; ++x)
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

    Bands                                root;
    test::TestHostWindow                 top;
    TurnedLoop                          *turns{nullptr};
    std::unique_ptr<window::ChildWindow> child;
    Display                             *display{nullptr};
};

// ---- the window put through shared memory --------------------------------------------------------------------------

TEST(SharedRasterWindow, TheWindowShowsTheRasterThroughTheSegmentPixelForPixel)
{
    Fixture f;
    START_OR_RETURN(f);
    f.ShowTint(0x00a05030u);
    const window::RedrawCounts counts = f.child->RedrawCountsNow();
    EXPECT_GT(counts.frames, 0u);
    EXPECT_EQ(counts.shared_memory_frames, counts.frames) << "every frame went through the segment";
    std::string why;
    EXPECT_TRUE(f.ScreenIsAWholePaint(1.0f, why)) << why;
}

TEST(SharedRasterWindow, TheEnvironmentKeepsXPutImageAndTheWindowShowsTheSamePixels)
{
    ScopedEnvironment off(window::kSharedMemoryEnvironmentVariable, "off");
    Fixture           f;
    START_OR_RETURN(f);
    f.ShowTint(0x00a05030u);
    const window::RedrawCounts counts = f.child->RedrawCountsNow();
    EXPECT_GT(counts.frames, 0u);
    EXPECT_EQ(counts.shared_memory_frames, 0u) << "no frame went through a segment";
    EXPECT_EQ(counts.completion_waits, 0u);
    std::string why;
    EXPECT_TRUE(f.ScreenIsAWholePaint(1.0f, why)) << why;
}

TEST(SharedRasterWindow, AResizeMakesTheSegmentAgainAndNoStalePixelIsShown)
{
    Fixture f;
    START_OR_RETURN(f);
    f.ShowTint(0x00a05030u);
    std::string why;
    for (const float scale : {2.0f, 0.5f, 1.5f, 1.0f})
    {
        const std::uint64_t before = f.child->RedrawCountsNow().shared_memory_frames;
        f.child->SetScale(scale);
        f.Settle(); // nothing but the resize asks the window to paint: what it shows is what it painted by itself
        EXPECT_GT(f.child->RedrawCountsNow().shared_memory_frames, before) << "at scale " << scale;
        EXPECT_TRUE(f.ScreenIsAWholePaint(scale, why)) << "at scale " << scale << ": " << why;
    }
}

TEST(SharedRasterWindow, AFrameDrawnAfterAFrameWithNothingHeardBetweenWaitsForTheServerToReadTheLast)
{
    Fixture f;
    START_OR_RETURN(f);
    const std::uint64_t waits_before = f.child->RedrawCountsNow().completion_waits;
    // Two frames with no event read between them: the second finds the first's completion unheard.
    for (std::uint32_t frame = 0; frame < 20; ++frame)
    {
        f.root.SetTint(0x00201000u + frame * 0x00010305u);
        f.root.Repaint();
        f.turns->Tick();
    }
    EXPECT_GT(f.child->RedrawCountsNow().completion_waits, waits_before) << "a frame went on without the wait";
    f.Settle();
    std::string why;
    EXPECT_TRUE(f.ScreenIsAWholePaint(1.0f, why)) << why;
}

// ---- the segment itself --------------------------------------------------------------------------------------------

/** A display of the suite's own, a window on it and a graphics context, for the segment on its own. */
class SegmentFixture
{
  public:
    SegmentFixture()
    {
        display = XOpenDisplay(nullptr);
        if (display == nullptr)
        {
            return;
        }
        const int screen = DefaultScreen(display);
        visual           = DefaultVisual(display, screen);
        depth            = DefaultDepth(display, screen);
        XSetWindowAttributes attributes{};
        attributes.colormap = XCreateColormap(display, RootWindow(display, screen), visual, AllocNone);
        window = XCreateWindow(display, RootWindow(display, screen), 0, 0, kWidth, kHeight, 0, depth, InputOutput,
                               visual, CWColormap, &attributes);
        XMapWindow(display, window);
        context = XCreateGC(display, window, 0, nullptr);
        XSync(display, False);
    }

    ~SegmentFixture()
    {
        if (display != nullptr)
        {
            XFreeGC(display, context);
            XDestroyWindow(display, window);
            XCloseDisplay(display);
        }
    }

    /** The pixel (0, 0) of the window, as the server holds it. */
    unsigned long ServerPixel()
    {
        XImage *image = XGetImage(display, window, 0, 0, 1, 1, AllPlanes, ZPixmap);
        if (image == nullptr)
        {
            return 0xdeadbeefUL;
        }
        const unsigned long pixel = XGetPixel(image, 0, 0) & 0xffffffUL;
        XDestroyImage(image);
        return pixel;
    }

    Display *display{nullptr};
    Visual  *visual{nullptr};
    int      depth{0};
    ::Window window{0};
    GC       context{};
};

TEST(SharedRasterSegment, TheServerHasReadTheLastPutWhenItsCompletionIsHeard)
{
    SegmentFixture f;
    if (f.display == nullptr)
    {
        GTEST_SKIP() << "no display";
    }
    window::SharedRaster raster;
    ASSERT_TRUE(raster.Create(f.display, f.visual, f.depth, kWidth, kHeight)) << "the server offers MIT-SHM";
    std::uint32_t *pixels = raster.Pixels();
    for (int i = 0; i < kWidth * kHeight; ++i)
    {
        pixels[i] = 0xff112233u;
    }
    raster.Put(f.window, f.context, 0, 0, kWidth, kHeight, true);
    EXPECT_TRUE(raster.IsPutPending());
    // Nothing is flushed yet: the request is in Xlib's buffer, and the server reads the segment when it reaches it.
    // The wait flushes and returns once the server says it has read; what is drawn in the segment after it must not be
    // on the screen.
    EXPECT_TRUE(raster.WaitForCompletion()) << "the completion had not been heard";
    EXPECT_FALSE(raster.IsPutPending());
    EXPECT_FALSE(raster.WaitForCompletion()) << "and is not waited for twice";
    for (int i = 0; i < kWidth * kHeight; ++i)
    {
        pixels[i] = 0xff445566u;
    }
    EXPECT_EQ(f.ServerPixel(), 0x112233UL) << "the server read the segment before the wait returned";
}

TEST(SharedRasterSegment, ASegmentTheServerCannotAttachIsRefusedWithNoErrorReachingTheHandlerAndThenOneIsMade)
{
    SegmentFixture f;
    if (f.display == nullptr)
    {
        GTEST_SKIP() << "no display";
    }
    counted_errors             = 0;
    const XErrorHandler  saved = XSetErrorHandler(CountXError);
    window::SharedRaster raster;
    // A segment the server is given no way to find, so its attach is refused (BadAccess) as it would be by a server
    // that may not read it.
    EXPECT_FALSE(raster.Create(f.display, f.visual, f.depth, kWidth, kHeight, true));
    EXPECT_FALSE(raster.IsActive());
    XSync(f.display, False);
    EXPECT_EQ(counted_errors, 0) << "the attach's error was caught";
    EXPECT_TRUE(raster.Create(f.display, f.visual, f.depth, kWidth, kHeight)) << "the next try is not spoiled";
    XSetErrorHandler(saved);
}

TEST(SharedRasterSegment, OnlyTheMachinesOwnDisplayIsTrustedToReadTheSegmentAndTheEnvironmentTurnsItOff)
{
    EXPECT_TRUE(window::IsLocalDisplayName(":0"));
    EXPECT_TRUE(window::IsLocalDisplayName(":99.0"));
    EXPECT_TRUE(window::IsLocalDisplayName("unix:0"));
    EXPECT_FALSE(window::IsLocalDisplayName("somehost:0"));
    EXPECT_FALSE(window::IsLocalDisplayName("localhost:10.0"));
    EXPECT_FALSE(window::IsLocalDisplayName(nullptr));
    EXPECT_TRUE(window::IsSharedMemoryForcedOff(std::optional<std::string>("off")));
    EXPECT_FALSE(window::IsSharedMemoryForcedOff(std::optional<std::string>("on")));
    EXPECT_FALSE(window::IsSharedMemoryForcedOff(std::nullopt));
}
} // namespace
