// An app's shell (app/AppRun.h, AppRoot.h, AppTheme.h, AppWidgets.h, AppUpdates.h) on the suites' own platform
// (tests/FakeAppPlatform.h) with a child window of the suite's own: the command line read, the window opened round the
// root, titled and sized, its frames and its smoke run, its resizes followed; the root's zoom and its tooltip; the
// widgets as a person drives them; the theme's palette; the update check switched off by the environment. And the two
// seams a product opts in through on the window it is handed - the raw keys, and how the frame callback is paced
// (window/FramePacing.h) - including what a window that implements neither answers.
#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "AppRoot.h"
#include "AppRun.h"
#include "AppTheme.h"
#include "AppUpdates.h"
#include "AppWidgets.h"
#include "FakeAppPlatform.h"
#include "MenuBar.h"
#include "ScratchPath.h"

namespace
{
using reckless::app::AppOptions;
using reckless::test::FakeAppPlatform;

/** A theme of the suite's own, every color different. */
reckless::app::Theme SuiteTheme()
{
    using reckless::gfx::Color;
    return {Color(0xff101010u), Color(0xff202020u), Color(0xff303030u), Color(0xff404040u),
            Color(0xffe0e0e0u), Color(0xffa0a0a0u), Color(0xff606060u), Color(0xffe0a040u),
            Color(0xff806020u), Color(0xff40c040u), Color(0xffc04040u)};
}

/** A child window of the suite's own: its frame callback kept for the suite to call, its scales counted. */
class SuiteChild final : public reckless::window::ChildWindow
{
  public:
    void SetScale(float scale) override
    {
        scales.push_back(scale);
    }

    void SetFrameCallback(std::function<void()> callback) override
    {
        frame = std::move(callback);
    }

    void HandOnKeysTo(void *top_level) override
    {
        handed_to.push_back(top_level);
    }

    void SetRawKeyCallback(reckless::window::RawKeyCallback callback) override
    {
        raw_key = std::move(callback);
    }

    std::function<void()>            frame;     ///< the frame callback RunApp set
    std::vector<float>               scales;    ///< every scale set
    std::vector<void *>              handed_to; ///< every window the keys its views do not take were handed on to
    reckless::window::RawKeyCallback raw_key;   ///< the raw key callback its owner set; empty where none asked
};

/** A view of fixed content, with a tooltip. */
class Tipped final : public reckless::view::View
{
  public:
    Tipped()
    {
        tooltip = "A tip";
    }
};
} // namespace

TEST(AppOptions, SmokeTakesAnOptionalCountAndEverythingElseIsKeptInOrder)
{
    const AppOptions plain = reckless::app::ParseAppOptions({});
    EXPECT_FALSE(plain.is_smoke);
    EXPECT_EQ(plain.smoke_frames, 30);

    const AppOptions counted = reckless::app::ParseAppOptions({"--smoke", "12", "game.pgn"});
    EXPECT_TRUE(counted.is_smoke);
    EXPECT_EQ(counted.smoke_frames, 12);
    EXPECT_EQ(counted.unknown, std::vector<std::string>({"game.pgn"}));

    const AppOptions uncounted = reckless::app::ParseAppOptions({"--simulate", "--smoke", "-5", "x"});
    EXPECT_TRUE(uncounted.is_smoke);
    EXPECT_EQ(uncounted.smoke_frames, 30) << "a count under one is no count";
    EXPECT_EQ(uncounted.unknown, std::vector<std::string>({"--simulate", "-5", "x"}));

    EXPECT_EQ(reckless::app::ParseAppOptions({"--smoke", "7x"}).smoke_frames, 30);
    EXPECT_EQ(reckless::app::ParseAppOptions({"--smoke", ""}).smoke_frames, 30);
}

TEST(RunApp, ASmokeRunOpensTheWindowRoundTheRootDrawsItsFramesAndEnds)
{
    FakeAppPlatform      platform;
    reckless::view::View root;
    root.SetBounds({800, 600});
    SuiteChild                        *child  = nullptr;
    int                                frames = 0;
    std::optional<std::pair<int, int>> ended;
    std::string                        opened_title;

    reckless::app::AppRunHooks hooks;
    hooks.on_frame = [&](double seconds) {
        ++frames;
        EXPECT_GE(seconds, 0.0);
        EXPECT_LE(seconds, 0.1);
    };
    hooks.on_open = [&](reckless::app::AppWindow &window) {
        ASSERT_EQ(platform.windows().size(), 1u);
        opened_title = platform.windows().front()->options().title;
        EXPECT_EQ(&window, platform.windows().front());
    };
    hooks.on_end = [&](std::optional<std::pair<int, int>> position) { ended = position; };

    const auto make_child = [&](void *parent, reckless::view::View &shown, int width, int height, float scale,
                                std::unique_ptr<reckless::window::RunLoop>) {
        EXPECT_EQ(parent, platform.windows().front()->Handle());
        EXPECT_EQ(&shown, &root);
        EXPECT_EQ(width, 800);
        EXPECT_EQ(height, 600);
        EXPECT_EQ(scale, 1.0f);
        auto made = std::make_unique<SuiteChild>();
        child     = made.get();
        // The display's frames, once the loop runs: more than the smoke run asks for, which stops at its count.
        platform.CallSoon([&] {
            for (int i = 0; i < 40 && child->frame; ++i)
            {
                child->frame();
            }
        });
        return made;
    };

    AppOptions options   = reckless::app::ParseAppOptions({"--smoke", "25"});
    const int  exit_code = reckless::app::RunApp(platform, root, {400, 300}, options, "Suite App", "1.2.3", make_child,
                                                 hooks, std::pair<int, int>{30, 40});
    EXPECT_EQ(exit_code, 0);
    EXPECT_EQ(opened_title, "Suite App  v1.2.3");
    EXPECT_GE(frames, 25);
    ASSERT_TRUE(ended.has_value());
    EXPECT_EQ(*ended, (std::pair<int, int>{30, 40})) << "where the window stood";
    EXPECT_TRUE(platform.windows().empty()) << "the window closes as RunApp returns";
}

TEST(RunApp, AnAppWithAMenuBarHasItsWindowCarryItAndItsChildHandOnTheKeys)
{
    for (const bool has_menu_bar : {false, true})
    {
        FakeAppPlatform      platform;
        reckless::view::View root;
        root.SetBounds({300, 200});
        SuiteChild                *child       = nullptr;
        bool                       carries_bar = false;
        void                      *handle      = nullptr;
        std::vector<void *>        handed_to;
        reckless::app::AppRunHooks hooks;
        hooks.has_menu_bar = has_menu_bar;
        hooks.on_open      = [&](reckless::app::AppWindow &window) {
            carries_bar = platform.windows().front()->options().menu_bar;
            handle      = window.Handle();
        };
        hooks.on_end          = [&](std::optional<std::pair<int, int>>) { handed_to = child->handed_to; };
        const auto make_child = [&](void *, reckless::view::View &, int, int, float,
                                    std::unique_ptr<reckless::window::RunLoop>) {
            auto made = std::make_unique<SuiteChild>();
            child     = made.get();
            platform.CallSoon([&] {
                for (int i = 0; i < 5 && child->frame; ++i)
                {
                    child->frame();
                }
            });
            return made;
        };
        EXPECT_EQ(reckless::app::RunApp(platform, root, {100, 50}, reckless::app::ParseAppOptions({"--smoke", "3"}),
                                        "Suite App", "1.0.0", make_child, hooks),
                  0);
        EXPECT_EQ(carries_bar, has_menu_bar);
        EXPECT_EQ(handed_to, has_menu_bar ? std::vector<void *>{handle} : std::vector<void *>{})
            << "the keys no view takes handed on to the window only where it has a bar's shortcuts";
    }
}

TEST(RunApp, FilesTheSystemOpenedBeforeTheWindowExistedAreGivenOnceItDoesAndTheLaterOnesAsTheyCome)
{
    // macOS starts a program by document with an open-file event: the paths must reach a product that has its window
    // (never one that has none), the one that launched it first and each opened while it runs after, in order.
    FakeAppPlatform platform;
    platform.OpenFiles({"/docs/launch.rsp"}); // came with the launch, before RunApp made a window
    reckless::view::View root;
    root.SetBounds({300, 200});
    std::vector<std::string> log;
    SuiteChild              *child = nullptr;

    reckless::app::AppRunHooks hooks;
    hooks.on_open       = [&](reckless::app::AppWindow &) { log.push_back("window"); };
    hooks.on_open_files = [&](const std::vector<std::string> &paths) {
        EXPECT_EQ(platform.windows().size(), 1u) << "the window exists when a document is handed over";
        for (const std::string &path : paths)
        {
            log.push_back(path);
        }
    };
    const auto make_child = [&](void *, reckless::view::View &, int, int, float,
                                std::unique_ptr<reckless::window::RunLoop>) {
        auto made = std::make_unique<SuiteChild>();
        child     = made.get();
        platform.CallSoon([&] {
            platform.OpenFiles({"/docs/while-running-1.rsp", "/docs/while-running-2.rsp"}); // opened in the Finder
            for (int i = 0; i < 5 && child->frame; ++i)
            {
                child->frame();
            }
        });
        return made;
    };
    EXPECT_FALSE(platform.HasOpenFilesHandler());
    EXPECT_EQ(reckless::app::RunApp(platform, root, {100, 50}, reckless::app::ParseAppOptions({"--smoke", "3"}),
                                    "Suite App", "1.0.0", make_child, hooks),
              0);
    EXPECT_EQ(log, (std::vector<std::string>{"window", "/docs/launch.rsp", "/docs/while-running-1.rsp",
                                             "/docs/while-running-2.rsp"}));
    EXPECT_FALSE(platform.HasOpenFilesHandler()) << "the product's callback is taken back as the loop ends";
}

TEST(RunApp, AProductThatSetsNoOpenFilesCallbackAsksThePlatformForNoneAndTheFilesAreNotGiven)
{
    FakeAppPlatform      platform;
    reckless::view::View root;
    root.SetBounds({300, 200});
    bool        asked      = false;
    SuiteChild *child      = nullptr;
    const auto  make_child = [&](void *, reckless::view::View &, int, int, float,
                                 std::unique_ptr<reckless::window::RunLoop>) {
        auto made = std::make_unique<SuiteChild>();
        child     = made.get();
        platform.CallSoon([&] {
            asked = platform.HasOpenFilesHandler();
            for (int i = 0; i < 5 && child->frame; ++i)
            {
                child->frame();
            }
        });
        return made;
    };
    EXPECT_EQ(reckless::app::RunApp(platform, root, {100, 50}, reckless::app::ParseAppOptions({"--smoke", "3"}),
                                    "Suite App", "1.0.0", make_child),
              0);
    EXPECT_FALSE(asked) << "no handler is set, so the platform answers no open-file event, as before";
}

TEST(ChildWindowPacing, AWindowThatPacesNothingItselfAnswersThePlatformTimerAndSaysWhy)
{
    // The seam's default body (window/Window.h), held on every platform: a child window written against no display
    // clock - a suite's own, a host's, one on a platform that has none - answers the platform's timer and the reason,
    // so a product never has to ask whether its window implements this.
    using reckless::window::FramePacing;
    using reckless::window::FramePacingFallback;
    SuiteChild child;

    const reckless::window::FramePacingState unasked = child.FramePacingNow();
    EXPECT_EQ(unasked.pacing, FramePacing::kPlatformTimer);
    EXPECT_EQ(unasked.why, FramePacingFallback::kNotAsked) << "no one has asked it for anything";

    const reckless::window::FramePacingState default_request = child.SetFramePacing({});
    EXPECT_EQ(default_request.pacing, FramePacing::kPlatformTimer)
        << "a default request is what every window did before any of this existed";
    EXPECT_EQ(default_request.why, FramePacingFallback::kNotAsked);

    const reckless::window::FramePacingState asked = child.SetFramePacing({FramePacing::kDisplayClock, 4, 1, 5000});
    EXPECT_EQ(asked.pacing, FramePacing::kPlatformTimer);
    EXPECT_EQ(asked.why, FramePacingFallback::kNoDisplayClock) << "this window has no clock, and says so";
    EXPECT_EQ(asked.refresh_divisor, 0);
    EXPECT_EQ(asked.frames_a_second, 0.0);
    EXPECT_EQ(asked.lead_microseconds, 0) << "and keeps no lead: it has no blank to lead";
    EXPECT_EQ(child.DisplayModeHertz(), 0.0) << "and names no rate for a product to work a divisor out from";
}

TEST(RunApp, TheChildWindowIsHandedToTheProductWhichMayAskItForTheRawKeys)
{
    // An app on the shell reaches the child window its views are drawn in through on_child, before on_open and before
    // the loop runs, which is where a product that wants the raw keys asks for them (ChildWindow::SetRawKeyCallback).
    // A product that asks for nothing leaves the child window with no callback at all.
    for (const bool wants_raw_keys : {false, true})
    {
        FakeAppPlatform      platform;
        reckless::view::View root;
        root.SetBounds({300, 200});
        SuiteChild                                *child = nullptr;
        std::vector<reckless::window::RawKeyEvent> heard;
        bool                                       child_before_open = false;
        bool                                       had_callback      = false;
        reckless::app::AppRunHooks                 hooks;
        if (wants_raw_keys)
        {
            hooks.on_child = [&](reckless::window::ChildWindow &made) {
                made.SetRawKeyCallback([&](const reckless::window::RawKeyEvent &key) { heard.push_back(key); });
            };
        }
        hooks.on_open = [&](reckless::app::AppWindow &) {
            child_before_open = child != nullptr && (!wants_raw_keys || static_cast<bool>(child->raw_key));
        };
        // The child window goes as RunApp returns, so what it was given is taken here, while it is still there.
        reckless::window::RawKeyCallback given;
        hooks.on_end = [&](std::optional<std::pair<int, int>>) {
            had_callback = static_cast<bool>(child->raw_key);
            given        = child->raw_key;
        };
        const auto make_child = [&](void *, reckless::view::View &, int, int, float,
                                    std::unique_ptr<reckless::window::RunLoop>) {
            auto made = std::make_unique<SuiteChild>();
            child     = made.get();
            platform.CallSoon([&] {
                for (int i = 0; i < 5 && child->frame; ++i)
                {
                    child->frame();
                }
            });
            return made;
        };
        EXPECT_EQ(reckless::app::RunApp(platform, root, {100, 50}, reckless::app::ParseAppOptions({"--smoke", "3"}),
                                        "Suite App", "1.0.0", make_child, hooks),
                  0);
        EXPECT_TRUE(child_before_open) << "the child window is handed over before the window is opened to the person";
        EXPECT_EQ(had_callback, wants_raw_keys) << "nothing is asked of the child window unless the product asks";
        if (wants_raw_keys)
        {
            ASSERT_TRUE(static_cast<bool>(given));
            reckless::window::RawKeyEvent down;
            down.is_down           = true;
            down.physical_key_code = 0x39; // the space bar, as a Windows scan code names it
            given(down);
            down.is_repeat = true;
            given(down);
            ASSERT_EQ(heard.size(), 2u) << "every edge the window delivers reaches the product's own callback";
            EXPECT_TRUE(heard[0].is_down);
            EXPECT_FALSE(heard[0].is_repeat);
            EXPECT_TRUE(heard[1].is_repeat);
            EXPECT_EQ(heard[1].physical_key_code, 0x39u);
        }
        else
        {
            EXPECT_TRUE(heard.empty());
        }
    }
}

TEST(RunApp, ASmokeRunThatDrewTooFewFramesFailsAndNoWindowIsOne)
{
    FakeAppPlatform      platform;
    reckless::view::View root;
    root.SetBounds({200, 100});
    const auto make_child = [&](void *, reckless::view::View &, int, int, float,
                                std::unique_ptr<reckless::window::RunLoop>) {
        auto  made     = std::make_unique<SuiteChild>();
        auto *frame_of = made.get();
        platform.CallSoon([&platform, frame_of] {
            frame_of->frame();
            platform.Quit(); // the person closes it after one frame
        });
        return made;
    };
    EXPECT_EQ(reckless::app::RunApp(platform, root, {100, 50}, reckless::app::ParseAppOptions({"--smoke", "5"}),
                                    "Suite App", "0.0.0", make_child),
              3);

    platform.refuse_windows = true;
    EXPECT_EQ(reckless::app::RunApp(platform, root, {100, 50}, {}, "Suite App", "0.0.0", make_child), 1);

    FakeAppPlatform no_child_platform;
    EXPECT_EQ(reckless::app::RunApp(no_child_platform, root, {100, 50}, {}, "Suite App", "0.0.0",
                                    [](void *, reckless::view::View &, int, int, float,
                                       std::unique_ptr<reckless::window::RunLoop>) { return nullptr; }),
              1)
        << "a platform that opens a window Skia cannot draw in";
}

TEST(RunApp, TheRootFollowsTheWindowAsThePersonResizesItAndClosingItEndsTheLoop)
{
    FakeAppPlatform      platform;
    reckless::view::View root;
    root.SetBounds({640, 480});
    SuiteChild *child      = nullptr;
    const auto  make_child = [&](void *, reckless::view::View &, int, int, float,
                                 std::unique_ptr<reckless::window::RunLoop>) {
        auto made = std::make_unique<SuiteChild>();
        child     = made.get();
        platform.CallSoon([&] {
            const auto &options = platform.windows().front()->options();
            EXPECT_EQ(options.constrain(reckless::gfx::PointF{10.0f, 1000.0f}).x, 320.0f) << "never under the least";
            EXPECT_EQ(options.constrain(reckless::gfx::PointF{10.0f, 1000.0f}).y, 1000.0f);
            platform.windows().front()->Resize(900, 700);
            EXPECT_EQ(root.width(), 900);
            EXPECT_EQ(root.height(), 700);
            options.rescaled(1.5f);
            platform.windows().front()->Close();
        });
        return made;
    };
    EXPECT_EQ(reckless::app::RunApp(platform, root, {320, 240}, {}, "Suite App", "0.0.0", make_child), 0);
    EXPECT_EQ(root.width(), 900);
}

TEST(RunApp, AQuitFromOutsideAgreedToAtOnceRunsTheAppsEndingInsideTheRequestBeforeTheYesAndOnce)
{
    // The macOS app menu's Quit, the Dock's, a logout: AppKit answers inside -terminate: and ends the process from
    // there, so the loop never returns - the app's ending must run inside the request, before the yes.
    FakeAppPlatform      platform;
    reckless::view::View root;
    root.SetBounds({640, 480});
    int                        ended         = 0;
    bool                       is_requesting = false;
    bool                       was_in_request{false};
    bool                       had_process_ended{true};
    std::optional<bool>        reply_while_ending{true};
    reckless::app::AppRunHooks hooks;
    hooks.on_end = [&](std::optional<std::pair<int, int>>) {
        ++ended;
        was_in_request     = is_requesting;
        had_process_ended  = platform.HasProcessEnded();
        reply_while_ending = platform.TerminateReply(); // the app closes and saves here
    };
    const auto make_child = [&](void *, reckless::view::View &, int, int, float,
                                std::unique_ptr<reckless::window::RunLoop>) {
        platform.CallSoon([&] {
            is_requesting = true;
            EXPECT_TRUE(platform.RequestQuit());
            is_requesting = false;
        });
        return std::make_unique<SuiteChild>();
    };
    EXPECT_EQ(reckless::app::RunApp(platform, root, {320, 240}, {}, "Suite App", "0.0.0", make_child, hooks), 0);
    EXPECT_EQ(ended, 1) << "the ending runs once: not again after the loop";
    EXPECT_TRUE(was_in_request) << "the ending ran inside the request, never waiting for the loop to return";
    EXPECT_FALSE(had_process_ended) << "the ending ran before the process ended";
    EXPECT_FALSE(reply_while_ending.has_value()) << "no answer is given to the system while the app is still ending";
    ASSERT_TRUE(platform.TerminateReply().has_value());
    EXPECT_TRUE(*platform.TerminateReply()) << "the yes comes once the app's ending has run, so the process ends then";
    EXPECT_TRUE(platform.HasProcessEnded());
    EXPECT_FALSE(platform.RequestQuit()) << "the handler does not outlive the loop";
}

TEST(RunApp, AQuitFromOutsideThatTheAppsEndingDeclinesIsAnsweredNoAndTheLoopGoesOn)
{
    // An unsaved-changes card the person may cancel: the ending asks and does not stop the loop. The system is told no
    // at once (a logout shows the app refused), and the app ends later by its own choice with no further reply owed.
    FakeAppPlatform      platform;
    reckless::view::View root;
    root.SetBounds({640, 480});
    reckless::app::AppRunHooks hooks;
    std::optional<bool>        declined_reply;
    const auto                 make_child = [&](void *, reckless::view::View &, int, int, float,
                                                std::unique_ptr<reckless::window::RunLoop>) {
        platform.CallSoon([&] {
            platform.SetQuitHandler([] {}); // the app's ending, which asks a question and returns
            EXPECT_TRUE(platform.RequestQuit());
            declined_reply = platform.TerminateReply();
            platform.Quit(); // the person answers the card some other way, later
        });
        return std::make_unique<SuiteChild>();
    };
    EXPECT_EQ(reckless::app::RunApp(platform, root, {320, 240}, {}, "Suite App", "0.0.0", make_child, hooks), 0);
    ASSERT_TRUE(declined_reply.has_value());
    EXPECT_FALSE(*declined_reply) << "declined: the system is told no";
    ASSERT_TRUE(platform.TerminateReply().has_value());
    EXPECT_FALSE(*platform.TerminateReply()) << "and no yes follows it";
}

TEST(RunApp, AQuitFromOutsideHeldForAQuestionIsAnsweredYesAfterTheEndingOrNoOnCancel)
{
    for (const bool is_saved : {true, false})
    {
        // The app's ending asks the person and holds the system's request pending (a logout waits on the card). AppKit
        // waits in a nested loop of its own, so a yes cannot wait for the app's loop to return: the person's answer
        // runs the app's ending, once that answer's own call has returned, and then the yes.
        FakeAppPlatform      platform;
        reckless::view::View root;
        root.SetBounds({640, 480});
        reckless::app::AppRunHooks hooks;
        std::optional<bool>        reply_while_asking;
        std::optional<bool>        reply_after_answer;
        std::optional<bool>        reply_while_ending{true};
        bool                       is_answering       = false;
        bool                       was_in_answer      = false;
        bool                       had_process_ended  = true;
        int                        ended              = 0;
        int                        ended_after_answer = -1;
        hooks.on_end                                  = [&](std::optional<std::pair<int, int>>) {
            ++ended;
            was_in_answer      = is_answering;
            had_process_ended  = platform.HasProcessEnded();
            reply_while_ending = platform.TerminateReply();
        };
        const auto make_child = [&](void *, reckless::view::View &, int, int, float,
                                    std::unique_ptr<reckless::window::RunLoop>) {
            platform.CallSoon([&] {
                platform.SetQuitHandler([&platform] { platform.HoldQuitFromOutside(); });
                EXPECT_TRUE(platform.RequestQuit());
                reply_while_asking = platform.TerminateReply();
                platform.CallSoon([&] {
                    is_answering = true;
                    if (is_saved)
                    {
                        platform.Quit(); // Save: the app's ending and the yes follow, never inside this call
                    }
                    else
                    {
                        platform.DeclineQuitFromOutside(); // Cancel: the system is told no, the program runs on
                        reply_after_answer = platform.TerminateReply();
                        platform.CallSoon([&platform] { platform.Quit(); }); // the test ends the loop later
                    }
                    is_answering       = false;
                    ended_after_answer = ended;
                });
            });
            return std::make_unique<SuiteChild>();
        };
        EXPECT_EQ(reckless::app::RunApp(platform, root, {320, 240}, {}, "Suite App", "0.0.0", make_child, hooks), 0);
        EXPECT_FALSE(reply_while_asking.has_value()) << "no answer while the card is up";
        ASSERT_TRUE(platform.TerminateReply().has_value());
        EXPECT_EQ(*platform.TerminateReply(), is_saved)
            << (is_saved ? "yes, once, after the ending" : "no, never a yes");
        EXPECT_EQ(ended, 1) << "the ending runs once, whichever path reaches it";
        EXPECT_EQ(ended_after_answer, 0) << "the ending waits for the answer's own call to return";
        EXPECT_FALSE(was_in_answer);
        EXPECT_FALSE(had_process_ended) << "the ending runs before the process ends";
        if (is_saved)
        {
            EXPECT_FALSE(reply_while_ending.has_value()) << "and before the yes";
        }
        EXPECT_EQ(platform.HasProcessEnded(), is_saved) << "Save ends the process from inside the request";
        if (!is_saved)
        {
            ASSERT_TRUE(reply_after_answer.has_value());
            EXPECT_FALSE(*reply_after_answer);
        }
    }
}

TEST(RunApp, ACardCanceledInsideTheQuitHandlerIsAnsweredNoAtOnce)
{
    // A question answered before the handler returns (a scripted or instant one): the request must not be left pending.
    FakeAppPlatform      platform;
    reckless::view::View root;
    root.SetBounds({640, 480});
    std::optional<bool> reply;
    const auto          make_child = [&](void *, reckless::view::View &, int, int, float,
                                         std::unique_ptr<reckless::window::RunLoop>) {
        platform.CallSoon([&] {
            platform.SetQuitHandler([&platform] {
                platform.HoldQuitFromOutside();
                platform.DeclineQuitFromOutside();
            });
            EXPECT_TRUE(platform.RequestQuit());
            reply = platform.TerminateReply();
            platform.Quit();
        });
        return std::make_unique<SuiteChild>();
    };
    EXPECT_EQ(reckless::app::RunApp(platform, root, {320, 240}, {}, "Suite App", "0.0.0", make_child), 0);
    ASSERT_TRUE(reply.has_value());
    EXPECT_FALSE(*reply);
}

/** A RunApp whose app is asked before it ends (AppRunHooks::on_end_query), on the fake platform: what the app answers,
    how often it was asked and how often its ending ran. */
class AskedApp
{
  public:
    /** Runs the app: `begin` runs once the loop does.
        @param begin    what the person or the system does
        @param options  the command line's options
        @return         RunApp's exit code */
    int Run(std::function<void()> begin, const reckless::app::AppOptions &options = {})
    {
        reckless::view::View root;
        root.SetBounds({640, 480});
        hooks.on_end_query = [this] {
            ++asked;
            return answer();
        };
        hooks.on_end          = [this](std::optional<std::pair<int, int>>) { ++ended; };
        const auto make_child = [&](void *, reckless::view::View &, int, int, float,
                                    std::unique_ptr<reckless::window::RunLoop>) {
            platform.CallSoon(begin);
            return std::make_unique<SuiteChild>();
        };
        return reckless::app::RunApp(platform, root, {320, 240}, options, "Suite App", "0.0.0", make_child, hooks);
    }

    /** The person presses the window's close button. */
    void Close()
    {
        platform.windows().front()->Close();
    }

    FakeAppPlatform            platform; ///< the platform the app runs on
    reckless::app::AppRunHooks hooks;    ///< what RunApp is given
    int                        asked{0}; ///< the times the app was asked whether it may end
    int                        ended{0}; ///< the times its ending ran
    /** What the app does when it is asked, and its answer. */
    std::function<reckless::app::EndAnswer()> answer{[] { return reckless::app::EndAnswer::kNotYet; }};
};

TEST(RunApp, AnAppAskedBeforeItEndsAndReadyEndsAtOnce)
{
    for (const bool is_from_outside : {false, true})
    {
        AskedApp app;
        app.answer = [] { return reckless::app::EndAnswer::kEnd; };
        app.Run([&] {
            if (is_from_outside)
            {
                EXPECT_TRUE(app.platform.RequestQuit());
            }
            else
            {
                app.Close();
            }
        });
        EXPECT_EQ(app.asked, 1);
        EXPECT_EQ(app.ended, 1);
        EXPECT_EQ(app.platform.HasProcessEnded(), is_from_outside);
    }
}

TEST(RunApp, AnAppNotReadyWhenItsWindowIsClosedGoesOnAndEndsItselfLater)
{
    // Not only a question: an app may have something to finish - a scan it is stopping - and end once it has.
    AskedApp app;
    int      ended_when_asked = -1;
    int      windows_open     = 0;
    app.Run([&] {
        app.Close();
        app.platform.CallSoon([&] {
            ended_when_asked = app.ended;
            windows_open     = static_cast<int>(app.platform.windows().size());
            app.platform.Quit(); // finished: the app's own word, which nothing asks about
        });
    });
    EXPECT_EQ(app.asked, 1) << "asked for the close, and not for the app's own Quit";
    EXPECT_EQ(ended_when_asked, 0) << "the loop went on";
    EXPECT_EQ(windows_open, 1) << "with its window open";
    EXPECT_EQ(app.ended, 1);
}

TEST(RunApp, ASystemsRequestWhileAClosesQuestionIsUpIsSettledByTheOneAnswer)
{
    for (const bool is_saved : {true, false})
    {
        AskedApp            app;
        std::optional<bool> reply_while_asking{true};
        std::optional<bool> reply_after_answer;
        int                 ended_after_answer = -1;
        app.Run([&] {
            app.Close(); // the card goes up
            app.platform.CallSoon([&] {
                EXPECT_EQ(app.asked, 1);
                EXPECT_TRUE(app.platform.RequestQuit()); // and Cmd+Q, or a logout, comes while it is
                reply_while_asking = app.platform.TerminateReply();
                app.Close(); // and the close button again
                app.platform.CallSoon([&] {
                    EXPECT_EQ(app.asked, 3) << "asked at every request, so the app always knows of it";
                    if (is_saved)
                    {
                        app.platform.Quit();
                    }
                    else
                    {
                        app.platform.DeclineQuitFromOutside();
                        reply_after_answer = app.platform.TerminateReply();
                        ended_after_answer = app.ended;
                        app.platform.CallSoon([&] { app.platform.Quit(); }); // the test ends the loop later
                    }
                });
            });
        });
        EXPECT_FALSE(reply_while_asking.has_value()) << "held while the card is up";
        EXPECT_EQ(app.ended, 1) << "the ending runs once";
        ASSERT_TRUE(app.platform.TerminateReply().has_value());
        EXPECT_EQ(*app.platform.TerminateReply(), is_saved);
        EXPECT_EQ(app.platform.HasProcessEnded(), is_saved);
        if (!is_saved)
        {
            ASSERT_TRUE(reply_after_answer.has_value()) << "one cancel answers the request, at once";
            EXPECT_FALSE(*reply_after_answer);
            EXPECT_EQ(ended_after_answer, 0) << "and the app goes on";
        }
    }
}

TEST(RunApp, AnAnswerGivenInsideTheQuestionStandsThoughItReturnsNotYet)
{
    for (const bool is_agreed : {true, false})
    {
        AskedApp app;
        app.answer = [&] {
            if (is_agreed)
            {
                app.platform.Quit();
            }
            else
            {
                app.platform.DeclineQuitFromOutside();
            }
            return reckless::app::EndAnswer::kNotYet;
        };
        std::optional<bool> reply;
        app.Run([&] {
            EXPECT_TRUE(app.platform.RequestQuit());
            reply = app.platform.TerminateReply();
            if (!is_agreed)
            {
                app.platform.Quit(); // the test ends the loop
            }
        });
        ASSERT_TRUE(reply.has_value()) << "answered at once: the request is not left held";
        EXPECT_EQ(*reply, is_agreed);
        EXPECT_EQ(app.ended, 1);
    }
}

TEST(RunApp, NeitherASmokeRunNorASessionEndedByForceIsAsked)
{
    AskedApp smoke;
    smoke.Run([&] { smoke.Close(); }, reckless::app::ParseAppOptions({"--smoke", "3"}));
    EXPECT_EQ(smoke.asked, 0);
    EXPECT_EQ(smoke.ended, 1);

    AskedApp forced;
    int      ended_in_session = -1;
    forced.Run([&] {
        EXPECT_TRUE(forced.platform.EndSession());
        ended_in_session = forced.ended;
        forced.platform.Quit(); // the process would be gone: a failing run ends here rather than waiting for ever
    });
    EXPECT_EQ(forced.asked, 0) << "the process is about to go: there is nobody to answer";
    EXPECT_EQ(ended_in_session, 1) << "the app's ending ran before the session's end was answered";
    EXPECT_EQ(forced.ended, 1);
}

TEST(RunApp, ASessionQueryHeldForAQuestionShowsItsReasonUntilTheCardIsCanceled)
{
    FakeAppPlatform      platform;
    reckless::view::View root;
    root.SetBounds({640, 480});
    reckless::app::AppRunHooks hooks;
    bool                       has_unsaved = true;
    hooks.on_session_query = [&] { return has_unsaved ? std::string("Unsaved changes in Song") : std::string(); };
    std::string reason, reason_when_clean;
    bool        was_blocked = false, is_blocked_after_cancel = true;
    const auto  make_child = [&](void *, reckless::view::View &, int, int, float,
                                 std::unique_ptr<reckless::window::RunLoop>) {
        platform.CallSoon([&] {
            reason      = platform.QueryEndSession();
            was_blocked = platform.IsEndBlocked();
            platform.DeclineQuitFromOutside();
            is_blocked_after_cancel = platform.IsEndBlocked();
            has_unsaved             = false;
            reason_when_clean       = platform.QueryEndSession();
            platform.Quit();
        });
        return std::make_unique<SuiteChild>();
    };
    EXPECT_EQ(reckless::app::RunApp(platform, root, {320, 240}, {}, "Suite App", "0.0.0", make_child, hooks), 0);
    EXPECT_EQ(reason, "Unsaved changes in Song");
    EXPECT_TRUE(was_blocked);
    EXPECT_FALSE(is_blocked_after_cancel) << "the reason is taken away when the person cancels";
    EXPECT_TRUE(reason_when_clean.empty()) << "nothing to ask: the session may end";
}

TEST(RunApp, ASessionEndRunsTheAppsWholeEndingBeforeTheLoopHasEndedAndFallsBackToTheQuitAndTheAppsEnding)
{
    for (const bool has_hook : {true, false})
    {
        // Windows' WM_ENDSESSION: the process may end as soon as it is answered, before the loop does. With a hook of
        // its own the app's complete ending runs; without one, the quit and then the app's ending (`on_end`) run there
        // and then, once, and nothing is drawn after it.
        FakeAppPlatform      platform;
        reckless::view::View root;
        root.SetBounds({640, 480});
        int                        session_ends     = 0;
        int                        ended            = 0;
        int                        ended_in_session = -1;
        int                        frames           = 0;
        int                        frames_after_end = -1;
        SuiteChild                *child            = nullptr;
        reckless::app::AppRunHooks hooks;
        if (has_hook)
        {
            hooks.on_session_end = [&] { ++session_ends; };
        }
        hooks.on_end          = [&](std::optional<std::pair<int, int>>) { ++ended; };
        hooks.on_frame        = [&](double) { ++frames; };
        const auto make_child = [&](void *, reckless::view::View &, int, int, float,
                                    std::unique_ptr<reckless::window::RunLoop>) {
            auto made = std::make_unique<SuiteChild>();
            child     = made.get();
            platform.CallSoon([&] {
                EXPECT_TRUE(platform.EndSession());
                ended_in_session = ended;
                const int before = frames;
                child->frame(); // a frame the display asks for after the session's end
                frames_after_end = frames - before;
                if (has_hook)
                {
                    platform.Quit(); // the test ends the loop; the process would be gone by now
                }
            });
            return made;
        };
        EXPECT_EQ(reckless::app::RunApp(platform, root, {320, 240}, {}, "Suite App", "0.0.0", make_child, hooks), 0);
        EXPECT_EQ(session_ends, has_hook ? 1 : 0);
        EXPECT_EQ(ended_in_session, has_hook ? 0 : 1)
            << (has_hook ? "the app's own complete ending is all that runs there"
                         : "with no hook the app's ending runs before the session end is answered");
        EXPECT_EQ(frames_after_end, has_hook ? 1 : 0) << "nothing is drawn once the app has ended";
        EXPECT_EQ(ended, 1) << "once, whichever path reaches it";
        EXPECT_FALSE(platform.EndSession()) << "nothing outlives the loop";
    }
}

TEST(AppRoot, TheContentIsLaidOutAtTheWindowsSizeAndZoomedDownBelowItsLeast)
{
    reckless::view::View content;
    content.SetBounds({1000, 800});
    reckless::app::AppRoot root(content, SuiteTheme().Tooltip(), [] { return 0.0; }, {1000, 800});
    EXPECT_EQ(root.width(), 1000);

    root.SetBounds({1200, 900});
    EXPECT_EQ(content.width(), 1200) << "larger than its least: laid out at the window's size";
    EXPECT_EQ(content.height(), 900);
    EXPECT_FLOAT_EQ(root.zoom().zoom(), 1.0f);

    root.SetBounds({500, 600});
    EXPECT_FLOAT_EQ(root.zoom().zoom(), 0.5f) << "half the least's width: zoomed to a half";
    EXPECT_EQ(content.width(), 1000);
    EXPECT_EQ(content.height(), 1200);

    reckless::view::View   free_content;
    reckless::app::AppRoot free_root(free_content, SuiteTheme().Tooltip());
    free_root.SetBounds({300, 200});
    EXPECT_EQ(free_content.width(), 300) << "with no least, always the window's size";
    EXPECT_FLOAT_EQ(free_root.zoom().zoom(), 1.0f);
}

TEST(AppRoot, AFixedZoomHoldsTheContentAtItsDesignSizeUntilTheRootIsSizedToAnythingElse)
{
    reckless::view::View content;
    content.SetBounds({1000, 800});
    reckless::app::AppRoot root(content, SuiteTheme().Tooltip(), [] { return 0.0; }, {900, 700});
    root.SetBounds({1000, 800});
    EXPECT_FALSE(root.fixed_zoom().has_value()) << "none until the app sets one";

    const reckless::gfx::PointI size = root.SetFixedZoom({1000, 800}, 1.25f);
    EXPECT_EQ(size, (reckless::gfx::PointI{1250, 1000})) << "the design times the zoom";
    EXPECT_FALSE(root.fixed_zoom().has_value()) << "the root is not that size yet: the window sizes it";
    EXPECT_EQ(root.width(), 1000) << "the root's own size is not set";
    root.SetBounds({1250, 1000});
    ASSERT_TRUE(root.fixed_zoom().has_value());
    EXPECT_FLOAT_EQ(*root.fixed_zoom(), 1.25f);
    EXPECT_FLOAT_EQ(root.zoom().zoom(), 1.25f) << "drawn at exactly the zoom";
    EXPECT_EQ(content.width(), 1000) << "laid out at its design size, not the window's";
    EXPECT_EQ(content.height(), 800);

    EXPECT_EQ(root.SetFixedZoom({1000, 800}, 0.5f), (reckless::gfx::PointI{500, 400}));
    root.SetBounds({500, 400});
    EXPECT_FLOAT_EQ(root.zoom().zoom(), 0.5f) << "below the layout's least too: the design size, halved";
    EXPECT_EQ(content.width(), 1000);
    EXPECT_EQ(content.height(), 800);

    root.SetBounds({1200, 900}); // the person drags the frame
    EXPECT_FALSE(root.fixed_zoom().has_value()) << "another size lets the fixed zoom go";
    EXPECT_FLOAT_EQ(root.zoom().zoom(), 1.0f);
    EXPECT_EQ(content.width(), 1200) << "the layout's own again: at the window's size";
    root.SetBounds({500, 400});
    EXPECT_FALSE(root.fixed_zoom().has_value()) << "and coming back to that size does not bring it back";
    EXPECT_FLOAT_EQ(root.zoom().zoom(), 500.0f / 900.0f) << "the least zoomed down to fit";

    root.SetBounds({1000, 800});
    EXPECT_EQ(root.SetFixedZoom({1000, 800}, 1.0f), (reckless::gfx::PointI{1000, 800}));
    ASSERT_TRUE(root.fixed_zoom().has_value()) << "the root that size already: held at once, no resize to wait for";
    EXPECT_FLOAT_EQ(root.zoom().zoom(), 1.0f);
    EXPECT_EQ(root.SetFixedZoom({1380, 1120}, 0.75f), (reckless::gfx::PointI{1035, 840}));
}

TEST(RunApp, AnAppsOwnSizeTakesTheWindowOntoItsScreenAndTheRootAndTheChildFollow)
{
    FakeAppPlatform      platform;
    reckless::view::View content;
    content.SetBounds({800, 600});
    reckless::app::AppRoot     root(content, SuiteTheme().Tooltip(), [] { return 0.0; }, {800, 600});
    SuiteChild                *child  = nullptr;
    reckless::app::AppWindow  *window = nullptr;
    reckless::app::AppRunHooks hooks;
    hooks.on_open         = [&](reckless::app::AppWindow &opened) { window = &opened; };
    const auto make_child = [&](void *, reckless::view::View &, int, int, float,
                                std::unique_ptr<reckless::window::RunLoop>) {
        auto made = std::make_unique<SuiteChild>();
        child     = made.get();
        platform.CallSoon([&] {
            reckless::test::FakeAppWindow &fake = *platform.windows().front();
            fake.work_area                      = reckless::gfx::RectI{0, 0, 1600, 1000};
            EXPECT_EQ(window->LargestContent(), (reckless::gfx::PointI{1600, 1000}));
            const reckless::gfx::PointI size = root.SetFixedZoom({800, 600}, 1.5f);
            window->SetContentSizeOnScreen(size.x, size.y);
            EXPECT_EQ(root.width(), 1200) << "the root follows the window's size";
            EXPECT_EQ(root.height(), 900);
            ASSERT_TRUE(root.fixed_zoom().has_value());
            EXPECT_FLOAT_EQ(*root.fixed_zoom(), 1.5f);
            EXPECT_EQ(child->scales.size(), 1u) << "and the child window with it";
            EXPECT_EQ(window->Position(), (std::pair<int, int>{400, 100})) << "moved in from the edges it crossed";
            fake.Resize(1000, 700); // the person drags the frame
            EXPECT_FALSE(root.fixed_zoom().has_value());
            fake.Close();
        });
        return made;
    };
    EXPECT_EQ(reckless::app::RunApp(platform, root, {320, 240}, {}, "Suite App", "0.0.0", make_child, hooks,
                                    std::pair<int, int>{600, 300}),
              0);
}

TEST(AppRoot, ATipShowsWhenThePointerRestsOnAViewAndGoesWithAPress)
{
    reckless::view::View content;
    content.SetBounds({400, 300});
    Tipped tipped;
    tipped.SetBounds({100, 100, 80, 40});
    content.AddChild(tipped);
    double                      now = 10.0;
    reckless::app::AppRoot      root(content, SuiteTheme().Tooltip(), [&now] { return now; });
    reckless::view::MouseRouter router(root);

    router.Move({120.0f, 110.0f}, {});
    for (int i = 0; i < 10 && !root.tooltip().visible(); ++i)
    {
        now += 0.2;
        root.Frame();
    }
    EXPECT_TRUE(root.tooltip().visible()) << "after the delay";
    router.Down({120.0f, 110.0f}, 1, false, {});
    router.Up({120.0f, 110.0f}, {});
    now += 0.2;
    root.Frame();
    EXPECT_FALSE(root.tooltip().visible()) << "a press hides it";
}

TEST(AppWidgets, TheSliderFollowsThePointerAndTheWheelAndTellsEachNewValue)
{
    reckless::app::Slider slider(SuiteTheme(), 0, 10, 4);
    slider.SetBounds({0, 0, 116, 20});
    std::vector<int> told;
    slider.on_change = [&](int value) { told.push_back(value); };

    reckless::view::MouseEvent press;
    press.position = {116.0f, 10.0f};
    slider.MouseDown(press);
    EXPECT_EQ(slider.value(), 10);
    press.position = {8.0f, 10.0f};
    slider.MouseDrag(press);
    EXPECT_EQ(slider.value(), 0);
    reckless::view::MouseEvent wheel;
    wheel.wheel_y = 3.0f;
    EXPECT_TRUE(slider.MouseWheel(wheel));
    EXPECT_EQ(slider.value(), 1);
    slider.SetValue(99);
    EXPECT_EQ(slider.value(), 10) << "held to the range, and not told";
    EXPECT_EQ(told, (std::vector<int>{10, 0, 1}));
}

TEST(AppWidgets, ADisabledSliderThatDidNotAskToRefuseStillFollowsTheHand)
{
    reckless::app::Slider slider(SuiteTheme(), 0, 10, 4);
    slider.SetBounds({0, 0, 116, 20});
    slider.SetEnabled(false);

    reckless::view::MouseEvent press;
    press.position = {116.0f, 10.0f};
    slider.MouseEnter(press);
    EXPECT_EQ(slider.cursor, reckless::view::Cursor::kPointingHand);
    slider.MouseDown(press);
    EXPECT_EQ(slider.value(), 10);
    press.position = {0.0f, 10.0f};
    slider.MouseDrag(press);
    EXPECT_EQ(slider.value(), 0);
    reckless::view::MouseEvent wheel;
    wheel.wheel_y = 3.0f;
    EXPECT_TRUE(slider.MouseWheel(wheel));
    EXPECT_EQ(slider.value(), 1);
}

TEST(AppWidgets, ADisabledSliderThatAskedRefusesAPressADragAndTheWheel)
{
    reckless::app::Slider slider(SuiteTheme(), 0, 10, 4);
    slider.SetBounds({0, 0, 116, 20});
    std::vector<int> told;
    slider.on_change                  = [&](int value) { told.push_back(value); };
    slider.does_refuse_while_disabled = true;
    slider.SetEnabled(false);

    reckless::view::MouseEvent press;
    press.position = {116.0f, 10.0f};
    slider.MouseDown(press);
    slider.MouseDrag(press);
    reckless::view::MouseEvent wheel;
    wheel.wheel_y = 3.0f;
    EXPECT_FALSE(slider.MouseWheel(wheel)) << "the wheel goes on to whatever is under it";
    EXPECT_EQ(slider.value(), 4);
    EXPECT_TRUE(told.empty());

    slider.SetEnabled(true);
    slider.MouseDown(press);
    EXPECT_EQ(slider.value(), 10);
}

TEST(AppWidgets, TextSectionsPlatesAndButtonsKeepWhatTheyAreGiven)
{
    const reckless::app::Theme theme = SuiteTheme();
    reckless::app::TextLine    line(theme.ink_dim);
    line.SetText("Ready");
    EXPECT_EQ(line.text(), "Ready");
    line.SetColour(theme.bad);
    EXPECT_EQ(line.colour().argb(), theme.bad.argb());
    EXPECT_FALSE(line.intercepts_self()) << "a line of text takes no mouse";

    reckless::app::Section section(theme, "Moves");
    section.SetBounds({0, 0, 200, 100});
    EXPECT_EQ(section.title(), "Moves");
    EXPECT_TRUE(section.LocalBounds().Contains(section.ContentArea()));
    EXPECT_GT(section.ContentArea().y(), reckless::app::Section::kPadding);

    reckless::app::ChoicePlate plate(theme, "Side");
    std::vector<int>           chosen;
    plate.on_choose = [&](int index) { chosen.push_back(index); };
    plate.SetChoices({"White", "Black"}, 0);
    EXPECT_EQ(plate.current(), 0);
    EXPECT_EQ(plate.plate().legend().text(), "White");
    plate.Choose(1);
    EXPECT_EQ(plate.current(), 1);
    plate.SetCurrent(0);
    EXPECT_EQ(chosen, std::vector<int>{1}) << "SetCurrent tells nobody";
    EXPECT_EQ(plate.caption().text(), "Side");

    int  clicks = 0;
    auto button = reckless::app::MakeButton(theme, "Flip", [&] { ++clicks; }, true);
    EXPECT_EQ(button->text(), "Flip");
    EXPECT_FALSE(button->on());
}

TEST(AppTheme, ThePaletteIsTheThemesColorsWithTheAccentAtHalfRoundThePlates)
{
    const reckless::app::Theme    theme   = SuiteTheme();
    const reckless::look::Palette palette = theme.Palette();
    EXPECT_EQ(palette.panel.argb(), theme.panel.argb());
    EXPECT_EQ(palette.ink.argb(), theme.ink.argb());
    EXPECT_EQ(palette.accent.argb(), theme.accent.argb());
    EXPECT_EQ(palette.plate.argb(), theme.plate.argb());
    EXPECT_EQ(palette.plate_edge.argb(), theme.accent.WithAlpha(0.5f).argb());
    EXPECT_EQ(theme.Tooltip().text.argb(), theme.ink.argb());
}

TEST(AppUpdates, TheEnvironmentSwitchesTheCheckOffAndTheFileIsTheAppsOwn)
{
#if defined(_WIN32)
    _putenv_s("RECKLESS_UPDATE_CHECK", "off");
#else
    setenv("RECKLESS_UPDATE_CHECK", "off", 1);
#endif
    EXPECT_EQ(reckless::app::EnvironmentVariable("RECKLESS_UPDATE_CHECK"), std::optional<std::string>("off"));
    EXPECT_EQ(
        reckless::app::MakeUpdateChecker({"X", "1.2.3", "https://example.invalid/updates/x.json", "x-updates.json"}),
        nullptr);
    EXPECT_FALSE(reckless::app::EnvironmentVariable("RECKLESS_NO_SUCH_VARIABLE_AT_ALL").has_value());
    const std::filesystem::path file = reckless::update::StateFile("x-updates.json");
    if (!file.empty())
    {
        EXPECT_EQ(file.filename(), "x-updates.json");
        EXPECT_EQ(file.parent_path().filename(), "reckless-technology");
    }
}

TEST(AppUpdates, TheUpdatesMenuOfAMenuBarIsTheToolkitsRowsAndItsItemsAct)
{
    // A checker that never reaches a network: no transport, a clock of the test's own, a file of its own.
    const std::filesystem::path folder = reckless::test::ScratchPath("reckless-app-updates-menu-bar");
    std::filesystem::remove_all(folder);
    double                    now = 1.0e9;
    reckless::update::Checker checker(
        folder / "updates.json", reckless::update::Version{1, 2, 3}, "https://recklesstechnology.com/updates/x.json",
        [] { return std::unique_ptr<reckless::net::Transport>(); }, [&now] { return now; });
    std::vector<std::string>                     opened;
    std::vector<reckless::update::UpdatesChoice> heard;
    const reckless::app::MenuEntry               menu = reckless::app::UpdatesMenuEntry(
        checker, [&opened](const std::string &url) { opened.push_back(url); },
        [&heard](reckless::update::UpdatesChoice choice) { heard.push_back(choice); });
    EXPECT_EQ(menu.title, "Updates");
    ASSERT_EQ(menu.submenu.size(), 4u);
    EXPECT_EQ(menu.submenu[0].title, "Version 1.2.3, not checked yet");
    EXPECT_FALSE(menu.submenu[0].enabled) << "the status is a line to read";
    EXPECT_FALSE(menu.submenu[0].action) << "and chooses nothing";
    EXPECT_TRUE(menu.submenu[1].separator);
    EXPECT_EQ(menu.submenu[2].title, "Check for updates now");
    EXPECT_EQ(menu.submenu[3].title, "Check automatically");
    EXPECT_TRUE(menu.submenu[3].checked);
    for (const reckless::app::MenuEntry &entry : menu.submenu)
    {
        EXPECT_EQ(entry.id, 0) << "the items act through their actions, so no id of the app's is taken";
    }

    // Chosen through the bar as a click or a shortcut chooses it: the action turns checks by the clock off.
    reckless::app::MenuBarController bar;
    reckless::app::MenuBar           shown;
    shown.menus.push_back(menu);
    bar.Set(shown, [](int) {});
    ASSERT_TRUE(bar.Choose(bar.CommandOf(bar.bar().menus[0].submenu[3])));
    EXPECT_FALSE(checker.automatic());
    EXPECT_EQ(heard,
              (std::vector<reckless::update::UpdatesChoice>{reckless::update::UpdatesChoice::kAutomaticChanged}));
    EXPECT_FALSE(reckless::app::UpdatesMenuEntry(checker, {}).submenu[3].checked) << "made again, it says so";
    EXPECT_TRUE(opened.empty());
    std::filesystem::remove_all(folder);
}
