// The real AppKit terminate request, end to end (macOS only): the deadlock a suite's platform cannot show. Each case
// starts this binary again as a child (--terminate-child <case> <folder>), which runs the real app runner (RunApp) on
// the real platform (AppPlatform::Create) with an app whose quit handler agrees at once, or shows a card - a stand-in
// answered Save, Don't Save or Cancel a moment later - and asks the program to end from inside the running
// `[NSApp run]`: `[NSApp terminate:nil]` from a timer, as the app menu's Quit sends it, the Dock's quit Apple event
// (kAEQuitApplication) sent to itself, or SIGTERM from the parent. The app's `on_end` writes a file, so the parent sees
// that the app's ending ran; each wait is bounded, and a child that hangs is killed and fails its case. A Quit that
// stopped the loop and waited for it to return - the answer this platform once gave - hangs every case but Cancel.
// The window is the platform's own, opened and never drawn in: termination needs no display to be lit.
#import <AppKit/AppKit.h>
#include <CoreServices/CoreServices.h>

#include <gtest/gtest.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "AppPlatform.h"
#include "AppRun.h"
#include "View.h"
#include "Window.h"

extern char **environ;

namespace
{
/** This binary's path, for the parent to start its children with. */
std::string g_self;

/** A child window that draws nothing: the app's views are never shown, since ending the program needs none. */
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

/** Writes an empty file, the child's word to the parent that it reached a point.
    @param file  where */
void Touch(const std::filesystem::path &file)
{
    std::ofstream(file) << "\n";
}

/** Asks the program to end as the Dock's Quit does: the quit Apple event, sent to this process. */
void SendQuitAppleEvent()
{
    NSAppleEventDescriptor *target = [NSAppleEventDescriptor descriptorWithProcessIdentifier:getpid()];
    NSAppleEventDescriptor *quit   = [NSAppleEventDescriptor appleEventWithEventClass:kCoreEventClass
                                                                              eventID:kAEQuitApplication
                                                                     targetDescriptor:target
                                                                             returnID:kAutoGenerateReturnID
                                                                        transactionID:kAnyTransactionID];
    const OSStatus          sent   = AESendMessage(quit.aeDesc, nullptr, kAENoReply, kAEDefaultTimeout);
    if (sent != noErr)
    {
        std::fprintf(stderr, "terminate child: the quit Apple event was not sent (%d)\n", static_cast<int>(sent));
        std::exit(4);
    }
}

/** The child: the real app runner on the real platform, ending as `name` says.
    @param name    the case: accept, save, dont-save, cancel, cancel-then-accept, apple-event, signal,
                   or query-save, query-cancel and query-signal, the same through AppRunHooks::on_end_query
    @param folder  where the child writes what it reached
    @return        the exit code, though a terminate request that is answered yes ends the process before it */
int RunChild(const std::string &name, const std::filesystem::path &folder)
{
    const bool is_card  = name == "save" || name == "dont-save" || name == "cancel" || name == "cancel-then-accept";
    const bool is_query = name.starts_with("query-");
    std::unique_ptr<reckless::app::AppPlatform> platform =
        reckless::app::AppPlatform::Create("RecklessTerminateTest", {});
    reckless::app::AppPlatform &app = *platform;
    reckless::view::View        root;
    root.SetBounds({320, 240});

    // A one-shot timer: the toolkit's repeating one, canceled in its first tick.
    const auto after = [&app](int milliseconds, std::function<void()> call) {
        auto token = std::make_shared<int>(0);
        *token     = app.AddTimer(milliseconds, [&app, token, call = std::move(call)] {
            app.CancelTimer(*token);
            call();
        });
    };
    // The request, from inside the running loop as the app menu's Quit sends it, or as the Dock's does.
    const auto ask_to_end = [&] {
        Touch(folder / "terminating");
        if (name == "apple-event")
        {
            SendQuitAppleEvent();
        }
        else
        {
            [NSApp terminate:nil];
        }
    };
    // The card: up while the request is held, answered a moment later.
    const auto show_card = [&] {
        app.HoldQuitFromOutside();
        Touch(folder / "asked");
        after(300, [&] {
            if (name == "save")
            {
                Touch(folder / "saved"); // the app writes the project, then ends
                app.Quit();
            }
            else if (name == "dont-save")
            {
                app.Quit();
            }
            else
            {
                app.DeclineQuitFromOutside();
                Touch(folder / "declined");
                if (name == "cancel-then-accept")
                {
                    // The person asks again and, nothing being unsaved now, the app agrees at once.
                    app.SetQuitHandler([&app] { app.Quit(); });
                    after(300, ask_to_end);
                }
            }
        });
    };

    reckless::app::AppRunHooks hooks;
    if (is_query)
    {
        // Asked by RunApp, which holds the request itself: the close button first, then the request while the card its
        // press raised is up. One answer settles both.
        hooks.on_end_query = [&, asked = 0]() mutable {
            if (++asked == 1)
            {
                Touch(folder / "asked");
                after(600, [&] {
                    if (name == "query-cancel")
                    {
                        app.DeclineQuitFromOutside();
                        Touch(folder / "declined");
                    }
                    else
                    {
                        app.Quit();
                    }
                });
            }
            else
            {
                Touch(folder / "asked-again");
            }
            return reckless::app::EndAnswer::kNotYet;
        };
    }
    hooks.on_end  = [&](std::optional<std::pair<int, int>>) { Touch(folder / "ended"); };
    hooks.on_open = [&](reckless::app::AppWindow &window) {
        // Once the loop runs, after RunApp has set its quit handler (which agrees at once).
        app.CallSoon([&, &window = window] {
            if (is_card)
            {
                app.SetQuitHandler(show_card);
            }
            if (is_query && name != "query-signal")
            {
                [[(__bridge NSView *)window.Handle() window] performClose:nil];
            }
            Touch(folder / "running");
            if (name != "signal" && name != "query-signal")
            {
                after(200, ask_to_end); // the parent sends SIGTERM itself
            }
        });
    };
    const auto make_child = [](void *, reckless::view::View &, int, int, float,
                               std::unique_ptr<reckless::window::RunLoop>) { return std::make_unique<QuietChild>(); };
    const int  code = reckless::app::RunApp(app, root, {320, 240}, {}, "Terminate Test", "0.0.0", make_child, hooks);
    Touch(folder / "returned"); // never, where the request was answered yes: AppKit ends the process from inside it
    return code;
}

/** A child started for one case, in a folder of its own, killed if it outlives the case. */
class Child
{
  public:
    /** @param name  the case */
    explicit Child(const std::string &name)
    {
        std::string pattern = (std::filesystem::temp_directory_path() / "reckless-terminate-XXXXXX").string();
        if (mkdtemp(pattern.data()) != nullptr)
        {
            folder_ = pattern;
        }
        std::vector<std::string> arguments{g_self, "--terminate-child", name, folder_.string()};
        std::vector<char *>      argv;
        for (std::string &argument : arguments)
        {
            argv.push_back(argument.data());
        }
        argv.push_back(nullptr);
        if (posix_spawn(&pid_, g_self.c_str(), nullptr, nullptr, argv.data(), environ) != 0)
        {
            pid_ = -1;
        }
    }

    ~Child()
    {
        if (pid_ > 0 && !status_)
        {
            kill(pid_, SIGKILL);
            int status = 0;
            waitpid(pid_, &status, 0);
        }
        std::error_code ignored;
        std::filesystem::remove_all(folder_, ignored);
    }

    Child(const Child &)            = delete;
    Child &operator=(const Child &) = delete;

    /** @return whether the child was started, in a folder of its own */
    bool IsStarted() const
    {
        return pid_ > 0 && !folder_.empty();
    }

    /** @return the child's process id */
    pid_t Pid() const
    {
        return pid_;
    }

    /** @param point  a file the child writes
        @return       whether it has written it */
    bool HasReached(const std::string &point) const
    {
        return std::filesystem::exists(folder_ / point);
    }

    /** Waits for the child to write `point`, at most `seconds`, or to end.
        @param point    the file
        @param seconds  the bound
        @return         whether it was written */
    bool WaitToReach(const std::string &point, double seconds)
    {
        const auto deadline = Deadline(seconds);
        while (!HasReached(point) && std::chrono::steady_clock::now() < deadline && !HasEnded())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return HasReached(point);
    }

    /** Waits for the child to end, at most `seconds`.
        @param seconds  the bound
        @return         its wait status, or nothing where it is still running */
    std::optional<int> WaitToEnd(double seconds)
    {
        const auto deadline = Deadline(seconds);
        while (!HasEnded() && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return status_;
    }

    /** @return whether the child has ended, reaped once */
    bool HasEnded()
    {
        if (!status_ && pid_ > 0)
        {
            int status = 0;
            if (waitpid(pid_, &status, WNOHANG) == pid_)
            {
                status_ = status;
            }
        }
        return status_.has_value();
    }

  private:
    /** @param seconds  from now
        @return         the time point */
    static std::chrono::steady_clock::time_point Deadline(double seconds)
    {
        return std::chrono::steady_clock::now() +
               std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(seconds));
    }

    std::filesystem::path folder_;  ///< where the child writes what it reached
    pid_t                 pid_{-1}; ///< the child's process
    std::optional<int>    status_;  ///< its wait status, once it has ended
};

/** The bound on a case that should end: generous, since ending takes a fraction of a second. */
constexpr double kEndSeconds = 15.0;

/** Holds that a child asked to end ended cleanly, with the app's ending run, and never returned from RunApp.
    @param child  the child
    @param what   the case, for the messages */
void ExpectEndedWithItsEnding(Child &child, const std::string &what)
{
    const std::optional<int> status = child.WaitToEnd(kEndSeconds);
    ASSERT_TRUE(status.has_value()) << what << ": still running after " << kEndSeconds
                                    << " s - the terminate request was never answered (asked: "
                                    << child.HasReached("terminating") << ", ended: " << child.HasReached("ended")
                                    << ")";
    EXPECT_TRUE(WIFEXITED(*status)) << what << ": ended by a signal, "
                                    << (WIFSIGNALED(*status) ? WTERMSIG(*status) : 0);
    if (WIFEXITED(*status))
    {
        EXPECT_EQ(WEXITSTATUS(*status), 0) << what;
    }
    EXPECT_TRUE(child.HasReached("ended")) << what << ": the process ended without the app's ending";
    EXPECT_FALSE(child.HasReached("returned")) << what << ": RunApp returned, where AppKit ends the process itself";
}
} // namespace

TEST(AppTerminate, AQuitTheAppAgreesToAtOnceRunsItsEndingAndEndsTheProcess)
{
    Child child("accept");
    ASSERT_TRUE(child.IsStarted());
    ExpectEndedWithItsEnding(child, "accepted at once");
}

TEST(AppTerminate, ACardAnsweredSaveRunsTheAppsEndingAndEndsTheProcess)
{
    Child child("save");
    ASSERT_TRUE(child.IsStarted());
    ExpectEndedWithItsEnding(child, "Save");
    EXPECT_TRUE(child.HasReached("asked"));
    EXPECT_TRUE(child.HasReached("saved"));
}

TEST(AppTerminate, ACardAnsweredDontSaveRunsTheAppsEndingAndEndsTheProcess)
{
    Child child("dont-save");
    ASSERT_TRUE(child.IsStarted());
    ExpectEndedWithItsEnding(child, "Don't Save");
    EXPECT_TRUE(child.HasReached("asked"));
}

TEST(AppTerminate, ACardAnsweredCancelKeepsTheProgramRunning)
{
    Child child("cancel");
    ASSERT_TRUE(child.IsStarted());
    ASSERT_TRUE(child.WaitToReach("declined", kEndSeconds)) << "the card was never answered";
    EXPECT_FALSE(child.WaitToEnd(1.5).has_value()) << "canceled: the program goes on";
    EXPECT_FALSE(child.HasReached("ended")) << "canceled: the app has not ended";
}

TEST(AppTerminate, AQuitAskedAgainAfterACancelIsAnsweredAfresh)
{
    Child child("cancel-then-accept");
    ASSERT_TRUE(child.IsStarted());
    ExpectEndedWithItsEnding(child, "Cancel, then accepted");
    EXPECT_TRUE(child.HasReached("declined"));
}

TEST(AppTerminate, TheDocksQuitAppleEventRunsTheAppsEndingAndEndsTheProcess)
{
    Child child("apple-event");
    ASSERT_TRUE(child.IsStarted());
    ExpectEndedWithItsEnding(child, "the quit Apple event");
}

TEST(AppTerminate, SigtermRunsTheAppsEndingAndEndsTheProcess)
{
    Child child("signal");
    ASSERT_TRUE(child.IsStarted());
    ASSERT_TRUE(child.WaitToReach("running", kEndSeconds)) << "the child's loop never ran";
    ASSERT_EQ(kill(child.Pid(), SIGTERM), 0);
    ExpectEndedWithItsEnding(child, "SIGTERM");
}

TEST(AppTerminate, AnAppAskedAtItsCloseButtonAndAgainAtTheQuitEndsAtItsOneAnswer)
{
    Child child("query-save");
    ASSERT_TRUE(child.IsStarted());
    ExpectEndedWithItsEnding(child, "asked, then ended");
    EXPECT_TRUE(child.HasReached("asked"));
    EXPECT_TRUE(child.HasReached("asked-again")) << "the terminate request asked too, while the card was up";
}

TEST(AppTerminate, AnAppAskedThatDeclinesGoesOn)
{
    Child child("query-cancel");
    ASSERT_TRUE(child.IsStarted());
    ASSERT_TRUE(child.WaitToReach("declined", kEndSeconds)) << "the card was never answered";
    EXPECT_FALSE(child.WaitToEnd(1.5).has_value()) << "canceled: the program goes on";
    EXPECT_FALSE(child.HasReached("ended"));
}

TEST(AppTerminate, SigtermAsksAnAppThatWantsToBeAsked)
{
    Child child("query-signal");
    ASSERT_TRUE(child.IsStarted());
    ASSERT_TRUE(child.WaitToReach("running", kEndSeconds)) << "the child's loop never ran";
    ASSERT_EQ(kill(child.Pid(), SIGTERM), 0);
    ExpectEndedWithItsEnding(child, "SIGTERM, asked");
    EXPECT_TRUE(child.HasReached("asked"));
}

/** The suite, or - with --terminate-child <case> <folder> - one case's child.
    @param argc  the argument count
    @param argv  the arguments
    @return      the exit code */
int main(int argc, char **argv)
{
    if (argc == 4 && std::string(argv[1]) == "--terminate-child")
    {
        @autoreleasepool
        {
            return RunChild(argv[2], argv[3]);
        }
    }
    g_self = std::filesystem::absolute(argv[0]).string();
    testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
