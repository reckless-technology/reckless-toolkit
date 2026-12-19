// The CPU raster put on screen through MIT-SHM (window/linux/SharedRaster.h, docs/window/shared-memory.md), on Linux,
// under xvfb-run, whose server offers the extension: the window's pixels read back from the server equal what a whole
// paint of the tree draws, through the shared segment and again with it forced off (RECKLESS_X_SHM=off, which is the
// XPutImage path); a resize makes the segment again with no stale pixels in it; the server has read the last put by the
// time its completion event is heard, which a segment drawn into earlier would spoil; the window waits for it before
// it draws into the segment again; and a segment the server cannot attach falls back with no error reaching anyone.
// And a frame of several rectangles reaches the window in one request, from the frame's pixmap (window/linux/
// FramePixmap.h), as the X server's DAMAGE extension reports it, so nothing that reads the window sees part of a frame.
#include <gtest/gtest.h>

#include <dlfcn.h>
#include <poll.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "include/core/SkBitmap.h"
#include "include/core/SkSurface.h"

#include "RegionPaint.h"
#include "TestHostWindow.h"
#include "View.h"
#include "Window.h"
#include "linux/FramePixmap.h"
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
        // xvfb-run's server resets when the last test's last connection closes, and refuses a connection made while it
        // does: a few tries a few milliseconds apart outlast the reset, where one try was skipped about once a run.
        for (int attempt = 0; attempt < 50 && display == nullptr; ++attempt)
        {
            display = XOpenDisplay(nullptr);
            if (display == nullptr && std::getenv("DISPLAY") != nullptr)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            else
            {
                break;
            }
        }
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

// ---- one copy a frame ----------------------------------------------------------------------------------------------

constexpr std::uint32_t kFirstTint      = 0x00a05030u; ///< the tint the window is drawn whole in first
constexpr std::uint32_t kThreePartsTint = 0x00305070u; ///< the tint three parts of it are painted again in

/** The DAMAGE extension, opened by name as the window opens libXpresent, so that the suite needs no header or library
    of it to build. The event is Xlib's XDamageNotifyEvent, as libXdamage converts it (X11/extensions/Xdamage.h). */
class DamageWatch
{
  public:
    /** A watch on `window`, every rectangle of every request that changes it reported as the server makes it.
        @param display  the suite's own connection
        @param window   the window to watch */
    DamageWatch(Display *display, ::Window window) : display_(display)
    {
        library_ = dlopen("libXdamage.so.1", RTLD_NOW | RTLD_LOCAL);
        if (library_ == nullptr)
        {
            return;
        }
        const auto query =
            reinterpret_cast<Bool (*)(Display *, int *, int *)>(dlsym(library_, "XDamageQueryExtension"));
        const auto make =
            reinterpret_cast<unsigned long (*)(Display *, Drawable, int)>(dlsym(library_, "XDamageCreate"));
        destroy_       = reinterpret_cast<void (*)(Display *, unsigned long)>(dlsym(library_, "XDamageDestroy"));
        int error_base = 0;
        if (query == nullptr || make == nullptr || destroy_ == nullptr || !query(display_, &event_base_, &error_base))
        {
            return;
        }
        damage_ = make(display_, window, kReportRawRectangles);
        XSync(display_, False);
        Drain();
    }

    ~DamageWatch()
    {
        if (damage_ != 0)
        {
            destroy_(display_, damage_);
            XSync(display_, False);
        }
        // Not closed: libXdamage has hooked the connection's close, which runs after the watch has gone.
    }

    DamageWatch(const DamageWatch &)            = delete;
    DamageWatch &operator=(const DamageWatch &) = delete;

    /** Whether the server offers DAMAGE and the watch is on.
        @return  true if it is */
    bool IsOn() const noexcept
    {
        return damage_ != 0;
    }

    /** The reports the server has made since the last call, each one request that changed the window: a report is its
        rectangles' events, the last of which says no more follow.
        @return  the number of reports, and the number of rectangles in them */
    std::pair<int, int> Drain()
    {
        XSync(display_, False);
        int reports = 0, rectangles = 0;
        while (XPending(display_) > 0)
        {
            XEvent event;
            XNextEvent(display_, &event);
            if (event.type == event_base_ + kDamageNotify)
            {
                ++rectangles;
                reports += reinterpret_cast<const DamageNotifyEvent &>(event).more ? 0 : 1;
            }
        }
        return {reports, rectangles};
    }

  private:
    static constexpr int kReportRawRectangles = 0; ///< XDamageReportRawRectangles
    static constexpr int kDamageNotify        = 0; ///< XDamageNotify, from the extension's first event

    /** Xlib's XDamageNotifyEvent, field for field. */
    struct DamageNotifyEvent
    {
        int           type;       ///< the extension's first event plus XDamageNotify
        unsigned long serial;     ///< the last request the server had processed
        Bool          send_event; ///< sent by a client with SendEvent
        Display      *display;    ///< the connection it came on
        Drawable      drawable;   ///< the drawable watched
        unsigned long damage;     ///< the watch it is for
        int           level;      ///< the report level the watch was made with
        Bool          more;       ///< more events of the same report follow
        Time          timestamp;  ///< the server's time
        XRectangle    area;       ///< the rectangle changed
        XRectangle    geometry;   ///< the drawable's geometry
    };

    Display *display_{nullptr};                          ///< the suite's connection
    void    *library_{nullptr};                          ///< libXdamage, opened by name and kept; null where absent
    void (*destroy_)(Display *, unsigned long){nullptr}; ///< XDamageDestroy
    unsigned long damage_{0};                            ///< the watch; 0 where there is none
    int           event_base_{0};                        ///< the extension's first event
};

/** The three parts of the window PaintThreeParts paints again, apart from one another. */
constexpr RectI kThreeParts[] = {{4, 4, 30, 20}, {120, 60, 40, 30}, {200, 130, 30, 20}};

/** The tree drawn in a new tint and three parts of the window, apart from one another, asked to be painted again in
    one frame on a list of rectangles.
    @param f  the started fixture, drawn whole in the tint before
    @return   the window's counts after that frame */
window::RedrawCounts PaintThreeParts(Fixture &f)
{
    f.root.SetTint(kThreePartsTint);
    for (const RectI &part : kThreeParts)
    {
        f.root.Repaint(part);
    }
    f.Settle();
    return f.child->RedrawCountsNow();
}

/** Whether the window shows the tree in the fixture's first tint with the three parts alone in the new one: what the
    window painted is on it, and nothing outside the three parts was touched.
    @param f    the fixture, after PaintThreeParts
    @param why  the first difference, where there is one
    @return     true if every pixel is as it should be */
bool ScreenIsThreePartsRepainted(Fixture &f, std::string &why)
{
    SkBitmap expected;
    expected.allocPixels(SkImageInfo::MakeN32Premul(kWidth, kHeight));
    expected.eraseColor(SK_ColorTRANSPARENT);
    sk_sp<SkSurface> surface = SkSurfaces::WrapPixels(expected.info(), expected.getPixels(), expected.rowBytes());
    const RectI      all[]   = {{kWidth, kHeight}};
    f.root.SetTint(kFirstTint);
    window::PaintRectangles(*surface, f.root, 1.0f, all, false);
    f.root.SetTint(kThreePartsTint);
    window::PaintRectangles(*surface, f.root, 1.0f, kThreeParts, false);
    XSync(f.display, False);
    XImage *screen = XGetImage(f.display, f.ChildWindow(), 0, 0, kWidth, kHeight, AllPlanes, ZPixmap);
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
            const unsigned long want = static_cast<unsigned long>(expected.getColor(x, y)) & 0xffffffUL;
            if (got != want)
            {
                is_same = false;
                why = "pixel " + std::to_string(x) + "," + std::to_string(y) + " is " + std::to_string(got) + ", not " +
                      std::to_string(want);
            }
        }
    }
    XDestroyImage(screen);
    return is_same;
}

TEST(FramePixmapWindow, AFrameOfSeveralRectanglesReachesTheWindowInOneRequest)
{
    Fixture f;
    START_OR_RETURN(f);
    ASSERT_EQ(f.child->SetRedraw({window::Redraw::kRectangles, 0}), window::Redraw::kRectangles);
    f.ShowTint(kFirstTint);
    DamageWatch watch(f.display, f.ChildWindow());
    if (!watch.IsOn())
    {
        GTEST_SKIP() << "no libXdamage.so.1, or the server offers no DAMAGE";
    }
    const window::RedrawCounts before = f.child->RedrawCountsNow();
    const window::RedrawCounts after  = PaintThreeParts(f);
    ASSERT_EQ(after.frames, before.frames + 1) << "the three parts were painted in one frame";
    EXPECT_EQ(after.rectangles, before.rectangles + 3) << "as three rectangles";
    EXPECT_EQ(after.one_copy_frames, before.one_copy_frames + 1);
    // The server reports a copy's damage as the box around its clip, so one report, of one rectangle or more.
    EXPECT_EQ(watch.Drain().first, 1) << "one request changed the window, not one a rectangle";
    std::string why;
    EXPECT_TRUE(ScreenIsThreePartsRepainted(f, why)) << why;
}

TEST(FramePixmapWindow, TheEnvironmentPutsEachRectangleOnTheWindowAsBefore)
{
    ScopedEnvironment off(window::kFrameCopyEnvironmentVariable, "off");
    Fixture           f;
    START_OR_RETURN(f);
    ASSERT_EQ(f.child->SetRedraw({window::Redraw::kRectangles, 0}), window::Redraw::kRectangles);
    f.ShowTint(kFirstTint);
    DamageWatch watch(f.display, f.ChildWindow());
    if (!watch.IsOn())
    {
        GTEST_SKIP() << "no libXdamage.so.1, or the server offers no DAMAGE";
    }
    const window::RedrawCounts before = f.child->RedrawCountsNow();
    const window::RedrawCounts after  = PaintThreeParts(f);
    ASSERT_EQ(after.frames, before.frames + 1);
    EXPECT_EQ(after.one_copy_frames, 0u) << "no frame was copied";
    EXPECT_EQ(watch.Drain().first, 3) << "each rectangle a request of its own, as the window put them before";
    std::string why;
    EXPECT_TRUE(ScreenIsThreePartsRepainted(f, why)) << why;
}

TEST(FramePixmapWindow, EveryFrameIsCopiedAndAResizeKeepsThePixelsWhole)
{
    for (const char *shared : {"on", "off"})
    {
        ScopedEnvironment segment(window::kSharedMemoryEnvironmentVariable, shared);
        Fixture           f;
        START_OR_RETURN(f);
        f.ShowTint(kFirstTint);
        std::string why;
        for (const float scale : {2.0f, 0.5f, 1.0f})
        {
            f.child->SetScale(scale);
            f.Settle();
            EXPECT_TRUE(f.ScreenIsAWholePaint(scale, why))
                << "shared memory " << shared << ", scale " << scale << ": " << why;
        }
        const window::RedrawCounts counts = f.child->RedrawCountsNow();
        EXPECT_EQ(counts.one_copy_frames, counts.frames) << "shared memory " << shared;
    }
}

TEST(FramePixmapPixmap, APixmapTheServerRefusesIsAnsweredFalseWithNoErrorReachingTheHandler)
{
    SegmentFixture f;
    if (f.display == nullptr)
    {
        GTEST_SKIP() << "no display";
    }
    counted_errors            = 0;
    const XErrorHandler saved = XSetErrorHandler(CountXError);
    window::FramePixmap frame;
    // Wider than any pixmap the server makes: it answers BadAlloc, as a server out of room would.
    EXPECT_FALSE(frame.Create(f.display, f.window, f.depth, 40000, kHeight));
    EXPECT_FALSE(frame.IsActive());
    EXPECT_EQ(frame.Target(f.window), f.window) << "the rectangles go on the window itself";
    XSync(f.display, False);
    EXPECT_EQ(counted_errors, 0) << "the refusal was caught";
    EXPECT_TRUE(frame.Create(f.display, f.window, f.depth, kWidth, kHeight)) << "the next try is not spoiled";
    EXPECT_NE(frame.Target(f.window), f.window);
    frame.Destroy();
    XSync(f.display, False);
    EXPECT_EQ(counted_errors, 0);
    XSetErrorHandler(saved);
    EXPECT_TRUE(window::IsFrameCopyForcedOff(std::optional<std::string>("off")));
    EXPECT_FALSE(window::IsFrameCopyForcedOff(std::optional<std::string>("on")));
    EXPECT_FALSE(window::IsFrameCopyForcedOff(std::nullopt));
}
} // namespace
