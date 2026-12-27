// The app's platform of this build (app/AppPlatform.h: an NSApplication on macOS, a Win32 message loop on Windows, an
// X11 connection on a poll loop on Linux) as an app holds it: Skia started for the processor as it is made; calls other
// threads post run on the main thread while Run runs, each thread's in its order, posts made before Run waiting for it;
// once Run has returned nothing posted runs, not even when the loop runs again and finds the wakes still queued for it.
// A window that did not ask never goes full screen; one that did goes over the whole of its display and comes back to
// its own place and size - on Windows a borderless popup over the monitor and its style and placement put back, on
// Linux the window manager's full screen or, with none (xvfb-run), the window's own over the screen. On macOS the
// change is AppKit's animation into a space of its own, which this suite does not run: a machine's spaces are the
// person's. On Linux the platform needs a display, so the suite runs under xvfb-run with the window suites and skips
// with none - failing instead where the run promises a window (RECKLESS_REQUIRE_WINDOW). On macOS Run activates the
// app, taking the focus, as the window suites do.
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#include "AppPlatform.h"
#include "AppRun.h"
#include "SkiaCanvas.h"
#include "TestHostWindow.h"
#include "View.h"
#include "Window.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#if defined(__linux__)
#include "linux/KeySymShortcut.h"
#include <csignal>
#include <dlfcn.h>
#include <unistd.h>
// Xlib last: its macros (None, Bool, Status, True) would reach into the headers above.
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#if __has_include(<X11/extensions/Xrandr.h>)
#include <X11/extensions/Xrandr.h>
/// Whether this build can set RandR's monitors up for the screens' test: RandR's header was there to build against.
#define RECKLESS_TEST_MONITORS 1
#else
#define RECKLESS_TEST_MONITORS 0
#endif
#endif

namespace
{
/** The platform for a test, or null - the test skipped, or failed where a window is required - where this machine
    gives it no loop: Linux with no display.
    @return  the platform, or null */
std::unique_ptr<reckless::app::AppPlatform> PlatformOrNull()
{
#if defined(__linux__)
    const char *display = std::getenv("DISPLAY");
    if (display == nullptr || *display == '\0')
    {
        return nullptr;
    }
#endif
#if defined(__linux__)
    // Xvfb refuses a connection opened within about a millisecond of another's close - 7 in 500 open-and-close
    // pairs, none with 2 ms between them (measured on Linux Mint 22, 2026-11-19, with Xvfb from Ubuntu 24.04's xserver)
    // - which reads as a platform with no window, at 0 ms, in whichever test came next.
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
#endif
    return reckless::app::AppPlatform::Create("RecklessPlatformTest", {});
}

#if !defined(__APPLE__) // a Mac runs no change of full screen here
/** The platform's loop run until `done` holds - at once where it holds already - or five seconds have gone: what a
    change a window manager makes in its own time takes.
    @param platform  the platform
    @param done      what is waited for
    @return          whether it came to hold */
bool RunUntil(reckless::app::AppPlatform &platform, const std::function<bool()> &done)
{
    if (done())
    {
        return true;
    }
    const auto started   = std::chrono::steady_clock::now();
    auto       is_active = std::make_shared<bool>(true); // a timer lives as long as the platform: this one stops here
    platform.StartTimer(10, [&platform, &done, started, is_active] {
        if (*is_active && (done() || std::chrono::steady_clock::now() - started > std::chrono::seconds(5)))
        {
            *is_active = false;
            platform.Quit();
        }
    });
    platform.Run();
    *is_active = false;
    return done();
}

/** The platform's loop run for `seconds`, for a window to be shown and settled: a window manager places a window in
    its own time.
    @param platform  the platform
    @param seconds   how long */
void RunFor(reckless::app::AppPlatform &platform, double seconds)
{
    const auto started = std::chrono::steady_clock::now();
    RunUntil(platform, [started, seconds] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count() >= seconds;
    });
}
#endif

#if defined(_WIN32)
constexpr int kAskings = 1; ///< the close button

/** The person presses a window's close button.
    @param window  the window */
void PressClose(const reckless::app::AppWindow &window)
{
    PostMessageW(static_cast<HWND>(window.Handle()), WM_CLOSE, 0, 0);
}
#elif defined(__linux__)
constexpr int kAskings = 2; ///< the close button, then a termination signal

/** The person presses a window's close button: the window manager's WM_DELETE_WINDOW, from another connection.
    @param window  the window */
void PressClose(const reckless::app::AppWindow &window)
{
    Display *display = XOpenDisplay(nullptr);
    ASSERT_NE(display, nullptr);
    const auto id = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(window.Handle()));
    XEvent     close{};
    close.xclient.type         = ClientMessage;
    close.xclient.window       = id;
    close.xclient.message_type = XInternAtom(display, "WM_PROTOCOLS", False);
    close.xclient.format       = 32;
    close.xclient.data.l[0]    = static_cast<long>(XInternAtom(display, "WM_DELETE_WINDOW", False));
    close.xclient.data.l[1]    = CurrentTime;
    XSendEvent(display, id, False, NoEventMask, &close);
    XCloseDisplay(display); // sends what is queued
}
#endif

#define REQUIRE_PLATFORM(platform)                                              \
    if (!(platform))                                                            \
    {                                                                           \
        if (reckless::test::WindowRequired())                                   \
        {                                                                       \
            FAIL() << "a window was promised, and the platform has no display"; \
        }                                                                       \
        GTEST_SKIP() << "no display for the platform's loop";                   \
    }
} // namespace

TEST(AppPlatform, MakingThePlatformStartsSkiaForTheProcessor)
{
    // Every app makes its platform first, before it draws anything, so the platform is where Skia is started for the
    // processor (gfx::InitialiseSkia: SkGraphics::Init, its AVX2 and AVX-512 routines) - never left to each app.
    // Nothing in this suite starts Skia but the platform, and this test comes first, so Skia is not started before it.
    EXPECT_FALSE(reckless::gfx::IsSkiaInitialised()) << "nothing but the platform starts Skia in this suite";
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    EXPECT_TRUE(reckless::gfx::IsSkiaInitialised());
}

TEST(AppPlatform, AWindowsTitleIsTheOneItWasOpenedWithUntilTheAppSetsAnother)
{
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    reckless::app::WindowOptions options;
    options.title                                          = "Reckless Platform Test";
    options.width                                          = 320;
    options.height                                         = 200;
    const std::unique_ptr<reckless::app::AppWindow> window = platform->OpenWindow(options);
    ASSERT_NE(window, nullptr) << "the work area " << platform->LargestContent(options).x << " x "
                               << platform->LargestContent(options).y << " (0 x 0 with no display)";
    EXPECT_EQ(window->Title(), "Reckless Platform Test");
    const std::string game = "White vs Black \xe2\x80\x93 G\xc3\xa4me.pgn - Reckless Platform Test"; // UTF-8, whole
    window->SetTitle(game);
    EXPECT_EQ(window->Title(), game);
    window->SetTitle("Reckless Platform Test");
    EXPECT_EQ(window->Title(), "Reckless Platform Test") << "and back";
}

TEST(AppPlatform, AnAppsOwnSizeIsToldAsAResizeAndHeldToWhatTheScreenTakes)
{
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    std::vector<std::pair<int, int>> told;
    reckless::app::WindowOptions     options;
    options.title     = "Reckless Platform Test";
    options.width     = 320;
    options.height    = 200;
    options.constrain = [](reckless::gfx::PointF proposed) { return proposed; };
    options.resized   = [&told](int width, int height) { told.emplace_back(width, height); };
    const std::unique_ptr<reckless::app::AppWindow> window = platform->OpenWindow(options);
    ASSERT_NE(window, nullptr);
    const reckless::gfx::PointI largest = window->LargestContent();
    ASSERT_GT(largest.x, 320) << "a display wider than the window";
    ASSERT_GT(largest.y, 200);
    window->SetContentSizeOnScreen(360, 240);
    ASSERT_FALSE(told.empty()) << "the size taken told to resized, as a person's resize is";
    EXPECT_EQ(told.back(), (std::pair<int, int>{360, 240}));
    // The largest content the screen takes: the window put where all of it stands on the screen, its title bar on it.
    window->SetContentSizeOnScreen(largest.x, largest.y);
    EXPECT_EQ(told.back(), (std::pair<int, int>{largest.x, largest.y}));
    EXPECT_EQ(window->LargestContent(), largest) << "on the same screen";
}

TEST(AppPlatform, AKeptSizeThatFitsTheScreenOpensWholeToThePixel)
{
    // An app reopening at a size it kept holds the size to what the screen takes (LargestContent(options), as RunApp
    // does) and opens at that: a size that fits must come back whole at the display's scale, or the window opens a
    // pixel short and the app's View menu ticks no size. At 120 dpi 885 design pixels are 1106, which a truncation
    // took back to 884. Every scale is the display's own here, so this proves the most on a display at 125 % or 175 %.
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    reckless::app::WindowOptions options;
    options.title = "Reckless Platform Test";
    for (int width = 300; width < 340; ++width)
    {
        options.width                       = width;
        options.height                      = width - 100;
        const reckless::gfx::PointI largest = platform->LargestContent(options);
        if (largest.x == 0 && largest.y == 0)
        {
            GTEST_SKIP() << "no work area known on this platform";
        }
        EXPECT_EQ(largest, (reckless::gfx::PointI{options.width, options.height}))
            << "a small window fits every screen";
    }
    // Sudoku's 75 %, opened as RunApp opens it, on a screen with room to spare for it: the room is what the screen
    // takes of a window far larger than any screen.
    options.width                    = 4000;
    options.height                   = 4000;
    const reckless::gfx::PointI room = platform->LargestContent(options);
    if (room.x <= 885 || room.y <= 615)
    {
        GTEST_SKIP() << "a screen too small for 885 x 615 design pixels: " << room.x << " x " << room.y;
    }
    options.width                       = 885;
    options.height                      = 615;
    const reckless::gfx::PointI largest = platform->LargestContent(options);
    EXPECT_EQ(largest, (reckless::gfx::PointI{885, 615})) << "the kept size fits, so it comes back whole";
    std::vector<std::pair<int, int>> told;
    options.resized = [&told](int width, int height) { told.emplace_back(width, height); };
    options.width   = std::min(options.width, largest.x);
    options.height  = std::min(options.height, largest.y);
    const std::unique_ptr<reckless::app::AppWindow> window = platform->OpenWindow(options);
    ASSERT_NE(window, nullptr);
#if defined(_WIN32)
    // The client area the window opened with, in the monitor's pixels: the kept size at the window's scale.
    RECT client{};
    GetClientRect(static_cast<HWND>(window->Handle()), &client);
    const float scale = window->Scale();
    EXPECT_EQ(client.right - client.left, static_cast<LONG>(std::lround(885.0f * scale))) << "at " << scale;
    EXPECT_EQ(client.bottom - client.top, static_cast<LONG>(std::lround(615.0f * scale))) << "at " << scale;
#endif
    for (const auto &size : told)
    {
        EXPECT_EQ(size, (std::pair<int, int>{885, 615})) << "any size told is the one kept";
    }
}

TEST(AppPlatform, PostsFromManyThreadsRunOnTheMainThreadInEachThreadsOrderAndNoneAfterRunReturns)
{
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    ASSERT_NE(platform->Posts(), nullptr) << "every platform here gives a queue";

    constexpr int kThreads = 8;
    constexpr int kEach    = 400;

    const std::thread::id         main_thread = std::this_thread::get_id();
    std::vector<std::vector<int>> seen(kThreads); // the main thread's alone
    int                           total     = 0;
    int                           elsewhere = 0;
    bool                          timed_out = false;
    std::atomic<int>              after_quit{0};
    std::atomic<bool>             quitting{false};
    std::atomic<bool>             go{false};

    // Before Run: a post waits for it, and lets the threads loose from inside it.
    bool early = false;
    ASSERT_TRUE(platform->Post([&] {
        early = true;
        go    = true;
    }));
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
    {
        threads.emplace_back([&, t] {
            while (!go)
            {
                std::this_thread::yield();
            }
            for (int i = 0; i < kEach; ++i)
            {
                platform->Post([&, t, i] {
                    if (quitting)
                    {
                        ++after_quit; // a call that ran once the queue should have closed
                    }
                    elsewhere += std::this_thread::get_id() != main_thread ? 1 : 0;
                    seen[static_cast<std::size_t>(t)].push_back(i);
                    if (++total == kThreads * kEach)
                    {
                        platform->Quit();
                    }
                });
            }
            // Posting on past the quit: these race the loop's end, and never run once it has ended.
            for (int i = 0; i < kEach; ++i)
            {
                platform->Post([] {});
            }
        });
    }
    platform->StartTimer(30000, [&] {
        timed_out = true;
        platform->Quit();
    });
    EXPECT_FALSE(early) << "nothing runs before Run";
    platform->Run();
    quitting = true;
    for (std::thread &thread : threads)
    {
        thread.join();
    }
    EXPECT_FALSE(timed_out) << "every post ran within thirty seconds";
    EXPECT_TRUE(early);
    EXPECT_EQ(total, kThreads * kEach);
    EXPECT_EQ(elsewhere, 0) << "every call ran on the main thread";
    for (int t = 0; t < kThreads; ++t)
    {
        const std::vector<int> &got = seen[static_cast<std::size_t>(t)];
        ASSERT_EQ(got.size(), static_cast<std::size_t>(kEach)) << "thread " << t << "'s calls all ran, once";
        for (int i = 0; i < kEach; ++i)
        {
            ASSERT_EQ(got[static_cast<std::size_t>(i)], i) << "thread " << t << "'s calls in the order it posted them";
        }
    }

    // After Run: a post is refused, and running the loop again - whose wakes for the calls posted past the quit may
    // still be queued for it - runs none of them.
    int late = 0;
    EXPECT_FALSE(platform->Post([&] { ++late; })) << "Run has returned: the queue is closed";
    platform->StartTimer(200, [&] { platform->Quit(); });
    platform->Run();
    EXPECT_EQ(late, 0);
    EXPECT_EQ(after_quit.load(), 0) << "nothing posted ran after the loop had ended";
    EXPECT_EQ(total, kThreads * kEach) << "nothing more of the first run's ran in the second";
}

TEST(AppPlatform, AQueueAWorkerKeepsOutlivesThePlatformAndRefusesItsPosts)
{
    std::shared_ptr<reckless::core::PostQueue> kept;
    {
        const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
        REQUIRE_PLATFORM(platform);
        kept = platform->Posts();
        ASSERT_NE(kept, nullptr);
        EXPECT_TRUE(kept->Post([] {})) << "queued before Run";
    }
    bool ran = false;
    EXPECT_FALSE(kept->Post([&] { ran = true; })) << "the platform has gone: the post is dropped";
    EXPECT_FALSE(ran);
}

#if !defined(__APPLE__) // a Mac runs no loop here
TEST(AppPlatform, ATimerTheAppCancelsTicksNoMoreAndMayCancelItselfInItsOwnTick)
{
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    int  steady_ticks = 0;
    int  own_ticks    = 0;
    int  own_token    = 0;
    auto steady       = platform->AddTimer(5, [&steady_ticks] { ++steady_ticks; });
    own_token         = platform->AddTimer(5, [&] {
        if (++own_ticks == 3)
        {
            platform->CancelTimer(own_token); // from inside its own tick
        }
    });
    EXPECT_NE(steady, 0);
    EXPECT_NE(own_token, 0);
    EXPECT_NE(steady, own_token);
    RunFor(*platform, 0.15);
    EXPECT_GE(steady_ticks, 4) << "a timer runs until it is canceled";
    EXPECT_EQ(own_ticks, 3) << "the one that canceled itself stopped on the third tick";
    platform->CancelTimer(steady);
    const int stopped_at = steady_ticks;
    RunFor(*platform, 0.06);
    EXPECT_EQ(steady_ticks, stopped_at) << "a canceled timer ticks no more";
    platform->CancelTimer(steady); // twice, and a token never given, are ignored
    platform->CancelTimer(987654);
}

TEST(AppPlatform, AWindowWithNoChildWindowTakesAnExactSizeInUnitsAndTellsNoOneOfIt)
{
    // A plug-in's editor is attached to the window's handle with no toolkit content in it: the window is its own
    // size, set exactly in the handle's units, told to nobody (the plug-in asked for it), and its own resize - the
    // person's - told in those units (see the Linux test below, which makes one).
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    std::vector<std::pair<int, int>> told_units;
    std::vector<std::pair<int, int>> told_design;
    reckless::app::WindowOptions     options;
    options.title            = "Reckless Platform Test";
    options.width            = 320;
    options.height           = 200;
    options.resized          = [&told_design](int width, int height) { told_design.emplace_back(width, height); };
    options.resized_in_units = [&told_units](int width, int height) { told_units.emplace_back(width, height); };
    const std::unique_ptr<reckless::app::AppWindow> window = platform->OpenWindow(options);
    ASSERT_NE(window, nullptr);
    EXPECT_NE(window->Handle(), nullptr);
    RunFor(*platform, 0.1);
    const reckless::gfx::PointI opened = window->ContentSizeInUnits();
    EXPECT_GT(opened.x, 0) << "the content's size, in the units the handle is sized in";
    EXPECT_GT(opened.y, 0);
    EXPECT_NEAR(static_cast<float>(opened.x), 320.0f * window->Scale(), 1.0f);
    EXPECT_NEAR(static_cast<float>(opened.y), 200.0f * window->Scale(), 1.0f);
    told_units.clear();
    told_design.clear();

    window->SetContentSizeInUnits(407, 301); // odd sizes, which no design size at a fractional scale holds
    RunFor(*platform, 0.1);
    EXPECT_EQ(window->ContentSizeInUnits(), (reckless::gfx::PointI{407, 301})) << "exactly the units asked for";
    EXPECT_TRUE(told_units.empty()) << "a size the app set is told to no one";
    EXPECT_TRUE(told_design.empty());
    window->SetContentSizeInUnits(512, 384);
    RunFor(*platform, 0.08);
    EXPECT_EQ(window->ContentSizeInUnits(), (reckless::gfx::PointI{512, 384}));
    EXPECT_TRUE(told_units.empty());

    EXPECT_TRUE(window->SetUserResizable(true, {200, 150}, {900, 700})) << "resizable by the person, per window";
    EXPECT_TRUE(window->SetUserResizable(false, {0, 0}, {0, 0})) << "and not";
    RunFor(*platform, 0.08);
    EXPECT_EQ(window->ContentSizeInUnits(), (reckless::gfx::PointI{512, 384})) << "its size kept through each";
    EXPECT_TRUE(told_units.empty());
}
#endif

#if defined(_WIN32)
TEST(AppPlatform, AResizableWindowHasAMaximizeButtonAndAFixedOrDialogWindowHasNone)
{
    // The Maximize button is the sizing frame's partner (#213): a window opened with a constraint has both, a window
    // of one size has neither, and a dialog has the frame at most and never the button.
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    for (const bool is_resizable : {true, false})
    {
        for (const bool is_dialog : {false, true})
        {
            reckless::app::WindowOptions options;
            options.title  = "Reckless Platform Test";
            options.width  = 320;
            options.height = 200;
            options.dialog = is_dialog;
            if (is_resizable)
            {
                options.constrain = [](reckless::gfx::PointF proposed) { return proposed; };
            }
            const std::unique_ptr<reckless::app::AppWindow> window = platform->OpenWindow(options);
            ASSERT_NE(window, nullptr);
            const auto hwnd = static_cast<HWND>(window->Handle());
            RunFor(*platform, 0.05);
            const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
            EXPECT_EQ((style & WS_THICKFRAME) != 0, is_resizable)
                << "resizable " << is_resizable << ", dialog " << is_dialog;
            EXPECT_EQ((style & WS_MAXIMIZEBOX) != 0, is_resizable && !is_dialog)
                << "resizable " << is_resizable << ", dialog " << is_dialog;
        }
    }
}

TEST(AppPlatform, AShownWindowMadeResizableOrNotStaysShownAndAMaximizedOneIsRestoredWhenMadeFixed)
{
    // A window made resizable or not after it is shown - a plug-in's editor, once the plug-in has said whether it
    // resizes - changes its sizing frame and nothing else. Were the style it was created with written back, the
    // window would lose WS_VISIBLE: still drawn, but taking no clicks, which go to the window under it (#211).
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    reckless::app::WindowOptions options;
    options.title                                          = "Reckless Platform Test";
    options.width                                          = 320;
    options.height                                         = 200;
    const std::unique_ptr<reckless::app::AppWindow> window = platform->OpenWindow(options);
    ASSERT_NE(window, nullptr);
    const auto hwnd = static_cast<HWND>(window->Handle());
    RunFor(*platform, 0.1);
    if (IsWindowVisible(hwnd) == FALSE)
    {
        // A service's window station shows nothing: no window there is ever visible, whatever the style says.
        if (reckless::test::WindowRequired())
        {
            FAIL() << "a window was promised, and the one opened is not shown";
        }
        GTEST_SKIP() << "no window is shown in this session (a service's window station)";
    }
    EXPECT_EQ(GetWindowLongPtrW(hwnd, GWL_STYLE) & (WS_MAXIMIZEBOX | WS_THICKFRAME), 0) << "opened fixed";
    const reckless::gfx::PointI opened = window->ContentSizeInUnits();

    for (const bool is_resizable : {true, false, true})
    {
        ASSERT_TRUE(window->SetUserResizable(is_resizable, {200, 150}, {900, 700}));
        RunFor(*platform, 0.05);
        EXPECT_NE(IsWindowVisible(hwnd), FALSE) << "still shown, so still hit-tested, resizable " << is_resizable;
        EXPECT_EQ((GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME) != 0, is_resizable) << "the sizing frame";
        EXPECT_EQ((GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_MAXIMIZEBOX) != 0, is_resizable) << "the Maximize button";
        EXPECT_EQ(window->ContentSizeInUnits(), opened) << "the content kept to the pixel";
    }

    // Resizable and maximized: made resizable again it stays maximized at its size.
    ShowWindow(hwnd, SW_MAXIMIZE);
    RunFor(*platform, 0.1);
    ASSERT_NE(IsZoomed(hwnd), FALSE);
    RECT maximized{};
    GetWindowRect(hwnd, &maximized);
    ASSERT_TRUE(window->SetUserResizable(true, {200, 150}, {900, 700}));
    RunFor(*platform, 0.05);
    EXPECT_NE(IsZoomed(hwnd), FALSE) << "still maximized, resizable";
    EXPECT_NE(IsWindowVisible(hwnd), FALSE);
    RECT now{};
    GetWindowRect(hwnd, &now);
    EXPECT_TRUE(EqualRect(&now, &maximized) != FALSE) << "a maximized window's size is not set";
    EXPECT_NE(GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_MAXIMIZEBOX, 0) << "and keeps its Maximize button";

    // Made fixed while maximized: restored, not left maximized with no button to restore it by.
    ASSERT_TRUE(window->SetUserResizable(false, {200, 150}, {900, 700}));
    RunFor(*platform, 0.05);
    EXPECT_EQ(IsZoomed(hwnd), FALSE) << "restored when it can no longer be maximized";
    EXPECT_NE(IsWindowVisible(hwnd), FALSE);
    EXPECT_EQ(GetWindowLongPtrW(hwnd, GWL_STYLE) & (WS_MAXIMIZEBOX | WS_THICKFRAME), 0);
    EXPECT_EQ(window->ContentSizeInUnits(), opened) << "back at the size it had before it was maximized";
}
#endif

#if defined(__linux__)
TEST(AppPlatform, AWindowsOwnResizeAndCloseAreToldAndItClosesWhenTheAppDestroysIt)
{
    // The window manager's resize reaches resized_in_units in pixels, exact, for a window with no child window - made
    // here as a window manager makes one, by resizing the X window from another connection - and its close button as
    // a WM_DELETE_WINDOW message reaches `closing`, which does not close it: destroying the AppWindow does, and tells
    // nothing.
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    Display *display = XOpenDisplay(nullptr);
    ASSERT_NE(display, nullptr);
    std::vector<std::pair<int, int>> told_units;
    int                              closings = 0;
    reckless::app::WindowOptions     options;
    options.title            = "Reckless Platform Test";
    options.width            = 320;
    options.height           = 200;
    options.resized_in_units = [&told_units](int width, int height) { told_units.emplace_back(width, height); };
    options.closing          = [&closings] { ++closings; };
    auto window              = platform->OpenWindow(options);
    ASSERT_NE(window, nullptr);
    RunFor(*platform, 0.1);
    ASSERT_TRUE(window->SetUserResizable(true, {200, 150}, {900, 700}));
    RunFor(*platform, 0.08);
    const auto id = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(window->Handle()));
    XResizeWindow(display, id, 541, 333);
    XFlush(display);
    EXPECT_TRUE(RunUntil(*platform, [&told_units] { return !told_units.empty(); }));
    ASSERT_FALSE(told_units.empty());
    EXPECT_EQ(told_units.back(), (std::pair<int, int>{541, 333})) << "the person's size, in pixels, exactly";
    EXPECT_EQ(window->ContentSizeInUnits(), (reckless::gfx::PointI{541, 333}));

    XEvent close{};
    close.xclient.type         = ClientMessage;
    close.xclient.window       = id;
    close.xclient.message_type = XInternAtom(display, "WM_PROTOCOLS", False);
    close.xclient.format       = 32;
    close.xclient.data.l[0]    = static_cast<long>(XInternAtom(display, "WM_DELETE_WINDOW", False));
    close.xclient.data.l[1]    = CurrentTime;
    XSendEvent(display, id, False, NoEventMask, &close);
    XFlush(display);
    EXPECT_TRUE(RunUntil(*platform, [&closings] { return closings > 0; })) << "the close told to the app";
    EXPECT_EQ(closings, 1);
    window.reset(); // the app closes it, from outside the event
    EXPECT_EQ(closings, 1) << "destroying the window tells nothing";
    XSync(display, False);
    XWindowAttributes gone{};
    EXPECT_EQ(XGetWindowAttributes(display, id, &gone), 0) << "the native window is gone";
    XCloseDisplay(display);
}

TEST(AppPlatform, ADescriptorWatchedForTheAppIsPolledByTheLoopUntilItIsUnwatched)
{
    // What VST3's IRunLoop::registerEventHandler asks of a Linux host: the loop calls back whenever the descriptor is
    // readable, level triggered, and stops at once when the watch is taken back, from inside the callback too.
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    ASSERT_TRUE(platform->CanWatchFileDescriptors());
    EXPECT_EQ(platform->WatchFileDescriptor(-1, [] {}), 0) << "no such descriptor";
    int fds[2];
    ASSERT_EQ(pipe(fds), 0);
    int calls = 0;
    int token = 0;
    token     = platform->WatchFileDescriptor(fds[0], [&] {
        if (++calls == 3)
        {
            platform->UnwatchFileDescriptor(token); // from inside its own callback
        }
    });
    EXPECT_NE(token, 0);
    RunFor(*platform, 0.04);
    EXPECT_EQ(calls, 0) << "nothing readable, nothing called";
    ASSERT_EQ(write(fds[1], "x", 1), 1);
    EXPECT_TRUE(RunUntil(*platform, [&calls] { return calls >= 3; })) << "never read, so readable each turn";
    RunFor(*platform, 0.06);
    EXPECT_EQ(calls, 3) << "unwatched inside the third call: no fourth";
    platform->UnwatchFileDescriptor(token); // again, and one never given, are ignored
    platform->UnwatchFileDescriptor(424242);
    close(fds[0]);
    close(fds[1]);
}
#endif

#if !defined(__APPLE__) // the Mac's is test_app_terminate_mac.mm
TEST(AppPlatform, AnAppAskedAtItsCloseButtonGoesOnUntilItEndsItself)
{
    // The app runner on the real platform: the window's own close button - and on Linux then SIGTERM, whose quit
    // handler is the platform's - asks the app, which is not ready, and the loop goes on until the app's own Quit.
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);

    /** A child window that draws nothing: the app's views are never shown. */
    class QuietChild final : public reckless::window::ChildWindow
    {
      public:
        void SetScale(float scale) override
        {
            static_cast<void>(scale);
        }

        void SetFrameCallback(std::function<void()> callback) override
        {
            frame_ = std::move(callback);
        }

      private:
        std::function<void()> frame_; ///< RunApp's frame callback, never called
    };

    reckless::view::View root;
    root.SetBounds({320, 240});
    int                        asked = 0, ended = 0, ended_while_asked = -1;
    reckless::app::AppRunHooks hooks;
    hooks.on_end_query = [&] {
        if (++asked == kAskings)
        {
            platform->CallSoon([&] {
                ended_while_asked = ended;
                platform->Quit();
            });
        }
#if defined(__linux__)
        else
        {
            platform->CallSoon([] { raise(SIGTERM); });
        }
#endif
        return reckless::app::EndAnswer::kNotYet;
    };
    hooks.on_end  = [&](std::optional<std::pair<int, int>>) { ++ended; };
    hooks.on_open = [&](reckless::app::AppWindow &window) { platform->CallSoon([&window] { PressClose(window); }); };
    const auto make_child = [](void *, reckless::view::View &, int, int, float,
                               std::unique_ptr<reckless::window::RunLoop>) { return std::make_unique<QuietChild>(); };
    EXPECT_EQ(reckless::app::RunApp(*platform, root, {320, 240}, {}, "Asked Test", "0.0.0", make_child, hooks), 0);
    EXPECT_EQ(asked, kAskings);
    EXPECT_EQ(ended_while_asked, 0) << "not ready: the app had not ended";
    EXPECT_EQ(ended, 1);
}
#endif

TEST(AppPlatform, AWindowThatDidNotAskNeverGoesFullScreen)
{
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    int                          changes = 0;
    reckless::app::WindowOptions options;
    options.title                                          = "Reckless Platform Test";
    options.width                                          = 320;
    options.height                                         = 200;
    options.constrain                                      = [](reckless::gfx::PointF proposed) { return proposed; };
    options.full_screen_changed                            = [&changes](bool) { ++changes; };
    const std::unique_ptr<reckless::app::AppWindow> window = platform->OpenWindow(options);
    ASSERT_NE(window, nullptr);
    EXPECT_FALSE(window->CanGoFullScreen());
    EXPECT_FALSE(window->EnterFullScreen());
    EXPECT_FALSE(window->IsFullScreen());
    EXPECT_EQ(changes, 0);

    options.may_go_full_screen                             = true;
    options.dialog                                         = true;
    options.owner                                          = window.get();
    const std::unique_ptr<reckless::app::AppWindow> dialog = platform->OpenWindow(options);
    ASSERT_NE(dialog, nullptr);
    EXPECT_FALSE(dialog->CanGoFullScreen()) << "a dialog never goes full screen, whatever it asks";
}

TEST(AppPlatform, AWindowGoesFullScreenOverItsDisplayAndComesBackToItsOwnPlaceAndSize)
{
#if defined(__APPLE__)
    GTEST_SKIP() << "a Mac's full screen is AppKit's animation into a space of its own, which is the person's";
#else
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    std::vector<std::pair<int, int>> told;
    std::vector<bool>                changes;
    reckless::app::WindowOptions     options;
    options.title               = "Reckless Platform Test";
    options.width               = 320;
    options.height              = 200;
    options.may_go_full_screen  = true;
    options.constrain           = [](reckless::gfx::PointF proposed) { return proposed; };
    options.resized             = [&told](int width, int height) { told.emplace_back(width, height); };
    options.full_screen_changed = [&changes](bool is_full_screen) { changes.push_back(is_full_screen); };
    const std::unique_ptr<reckless::app::AppWindow> window = platform->OpenWindow(options);
    ASSERT_NE(window, nullptr);
    ASSERT_TRUE(window->CanGoFullScreen());
    RunFor(*platform, 0.3);
    told.clear(); // whatever a window manager did as it took the window on
    const std::pair<int, int>   place   = window->Position();
    const reckless::gfx::PointI largest = window->LargestContent();
#if defined(_WIN32)
    const auto hwnd = static_cast<HWND>(window->Handle());
    RECT       windowed{};
    GetWindowRect(hwnd, &windowed);
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
#endif

    ASSERT_TRUE(window->EnterFullScreen());
    EXPECT_TRUE(window->IsFullScreen());
    EXPECT_FALSE(window->EnterFullScreen()) << "full screen already: nothing done";
    ASSERT_TRUE(RunUntil(*platform, [&] { return !changes.empty(); })) << "the change told";
    EXPECT_EQ(changes, (std::vector<bool>{true}));
    ASSERT_TRUE(RunUntil(*platform, [&] { return !told.empty() && told.back().first > 320; }))
        << "told as a resize at the display's size";
    EXPECT_GT(told.back().second, 200);
    EXPECT_EQ(window->Position(), place) << "where it stood, to come back to";
    EXPECT_EQ(window->LargestContent(), largest) << "what the display takes of a window, as before";
#if defined(_WIN32)
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    ASSERT_TRUE(GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor));
    RECT covered{};
    GetWindowRect(hwnd, &covered);
    EXPECT_TRUE(EqualRect(&covered, &monitor.rcMonitor) != FALSE) << "the whole monitor, the task bar's part too";
    RECT client{};
    GetClientRect(hwnd, &client);
    EXPECT_EQ(client.right, monitor.rcMonitor.right - monitor.rcMonitor.left) << "no frame left round the content";
    EXPECT_EQ(client.bottom, monitor.rcMonitor.bottom - monitor.rcMonitor.top);
    EXPECT_EQ(GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION, 0) << "no title bar";
    const float scale = window->Scale();
    EXPECT_EQ(told.back(),
              (std::pair<int, int>{static_cast<int>(std::lround(static_cast<float>(client.right) / scale)),
                                   static_cast<int>(std::lround(static_cast<float>(client.bottom) / scale))}))
        << "the monitor's pixels in design units at its scale";
    // Held full screen for a person's look, or a screenshot's, where RECKLESS_TEST_FULL_SCREEN_HOLD gives the seconds:
    // nothing CI sets.
    if (char hold[32] = {}; GetEnvironmentVariableA("RECKLESS_TEST_FULL_SCREEN_HOLD", hold, sizeof(hold)) > 0)
    {
        RunFor(*platform, std::atof(hold));
    }
#endif

    ASSERT_TRUE(window->LeaveFullScreen());
    EXPECT_FALSE(window->IsFullScreen());
    ASSERT_TRUE(RunUntil(*platform, [&] { return changes.size() == 2; }));
    EXPECT_EQ(changes, (std::vector<bool>{true, false}));
    ASSERT_TRUE(RunUntil(*platform, [&] { return told.back() == std::pair<int, int>{320, 200}; }))
        << "its own size again, told as a resize";
    RunUntil(*platform, [&] { return window->Position() == place; });
    EXPECT_EQ(window->Position(), place) << "and its own place";
#if defined(_WIN32)
    RECT back{};
    GetWindowRect(hwnd, &back);
    EXPECT_TRUE(EqualRect(&back, &windowed) != FALSE) << "the frame it had, to the pixel";
    EXPECT_EQ(GetWindowLongPtrW(hwnd, GWL_STYLE), style) << "and the style";
#endif
#endif
}

#if defined(_WIN32)
// A window's place put back where it was read from, and the screens' areas in the same pixels: on Windows both are
// the virtual desktop's physical pixels (the process is per-monitor DPI aware), the window rectangle's top left
// against each monitor's work area. Skipped where the session has no monitor to enumerate - a runner that is a
// service on a window station that shows nothing - and failed, as the window suites are, where a window is required.
TEST(AppPlatform, AWindowsPositionReadAndPutBackLandsWhereItWasAndIsOnAScreenArea)
{
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    const std::vector<reckless::gfx::RectI> areas = platform->ScreenAreas();
    if (areas.empty())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "a window was promised, and the session has no monitor";
        }
        GTEST_SKIP() << "no monitor in this session (a service's window station)";
    }
    reckless::app::WindowOptions options;
    options.title                                          = "Reckless Platform Test";
    options.width                                          = 320;
    options.height                                         = 200;
    options.constrain                                      = [](reckless::gfx::PointF proposed) { return proposed; };
    const std::unique_ptr<reckless::app::AppWindow> window = platform->OpenWindow(options);
    ASSERT_NE(window, nullptr);
    RunFor(*platform, 0.3);

    const std::pair<int, int> place = window->Position();
    const bool is_on_an_area = std::any_of(areas.begin(), areas.end(), [&place](const reckless::gfx::RectI &area) {
        return place.first >= area.x() && place.first < area.x() + area.width() && place.second >= area.y() &&
               place.second < area.y() + area.height();
    });
    EXPECT_TRUE(is_on_an_area) << "the window's top left " << place.first << "," << place.second
                               << " is inside one of the screens' work areas";

    EXPECT_TRUE(window->SetPosition(place.first, place.second));
    EXPECT_EQ(window->Position(), place) << "read and put back, it lands where it was";
    const auto hwnd = static_cast<HWND>(window->Handle());
    RECT       frame{};
    GetWindowRect(hwnd, &frame);
    EXPECT_EQ(std::make_pair(static_cast<int>(frame.left), static_cast<int>(frame.top)), place)
        << "Position is the window rectangle's top left, which is what SetPosition places";

    const std::pair<int, int> moved{place.first + 24, place.second + 16};
    EXPECT_TRUE(window->SetPosition(moved.first, moved.second));
    EXPECT_EQ(window->Position(), moved);
    EXPECT_TRUE(window->SetPosition(place.first, place.second));
    EXPECT_EQ(window->Position(), place) << "and put back again";
}
#endif

#if defined(__linux__)
TEST(AppPlatform, WithNoDisplayThePlatformSaysItCannotTellTheLargestContentRatherThanEndingTheProcess)
{
    // An app asks how large its window may be before it opens one (AppRun), and a run with no display - an app's
    // --smoke under ssh, DISPLAY unset - reached the screen's work area through a null connection and ended on
    // SIGSEGV (Sentinel's app_smoke, a Dell Precision 5530, 2026-11-09). With no display there is no screen to fit: {0,
    // 0}, which AppPlatform's contract says is no limit known.
    const char *const was  = std::getenv("DISPLAY");
    const std::string kept = was != nullptr ? was : "";
    const bool        had  = was != nullptr;
    unsetenv("DISPLAY");
    {
        const std::unique_ptr<reckless::app::AppPlatform> platform =
            reckless::app::AppPlatform::Create("RecklessPlatformTest", {});
        ASSERT_NE(platform, nullptr);
        reckless::app::WindowOptions options;
        options.width  = 320;
        options.height = 200;
        EXPECT_EQ(platform->LargestContent(options), (reckless::gfx::PointI{0, 0}));
        EXPECT_TRUE(platform->ScreenAreas().empty()) << "no display, so no screens to name";
    }
    if (had)
    {
        setenv("DISPLAY", kept.c_str(), 1);
    }
}

namespace
{
/** Whether a window manager runs on `display`: one that says it is there (_NET_SUPPORTING_WM_CHECK on the root).
    @param display  a connection of the test's own
    @return         true on a person's desktop; false on xvfb-run's bare server */
bool HasWindowManager(Display *display)
{
    Atom           type   = 0;
    int            format = 0;
    unsigned long  items  = 0;
    unsigned long  after  = 0;
    unsigned char *data   = nullptr;
    const bool     has =
        XGetWindowProperty(display, DefaultRootWindow(display), XInternAtom(display, "_NET_SUPPORTING_WM_CHECK", False),
                           0, 1, False, XA_WINDOW, &type, &format, &items, &after, &data) == Success &&
        data != nullptr && items == 1;
    if (data != nullptr)
    {
        XFree(data);
    }
    return has;
}
} // namespace

TEST(AppPlatform, AWindowPutBackWhereItStandsStaysAndOnePutElsewhereGoesThere)
{
    // SetPosition is Position's exact inverse - on Linux the client area's top left - so a place read and put back is
    // where the window stood, under a window manager that draws a title bar over it as under none, and a place inside
    // the main display's area is where the window goes, once the window manager has placed it.
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    reckless::app::WindowOptions options;
    options.title                                          = "Reckless Platform Test";
    options.width                                          = 320;
    options.height                                         = 200;
    const std::unique_ptr<reckless::app::AppWindow> window = platform->OpenWindow(options);
    ASSERT_NE(window, nullptr);
    RunFor(*platform, 0.5); // shown, and placed by any window manager
    const std::pair<int, int> stood = window->Position();
    ASSERT_TRUE(window->SetPosition(stood.first, stood.second));
    RunFor(*platform, 0.5);
    EXPECT_EQ(window->Position(), stood) << "a place read and put back is where it was";

    const std::vector<reckless::gfx::RectI> areas = platform->ScreenAreas();
    ASSERT_FALSE(areas.empty()) << "a display has at least one screen";
    const reckless::gfx::RectI main_area = areas.front();
    const std::pair<int, int>  target{main_area.x() + main_area.width() / 4, main_area.y() + main_area.height() / 4};
    ASSERT_NE(target, stood) << "a place to go that is not where the window stands";
    ASSERT_TRUE(window->SetPosition(target.first, target.second));
    EXPECT_TRUE(RunUntil(*platform, [&window, target] { return window->Position() == target; }))
        << "where it went: " << window->Position().first << ", " << window->Position().second;
}

TEST(AppPlatform, TheScreensAreRandrsMonitorsThePrimaryFirstEachHeldToWhatTheWindowManagerLeaves)
{
    const std::unique_ptr<reckless::app::AppPlatform> platform = PlatformOrNull();
    REQUIRE_PLATFORM(platform);
    Display *const display = XOpenDisplay(nullptr);
    ASSERT_NE(display, nullptr);
    const ::Window                          root = DefaultRootWindow(display);
    const reckless::gfx::RectI              whole{0, 0, DisplayWidth(display, DefaultScreen(display)),
                                                  DisplayHeight(display, DefaultScreen(display))};
    const std::vector<reckless::gfx::RectI> areas = platform->ScreenAreas();
    ASSERT_FALSE(areas.empty()) << "a server with RandR 1.5 names its monitors";
    if (HasWindowManager(display))
    {
        // A person's desktop, whose monitors and panels are the person's: only read. Each area is a part of the root.
        for (const reckless::gfx::RectI &area : areas)
        {
            EXPECT_FALSE(area.IsEmpty());
            EXPECT_TRUE(whole.Contains(area))
                << area.x() << ", " << area.y() << " " << area.width() << " x " << area.height();
        }
        XCloseDisplay(display);
        return;
    }
    // xvfb-run's bare server: one monitor over the whole screen, and no window manager to take a panel off it.
    EXPECT_EQ(areas, (std::vector<reckless::gfx::RectI>{whole}));
#if RECKLESS_TEST_MONITORS
    // Two monitors set up within it, the left the primary, as two panels side by side are, and a window manager's
    // word on what its panels leave said on the root as one would say it: the left display's own work area, as Mutter
    // and Muffin publish one display by display, and the desktop's one, 40 pixels off the bottom. A monitor set up
    // lasts as long as the connection that set it up, so all of it goes with this connection at the end.
    void *const library = dlopen("libXrandr.so.2", RTLD_NOW | RTLD_LOCAL);
    const auto  set_monitor =
        reinterpret_cast<decltype(&XRRSetMonitor)>(library != nullptr ? dlsym(library, "XRRSetMonitor") : nullptr);
    if (set_monitor == nullptr)
    {
        XCloseDisplay(display);
        GTEST_SKIP() << "no libXrandr to set monitors up with";
    }
    const int                  half = whole.width() / 2;
    const reckless::gfx::RectI left{0, 0, half, whole.height()};
    const reckless::gfx::RectI right{half, 0, whole.width() - half, whole.height()};
    for (const auto &[name, area, is_primary] :
         {std::tuple{"RecklessTestLeft", left, true}, std::tuple{"RecklessTestRight", right, false}})
    {
        XRRMonitorInfo monitor{};
        monitor.name    = XInternAtom(display, name, False);
        monitor.primary = is_primary ? True : False;
        monitor.x       = area.x();
        monitor.y       = area.y();
        monitor.width   = area.width();
        monitor.height  = area.height();
        monitor.mwidth  = area.width() / 4; // a millimetre a monitor must have, at about 100 dpi
        monitor.mheight = area.height() / 4;
        set_monitor(display, root, &monitor);
    }
    XSync(display, False);
    std::vector<reckless::gfx::RectI> named = platform->ScreenAreas();
    ASSERT_EQ(named.size(), 3u) << "the two set up and the screen's own";
    EXPECT_EQ(named.front(), left) << "the primary first";
    EXPECT_NE(std::find(named.begin(), named.end(), right), named.end());
    EXPECT_NE(std::find(named.begin(), named.end(), whole), named.end());

    const reckless::gfx::RectI left_work{0, 0, half, whole.height() - 100};
    const reckless::gfx::RectI desktop_work{0, 0, whole.width(), whole.height() - 40};
    const auto                 say = [display, root](const char *name, reckless::gfx::RectI area) {
        const long values[4] = {area.x(), area.y(), area.width(), area.height()};
        XChangeProperty(display, root, XInternAtom(display, name, False), XA_CARDINAL, 32, PropModeReplace,
                        reinterpret_cast<const unsigned char *>(values), 4);
    };
    say("_GTK_WORKAREAS_D0", left_work);
    say("_NET_WORKAREA", desktop_work);
    XSync(display, False);
    named = platform->ScreenAreas();
    XDeleteProperty(display, root, XInternAtom(display, "_GTK_WORKAREAS_D0", False));
    XDeleteProperty(display, root, XInternAtom(display, "_NET_WORKAREA", False));
    XCloseDisplay(display); // and the monitors with it
    ASSERT_EQ(named.size(), 3u);
    EXPECT_EQ(named.front(), left_work) << "the left display's own work area, which only it lies wholly inside";
    EXPECT_NE(std::find(named.begin(), named.end(), right.Intersection(desktop_work)), named.end())
        << "the right display has none of its own: the part of the desktop's work area on it";
    EXPECT_NE(std::find(named.begin(), named.end(), desktop_work), named.end())
        << "and the screen's own monitor the same, not the left display's area that lies inside it";
#else
    XCloseDisplay(display);
#endif
}
#endif

#if defined(__linux__)
// The numeric keypad's keys are named as the characters they are marked with and flagged as the keypad's, whatever Num
// Lock says (X sends the moving symbol at the key's first level with it off); the plus and minus are still '+' and '-',
// so a shortcut on either block is matched from both, and the keypad's Enter is Return, Insert is its own key. A key
// symbol that is no key of the table, and no printable character, names none.
TEST(AppLinuxKeys, KeypadKeysAreTheirCharactersFlaggedAsTheKeypads)
{
    using reckless::app::ShortcutKey;
    using reckless::app::ShortcutOfKeySym;
    const reckless::app::Shortcut plus = ShortcutOfKeySym(XK_KP_Add, 0);
    EXPECT_EQ(plus.key, ShortcutKey::kCharacter);
    EXPECT_EQ(plus.character, U'+');
    EXPECT_TRUE(plus.keypad);
    const reckless::app::Shortcut minus = ShortcutOfKeySym(XK_KP_Subtract, ControlMask);
    EXPECT_EQ(minus.character, U'-');
    EXPECT_TRUE(minus.primary);
    EXPECT_TRUE(reckless::app::Shortcut::Primary('-').Matches(minus));
    const reckless::app::Shortcut main_plus = ShortcutOfKeySym(XK_plus, 0);
    EXPECT_EQ(main_plus.key, plus.key) << "the keypad's plus and the main key's are the same shortcut";
    EXPECT_EQ(main_plus.character, plus.character);
    EXPECT_FALSE(main_plus.keypad);
    EXPECT_TRUE(reckless::app::Shortcut::Primary('+').Matches(ShortcutOfKeySym(XK_KP_Add, ControlMask)));

    const KeySym with_num_lock[]    = {XK_KP_0, XK_KP_1, XK_KP_2, XK_KP_3, XK_KP_4,
                                       XK_KP_5, XK_KP_6, XK_KP_7, XK_KP_8, XK_KP_9};
    const KeySym without_num_lock[] = {XK_KP_Insert, XK_KP_End,   XK_KP_Down, XK_KP_Page_Down, XK_KP_Left,
                                       XK_KP_Begin,  XK_KP_Right, XK_KP_Home, XK_KP_Up,        XK_KP_Page_Up};
    for (int digit = 0; digit <= 9; ++digit)
    {
        for (const KeySym symbol : {with_num_lock[digit], without_num_lock[digit]})
        {
            const reckless::app::Shortcut stroke = ShortcutOfKeySym(symbol, 0);
            EXPECT_EQ(stroke.key, ShortcutKey::kCharacter) << digit;
            EXPECT_EQ(stroke.character, U'0' + digit) << digit;
            EXPECT_TRUE(stroke.keypad) << digit;
        }
    }
    EXPECT_EQ(ShortcutOfKeySym(XK_KP_Decimal, 0).character, U'.');
    EXPECT_EQ(ShortcutOfKeySym(XK_KP_Delete, 0).character, U'.');
    EXPECT_EQ(ShortcutOfKeySym(XK_KP_Multiply, 0).character, U'*');
    EXPECT_EQ(ShortcutOfKeySym(XK_KP_Divide, 0).character, U'/');
    EXPECT_TRUE(ShortcutOfKeySym(XK_KP_Divide, 0).keypad);

    const reckless::app::Shortcut enter = ShortcutOfKeySym(XK_KP_Enter, 0);
    EXPECT_EQ(enter.key, ShortcutKey::kReturn);
    EXPECT_TRUE(enter.keypad);
    EXPECT_FALSE(ShortcutOfKeySym(XK_Return, 0).keypad);
    EXPECT_EQ(ShortcutOfKeySym(XK_Insert, 0).key, ShortcutKey::kInsert);
    EXPECT_EQ(ShortcutOfKeySym(XK_Left, 0).key, ShortcutKey::kLeft) << "the arrows are not the keypad's";
    EXPECT_FALSE(ShortcutOfKeySym(XK_Left, 0).keypad);
    EXPECT_EQ(ShortcutOfKeySym(XK_Shift_L, 0).key, ShortcutKey::kNone);
}
#endif
