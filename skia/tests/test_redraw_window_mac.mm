// The child window kept on a list of rectangles (window/Window.h SetRedraw, docs/window/redraw.md), on macOS: a window
// nobody has asked paints one bounding rectangle, as it always did; asked for rectangles it paints the views that
// changed and nothing between them; the environment's word keeps it on one; damage from the system and a show paint
// enough; and the window's own check counts what no view asked for. Colors are read through Skia's accessors.
//
// Every case runs twice, under two suite names (the rows of reckless-technology/reckless-toolkit#123 on this
// platform):
//   - `RedrawWindowMacOffscreen`: the child window's view sits in a view that is in no window, so nothing is ever put
//     on a screen; the test stands in for AppKit and asks the view to draw the rectangle AppKit would hand it
//     (`cacheDisplayInRect:toBitmapImageRep:`, which calls `drawRect:`). It is in the plain `ctest --preset release`.
//   - `RedrawWindowMacOnScreen`: a window of the platform's own, ordered in on the display, AppKit doing the asking.
//     It takes the focus, so it is a window suite (`ctest --preset windows`).
#import <AppKit/AppKit.h>
#include <mach/mach.h>
#include <pthread.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "include/core/SkBitmap.h"
#include "include/core/SkSurface.h"

#include "RegionPaint.h"
#include "TestHostWindow.h"
#include "View.h"
#include "Window.h"

namespace
{
using namespace reckless;
using gfx::Color;
using gfx::RectI;

constexpr std::uint32_t kGround = 0xff204060u;
constexpr int           kWidth  = 240;
constexpr int           kHeight = 160;

/** The rectangle AppKit hands `drawRect:` for the two views changed together: the bounding box of the two requests. */
constexpr RectI kBothViews{10, 10, 210, 130};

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

/** An app's window, with two small views far apart, either in a view with no window (and the test as AppKit) or in a
    window on the display (and AppKit as itself). */
class Fixture
{
  public:
    explicit Fixture(bool is_on_screen) : is_on_screen_(is_on_screen), root(kGround), a(0xff804020u), b(0xff208040u)
    {
        root.SetBounds({kWidth, kHeight});
        a.SetBounds({10, 10, 40, 20});
        b.SetBounds({180, 120, 40, 20});
        root.AddChild(a);
        root.AddChild(b);
        if (is_on_screen_)
        {
            top = std::make_unique<test::TestHostWindow>(kWidth, kHeight);
        }
        else
        {
            parent = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, kWidth, kHeight)];
        }
    }

    ~Fixture()
    {
        child.reset();
    }

    /** The window made and drawn once; false where it could not be (a test on screen with no display skips, or fails
        where the run promises a window). */
    bool Start()
    {
        if (is_on_screen_ && !top->Valid())
        {
            if (test::WindowRequired())
            {
                ADD_FAILURE() << "the run promises a window and there is none";
            }
            return false;
        }
        void *handle = is_on_screen_ ? top->Parent() : (__bridge void *)parent;
        child        = window::CreateChildWindow(handle, root, kWidth, kHeight, 1.0f, nullptr);
        EXPECT_NE(child, nullptr);
        if (child == nullptr)
        {
            return false;
        }
        if (is_on_screen_)
        {
            top->Show(true);
            EXPECT_TRUE(TurnUntil([&] { return child->IsVisibleOnScreen() && child->RedrawCountsNow().frames > 0; }))
                << "drawn once as it shows";
            Settle();
        }
        else
        {
            child->SetDrawsWhileHidden(true); // nobody can see it: it is asked to draw all the same
            Display({kWidth, kHeight});
        }
        return true;
    }

    /** Raster pixels to a point: the window's screen's, or 2 where there is no window to ask.
        @return  the scale */
    double Backing() const
    {
        const CGFloat screens = [[ChildView() window] backingScaleFactor];
        return screens > 0 ? screens : 2.0;
    }

    /** The view the child window is. */
    NSView *ChildView() const
    {
        NSView *host = is_on_screen_ ? (__bridge NSView *)top->Parent() : parent;
        return host.subviews.firstObject;
    }

    /** AppKit's own stand-in: the view asked to draw `rectangle`, in points, through `drawRect:`, as AppKit asks it
        with the one rectangle it makes of what was marked. Where the window is on a screen AppKit is the one asking,
        and nothing is done.
        @param rectangle  the rectangle handed to `drawRect:` */
    void Display(RectI rectangle)
    {
        if (is_on_screen_)
        {
            return;
        }
        NSView      *view  = ChildView();
        const NSRect asked = NSMakeRect(rectangle.x(), rectangle.y(), rectangle.width(), rectangle.height());
        // `drawRect:` called once with the rectangle, into a bitmap of the whole view at the backing scale and in the
        // view's own top-down coordinates (it is flipped), as AppKit calls it. AppKit's own displayRect: draws a view
        // with no window more than once, and what is counted is one draw.
        const int         scale    = static_cast<int>(Backing());
        NSBitmapImageRep *picture  = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nullptr
                                                                             pixelsWide:kWidth * scale
                                                                             pixelsHigh:kHeight * scale
                                                                          bitsPerSample:8
                                                                        samplesPerPixel:4
                                                                               hasAlpha:YES
                                                                               isPlanar:NO
                                                                         colorSpaceName:NSCalibratedRGBColorSpace
                                                                            bytesPerRow:0
                                                                           bitsPerPixel:32];
        picture.size               = NSMakeSize(kWidth, kHeight);
        NSGraphicsContext *context = [NSGraphicsContext graphicsContextWithBitmapImageRep:picture];
        [NSGraphicsContext saveGraphicsState];
        [NSGraphicsContext setCurrentContext:context];
        CGContextTranslateCTM(context.CGContext, 0, kHeight);
        CGContextScaleCTM(context.CGContext, 1.0, -1.0);
        [view drawRect:asked];
        [context flushGraphics];
        [NSGraphicsContext restoreGraphicsState];
        last_picture_ = picture;
        last_asked_   = rectangle;
    }

    /** Turn the run loop until `done`, for a second at most (a window on screen only). */
    bool TurnUntil(const std::function<bool()> &done)
    {
        for (int i = 0; i < 300 && !done(); ++i)
        {
            Turn();
        }
        return done();
    }

    /** Turn until nothing more is painted for a while (a window on screen only). */
    void Settle()
    {
        if (!is_on_screen_)
        {
            return;
        }
        for (int quiet = 0; quiet < 15;)
        {
            const auto before = child->RedrawCountsNow().frames;
            Turn();
            quiet = child->RedrawCountsNow().frames == before ? quiet + 1 : 0;
        }
    }

    /** What `action` made the window paint: the counts after it less those before. The action changes what it will,
        and `asked` is the rectangle AppKit then hands `drawRect:`.
        @param action  what changes
        @param asked   the rectangle AppKit hands over, where this is the stand-in */
    window::RedrawCounts Step(const std::function<void()> &action, RectI asked)
    {
        const window::RedrawCounts before = child->RedrawCountsNow();
        action();
        Display(asked);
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

    /** The window's pixels in `rectangle` of design pixels, as the counts count them.
        @param rectangle  a rectangle of design pixels at the scale of 1 this window is made at */
    std::uint64_t Pixels(RectI rectangle) const
    {
        const double backing = Backing();
        return static_cast<std::uint64_t>(rectangle.width() * backing) *
               static_cast<std::uint64_t>(rectangle.height() * backing);
    }

    /** Whether what the last Display drew into the picture is what a whole paint of the tree draws there, to a few
        levels of 255 (the picture is colour-managed). True where there is no stand-in, as nothing is read there. */
    bool LastDisplayIsAWholePaint(std::string &why) const
    {
        if (is_on_screen_ || last_picture_ == nil)
        {
            return true;
        }
        const int backing = static_cast<int>(Backing());
        SkBitmap  whole;
        whole.allocPixels(SkImageInfo::MakeN32Premul(kWidth * backing, kHeight * backing));
        whole.eraseColor(SK_ColorTRANSPARENT);
        sk_sp<SkSurface> surface = SkSurfaces::WrapPixels(whole.info(), whole.getPixels(), whole.rowBytes());
        const RectI      all[]   = {{kWidth, kHeight}};
        window::PaintRectangles(*surface, const_cast<Plate &>(root), static_cast<float>(backing), all, false);
        NSBitmapImageRep *picture = last_picture_;
        if (picture.samplesPerPixel < 3)
        {
            why = "the picture has no colors";
            return false;
        }
        // The picture is of the whole view, drawn only inside the asked rectangle, at the backing scale.
        const auto close = [](double got_value, int want_value) {
            return std::abs(got_value * 255.0 - want_value) <= 3.0;
        };
        for (int y = last_asked_.y() * backing; y < last_asked_.bottom() * backing; ++y)
        {
            for (int x = last_asked_.x() * backing; x < last_asked_.right() * backing; ++x)
            {
                NSColor      *got  = [[picture colorAtX:x y:y] colorUsingColorSpace:NSColorSpace.sRGBColorSpace];
                const SkColor want = whole.getColor(x, y);
                if (!close(got.redComponent, static_cast<int>(SkColorGetR(want))) ||
                    !close(got.greenComponent, static_cast<int>(SkColorGetG(want))) ||
                    !close(got.blueComponent, static_cast<int>(SkColorGetB(want))))
                {
                    why = "pixel " + std::to_string(x) + "," + std::to_string(y) + " is not a whole paint's";
                    return false;
                }
            }
        }
        return true;
    }

    /** The window hidden and shown again, as an owner's window is by its host: put off the screen and on it where
        there is a screen, and the opt-in to draw while hidden taken away and given back where there is none.
        @param is_shown  whether it shows */
    void Show(bool is_shown)
    {
        if (is_on_screen_)
        {
            top->Show(is_shown);
        }
        else
        {
            child->SetDrawsWhileHidden(is_shown);
        }
    }

    /** Damage the system makes: `rectangle` of the view to be drawn, which no view asked for.
        @param rectangle  the rectangle, in points */
    void Damage(RectI rectangle)
    {
        if (is_on_screen_)
        {
            [ChildView()
                setNeedsDisplayInRect:NSMakeRect(rectangle.x(), rectangle.y(), rectangle.width(), rectangle.height())];
        }
        // With no window the step's own Display is the draw AppKit would make of it.
    }

    bool                                  is_on_screen_;
    Plate                                 root;
    Plate                                 a;
    Plate                                 b;
    std::unique_ptr<test::TestHostWindow> top;
    NSView                               *parent{nil};
    std::unique_ptr<window::ChildWindow>  child;
    NSBitmapImageRep                     *last_picture_{nil};
    RectI                                 last_asked_;

  private:
    /** Run the loop and AppKit's events a little. The events matter: AppKit updates a window's occlusion state, which
       the visibility gate reads, from the window server only as the app dispatches them, so a turn of the loop alone
       can leave a shown window reading as covered and its frames held back (#169). */
    static void Turn()
    {
        @autoreleasepool
        {
            NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                untilDate:[NSDate dateWithTimeIntervalSinceNow:0.003]
                                                   inMode:NSDefaultRunLoopMode
                                                  dequeue:YES];
            if (event != nil)
            {
                [NSApp sendEvent:event];
            }
        }
    }

    /** The main screen's scale, for a window on screen that is not yet key. */
    static double MainBacking()
    {
        return [NSScreen mainScreen].backingScaleFactor;
    }
};

/** The two views changed, as an app's frame does. */
void ChangeBoth(Fixture &f, std::uint32_t a_color, std::uint32_t b_color)
{
    f.a.SetColorValue(a_color);
    f.b.SetColorValue(b_color);
    f.a.Repaint();
    f.b.Repaint();
}

// ---- the cases, each run on both fixtures ------------------------------------------------------------------------

void AWindowNotAskedPaintsOneBoundingRectangleAsItAlwaysDid(Fixture &f)
{
    const auto counts = f.Step([&] { ChangeBoth(f, 0xffc08040u, 0xff40c080u); }, kBothViews);
    EXPECT_EQ(counts.frames, 1u);
    EXPECT_EQ(counts.rectangles, 1u) << "one rectangle round the two";
    EXPECT_EQ(counts.pixels, f.Pixels(kBothViews)) << "their bounding box: (10,10) to (220,140)";
    std::string why;
    EXPECT_TRUE(f.LastDisplayIsAWholePaint(why)) << why;
    EXPECT_EQ(f.child->SetRedraw({}), window::Redraw::kBoundingRectangle) << "asking for what it does changes nothing";
}

void AWindowAskedPaintsTheTwoViewsAndNothingBetweenAndAskingForTheDefaultPutsItBack(Fixture &f)
{
    window::Redraw answer = window::Redraw::kBoundingRectangle;
    const auto     asking =
        f.Step([&] { answer = f.child->SetRedraw({window::Redraw::kRectangles, 0}); }, {kWidth, kHeight});
    EXPECT_EQ(answer, window::Redraw::kRectangles);
    EXPECT_EQ(asking.frames, 1u) << "the window is painted whole once on a change";
    EXPECT_EQ(asking.pixels, f.Pixels({kWidth, kHeight}));

    const auto counts = f.Step([&] { ChangeBoth(f, 0xffc08040u, 0xff40c080u); }, kBothViews);
    EXPECT_EQ(counts.frames, 1u);
    EXPECT_EQ(counts.rectangles, 2u) << "one for each view";
    EXPECT_EQ(counts.pixels, 2u * f.Pixels({40, 20})) << "the two views' pixels";
    std::string why;
    EXPECT_TRUE(f.LastDisplayIsAWholePaint(why)) << why;

    EXPECT_EQ(f.child->SetRedraw({}), window::Redraw::kBoundingRectangle);
    f.Display({kWidth, kHeight});
    f.Settle();
    const auto back = f.Step([&] { ChangeBoth(f, 0xff804020u, 0xff208040u); }, kBothViews);
    EXPECT_EQ(back.rectangles, 1u) << "back to one rectangle";
    EXPECT_EQ(back.pixels, f.Pixels(kBothViews));
    EXPECT_TRUE(f.LastDisplayIsAWholePaint(why)) << why;
}

void TheEnvironmentsBoundingKeepsOneRectangleWhateverIsAsked(Fixture &f)
{
    EXPECT_EQ(f.child->SetRedraw({window::Redraw::kRectangles, 0}), window::Redraw::kBoundingRectangle);
    f.Display({kWidth, kHeight});
    f.Settle();
    const auto counts = f.Step([&] { ChangeBoth(f, 0xffc08040u, 0xff40c080u); }, kBothViews);
    EXPECT_EQ(counts.rectangles, 1u);
    EXPECT_EQ(counts.pixels, f.Pixels(kBothViews));
}

void AStripOfDamageIsPaintedAsThatStrip(Fixture &f)
{
    f.child->SetRedraw({window::Redraw::kRectangles, 0});
    f.Display({kWidth, kHeight});
    f.Settle();
    const auto counts = f.Step([&] { f.Damage({0, 60, kWidth, 10}); }, {0, 60, kWidth, 10});
    EXPECT_EQ(counts.frames, 1u);
    EXPECT_EQ(counts.rectangles, 1u);
    EXPECT_EQ(counts.pixels, f.Pixels({kWidth, 10})) << "that strip, no more";
}

void TheListIsPaintedWhereItCoversWhatIsAskedAndDamageBesideItIsPaintedWhole(Fixture &f)
{
    f.child->SetRedraw({window::Redraw::kRectangles, 0});
    f.Display({kWidth, kHeight});
    f.Settle();
    // Two views at the far corners, so that the list's bounding box is the whole window, and a draw of the whole
    // window asked for at the same time: the part between the views is not on the list, and is not owed.
    const auto counts = f.Step(
        [&] {
            f.root.Repaint({0, 0, 10, 10});
            f.root.Repaint({kWidth - 10, kHeight - 10, 10, 10});
        },
        {kWidth, kHeight});
    EXPECT_EQ(counts.frames, 1u);
    EXPECT_EQ(counts.rectangles, 2u) << "the two corners and not what is between them";
    EXPECT_EQ(counts.pixels, 2u * f.Pixels({10, 10}));

    // The system damages a part the list does not hold, with a view's change beside it: the list is not the whole of
    // what AppKit asks for, so the rectangle it hands is painted whole.
    const auto damaged = f.Step(
        [&] {
            f.a.SetColorValue(0xffc08040u);
            f.a.Repaint();
            f.Damage({100, 100, 60, 30});
        },
        {10, 10, 150, 120});
    EXPECT_EQ(damaged.frames, 1u);
    EXPECT_EQ(damaged.rectangles, 1u) << "the rectangle handed over, whole";
    EXPECT_EQ(damaged.pixels, f.Pixels({150, 120}));
}

void AWindowHiddenChangedAndShownAgainIsPaintedWholeOnce(Fixture &f)
{
    f.child->SetRedraw({window::Redraw::kRectangles, 0});
    f.Display({kWidth, kHeight});
    f.Settle();
    f.Show(false);
    if (f.is_on_screen_)
    {
        // The window learns it is hidden from AppKit's occlusion notice or its own look a quarter-second on, not the
        // moment the host orders it out: "nothing painted while hidden" holds from when it knows
        ASSERT_TRUE(f.TurnUntil([&] { return !f.child->IsVisibleOnScreen(); })) << "the window sees itself hidden";
    }
    f.Settle();
    const window::RedrawCounts before = f.child->RedrawCountsNow();
    // Two requests at the far corners: their bounding box is the whole window, so that a list kept through the hide
    // would paint only the corners.
    f.root.Repaint({0, 0, 10, 10});
    f.root.Repaint({kWidth - 10, kHeight - 10, 10, 10});
    f.Display({kWidth, kHeight});
    f.Settle();
    EXPECT_EQ(f.child->RedrawCountsNow().frames, before.frames) << "nothing painted while hidden";
    f.Show(true);
    f.Display({kWidth, kHeight});
    if (f.is_on_screen_)
    {
        ASSERT_TRUE(f.TurnUntil([&] { return f.child->RedrawCountsNow().frames > before.frames; }));
    }
    f.Settle();
    const window::RedrawCounts after = f.child->RedrawCountsNow();
    EXPECT_EQ(after.frames - before.frames, 1u);
    EXPECT_EQ(after.rectangles - before.rectangles, 1u);
    EXPECT_EQ(after.pixels - before.pixels, f.Pixels({kWidth, kHeight})) << "one whole paint";
    std::string why;
    EXPECT_TRUE(f.LastDisplayIsAWholePaint(why)) << why;
}

void TheOwnCheckCountsAViewThatAsksForTooLittle(Fixture &f)
{
    f.child->SetRedraw({window::Redraw::kRectangles, 1});
    f.Display({kWidth, kHeight});
    f.Settle();
    ASSERT_GT(f.child->RedrawCountsNow().checked_frames, 0u);
    EXPECT_EQ(f.child->RedrawCountsNow().unasked_frames, 0u) << "nothing changed";
    const auto counts = f.Step(
        [&] {
            f.a.SetColorValue(0xffc08040u);
            f.a.Repaint({0, 0, 20, 20}); // the left half of the view
        },
        {10, 10, 20, 20});
    EXPECT_GE(counts.checked_frames, 1u);
    EXPECT_GE(counts.unasked_frames, 1u);
    EXPECT_EQ(f.child->RedrawCountsNow().last_unasked, (RectI{30, 10, 20, 20})) << "the half not asked for";
}

void TheOwnCheckKeepsTheRequestsBetweenTheFramesItChecksAt(Fixture &f)
{
    f.child->SetRedraw({window::Redraw::kRectangles, 2});
    f.Display({kWidth, kHeight}); // painted whole: the first of two frames
    f.Settle();
    f.b.Repaint();
    f.Display({180, 120, 40, 20});
    f.Settle(); // the second: a check, which keeps the baseline
    const std::uint64_t checked = f.child->RedrawCountsNow().checked_frames;
    ASSERT_GE(checked, 1u);
    f.a.SetColorValue(0xffc08040u);
    f.a.Repaint();
    f.Display({10, 10, 40, 20});
    f.Settle(); // asked for in full, in a frame that is not checked
    EXPECT_EQ(f.child->RedrawCountsNow().checked_frames, checked);
    f.b.Repaint();
    f.Display({180, 120, 40, 20});
    f.Settle(); // the check, one frame later
    EXPECT_EQ(f.child->RedrawCountsNow().checked_frames, checked + 1);
    EXPECT_EQ(f.child->RedrawCountsNow().unasked_frames, 0u) << "the change was asked for, a frame before the check";
}

void TheEnvironmentsCheckGivesARequestForRectanglesItsCheckEvery(Fixture &f)
{
    f.child->SetRedraw({window::Redraw::kRectangles, 0});
    f.Display({kWidth, kHeight});
    f.Settle();
    const auto counts = f.Step([&] { ChangeBoth(f, 0xffc08040u, 0xff40c080u); }, kBothViews);
    EXPECT_GE(counts.checked_frames, 1u);
    EXPECT_EQ(counts.unasked_frames, 0u);
}

/** A case run on the fixture of `is_on_screen`, skipped where there is no window. */
void RunCase(bool is_on_screen, void (*the_case)(Fixture &), const char *environment_name = nullptr,
             const char *environment_value = nullptr)
{
    std::optional<ScopedEnvironment> environment;
    if (environment_name != nullptr)
    {
        environment.emplace(environment_name, environment_value);
    }
    Fixture f(is_on_screen);
    if (!f.Start())
    {
        if (is_on_screen && !test::WindowRequired())
        {
            GTEST_SKIP() << "no window";
        }
        return;
    }
    the_case(f);
}

#define RECKLESS_REDRAW_CASE(name, ...)                  \
    TEST(RedrawWindowMacOffscreen, name)                 \
    {                                                    \
        RunCase(false, name __VA_OPT__(, ) __VA_ARGS__); \
    }                                                    \
    TEST(RedrawWindowMacOnScreen, name)                  \
    {                                                    \
        RunCase(true, name __VA_OPT__(, ) __VA_ARGS__);  \
    }

RECKLESS_REDRAW_CASE(AWindowNotAskedPaintsOneBoundingRectangleAsItAlwaysDid)
RECKLESS_REDRAW_CASE(AWindowAskedPaintsTheTwoViewsAndNothingBetweenAndAskingForTheDefaultPutsItBack)
RECKLESS_REDRAW_CASE(TheEnvironmentsBoundingKeepsOneRectangleWhateverIsAsked, window::kRedrawEnvironmentVariable,
                     "bounding")
RECKLESS_REDRAW_CASE(AStripOfDamageIsPaintedAsThatStrip)
RECKLESS_REDRAW_CASE(TheListIsPaintedWhereItCoversWhatIsAskedAndDamageBesideItIsPaintedWhole)
RECKLESS_REDRAW_CASE(AWindowHiddenChangedAndShownAgainIsPaintedWholeOnce)
RECKLESS_REDRAW_CASE(TheOwnCheckCountsAViewThatAsksForTooLittle)
RECKLESS_REDRAW_CASE(TheOwnCheckKeepsTheRequestsBetweenTheFramesItChecksAt)
RECKLESS_REDRAW_CASE(TheEnvironmentsCheckGivesARequestForRectanglesItsCheckEvery,
                     window::kRedrawCheckEnvironmentVariable, "1")

/** Whether this build clips the copy to getRectsBeingDrawn's rectangles, as window/mac/WindowMac.mm reads the same
    definition (kDoesClipToRectsBeingDrawn). */
#if defined(RECKLESS_MAC_CLIPS_TO_RECTS_BEING_DRAWN) && RECKLESS_MAC_CLIPS_TO_RECTS_BEING_DRAWN
constexpr bool kIsClipOnInThisBuild = true;
#else
constexpr bool kIsClipOnInThisBuild = false;
#endif

/** The calling thread's CPU time, user and system, in microseconds. */
double ThreadCpuMicroseconds()
{
    thread_basic_info_data_t info{};
    mach_msg_type_number_t   count = THREAD_BASIC_INFO_COUNT;
    if (thread_info(pthread_mach_thread_np(pthread_self()), THREAD_BASIC_INFO, reinterpret_cast<thread_info_t>(&info),
                    &count) != KERN_SUCCESS)
    {
        return 0.0;
    }
    return (info.user_time.seconds + info.system_time.seconds) * 1e6 + info.user_time.microseconds +
           info.system_time.microseconds;
}

// The measurement docs/window/redraw.md leaves blank: the main thread's time, as CPU time per frame and as a share of
// the run, for a 1280 by 800 point window of two small far-apart views changed every frame on the display's clock,
// asking for rectangles and not. Run by hand on a visible window, once in each build of kDoesClipToRectsBeingDrawn
// (RECKLESS_MAC_CLIPS_TO_RECTS_BEING_DRAWN=1 or not); RECKLESS_MEASURE_REDRAW_SHARE=1 asks for it, and it asserts
// nothing but that frames came.
TEST(RedrawWindowMacMeasure, TheMainThreadsTimePerFrameForTwoFarApartViews)
{
    const char *asked = std::getenv("RECKLESS_MEASURE_REDRAW_SHARE");
    if (asked == nullptr || std::string(asked) != "1")
    {
        GTEST_SKIP() << "a measurement by hand: RECKLESS_MEASURE_REDRAW_SHARE=1 asks for it";
    }
    constexpr int kBigWidth  = 1280;
    constexpr int kBigHeight = 800;
    for (const bool is_asking : {false, true})
    {
        Plate root(kGround);
        Plate a(0xff804020u);
        Plate b(0xff208040u);
        root.SetBounds({kBigWidth, kBigHeight});
        a.SetBounds({10, 10, 40, 20});
        b.SetBounds({kBigWidth - 50, kBigHeight - 30, 40, 20});
        root.AddChild(a);
        root.AddChild(b);
        test::TestHostWindow top(kBigWidth, kBigHeight);
        ASSERT_TRUE(top.Valid());
        auto child = window::CreateChildWindow(top.Parent(), root, kBigWidth, kBigHeight, 1.0f, nullptr);
        ASSERT_NE(child, nullptr);
        if (is_asking)
        {
            child->SetRedraw({window::Redraw::kRectangles, 0});
        }
        top.Show(true);
        std::uint32_t shade = 0;
        child->SetFramePacing({window::FramePacing::kDisplayClock, 1, 1, 0});
        child->SetFrameCallback([&] {
            ++shade;
            a.SetColorValue(0xff000000u | (shade * 0x010203u & 0x00ffffffu));
            b.SetColorValue(0xff000000u | (shade * 0x030201u & 0x00ffffffu));
            a.Repaint();
            b.Repaint();
        });
        const auto run = [](double seconds) {
            NSDate *until = [NSDate dateWithTimeIntervalSinceNow:seconds];
            while ([until timeIntervalSinceNow] > 0)
            {
                @autoreleasepool
                {
                    NSEvent *event = [NSApp nextEventMatchingMask:NSEventMaskAny
                                                        untilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]
                                                           inMode:NSDefaultRunLoopMode
                                                          dequeue:YES];
                    if (event != nil)
                    {
                        [NSApp sendEvent:event];
                    }
                }
            }
        };
        run(1.0); // settle: shown, drawn whole once, the clock running
        const auto   frames_before = child->RedrawCountsNow().frames;
        const auto   pixels_before = child->RedrawCountsNow().pixels;
        const double cpu_before    = ThreadCpuMicroseconds();
        const auto   wall_before   = std::chrono::steady_clock::now();
        run(10.0);
        const double cpu = ThreadCpuMicroseconds() - cpu_before;
        const double wall =
            std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - wall_before).count();
        const auto frames = child->RedrawCountsNow().frames - frames_before;
        const auto pixels = child->RedrawCountsNow().pixels - pixels_before;
        std::printf("[ redraw share ] %s, clip %s: %llu frames in %.2f s, main thread %.1f us of CPU a frame, %.2f %% "
                    "of the run, %.0f pixels painted a frame\n",
                    is_asking ? "rectangles asked" : "not asked", kIsClipOnInThisBuild ? "on" : "off",
                    static_cast<unsigned long long>(frames), wall / 1e6, frames > 0 ? cpu / frames : 0.0,
                    100.0 * cpu / wall, frames > 0 ? static_cast<double>(pixels) / frames : 0.0);
        std::fflush(stdout);
        EXPECT_GT(frames, 100U);
        child->SetFrameCallback(nullptr);
        child.reset();
    }
}
} // namespace
