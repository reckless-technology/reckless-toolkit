#pragma once
// Test-only: an app's platform (app/AppPlatform.h) of a suite's own, with no display and no toolkit - windows that are
// records of what they were opened with, timers a suite ticks, the calls after the current event, the menu the app set,
// and the queue other threads post to the main thread through, run by Run as the platforms' loops run it - so an app's
// suite holds what the app does on its platform with nothing on a screen. The "main thread" is whichever thread runs
// Run, RunCalls or RunPosted. A terminate request (RequestQuit) is answered by the macOS platform's own
// app/TerminateRequest.h, and a yes to it ends the "process": the loop stops, nothing more of the calls runs, and
// HasProcessEnded says so - what a suite sees after that, the real program never reaches. Header only, in the suites'
// reckless_toolkit_test_support with the app's headers (reckless_app_headers).
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "AppPlatform.h"
#include "OpenFileQueue.h"
#include "PostQueue.h"
#include "TerminateRequest.h"
#include "WindowPlace.h"

namespace reckless::test
{
class FakeAppPlatform;

/** A window of the fake platform: what it was opened with, and the calls a person's acts would make, made by the
    suite. */
class FakeAppWindow final : public app::AppWindow
{
  public:
    /** A window opened with `options`, listed by `platform` until it goes.
        @param options   what the window was opened with
        @param platform  the platform that lists it; outlives the window */
    FakeAppWindow(app::WindowOptions options, FakeAppPlatform &platform);

    /** Taken off the platform's list. */
    ~FakeAppWindow() override;

    /** Not copyable: the platform lists it by address. */
    FakeAppWindow(const FakeAppWindow &) = delete;
    /** Not assignable: the platform lists it by address.
        @return  never */
    FakeAppWindow &operator=(const FakeAppWindow &) = delete;

    /** The window itself as its handle: unique while it lives, never dereferenced as a native window.
        @return  this window's address */
    void *Handle() const override
    {
        return const_cast<FakeAppWindow *>(this);
    }

    /** One window unit per design pixel.
        @return  1 */
    float Scale() const override
    {
        return 1.0f;
    }

    /** Where it was opened, else the origin.
        @return  the top left the options gave, or {0, 0} */
    std::pair<int, int> Position() const override
    {
        return options_.position.value_or(std::pair<int, int>{0, 0});
    }

    /** Counted. */
    void BringToFront() override
    {
        ++brought_to_front_;
    }

    /** The content's size taken.
        @param width   the content's width, in design pixels
        @param height  the content's height, in design pixels */
    void SetContentSize(int width, int height) override
    {
        LeaveFullScreenAtOnce();
        options_.width  = width;
        options_.height = height;
    }

    /** The content's size taken, the window moved onto its work area where the suite gave it one (`work_area`), the
        frame being the content alone, and the size told to its `resized`, as every platform tells it.
        @param width   the content's width, in design pixels
        @param height  the content's height, in design pixels */
    void SetContentSizeOnScreen(int width, int height) override
    {
        LeaveFullScreenAtOnce();
        options_.width  = width;
        options_.height = height;
        if (work_area)
        {
            const auto [x, y]      = Position();
            const gfx::RectI moved = app::MovedOnto({x, y, width, height}, *work_area);
            options_.position      = std::pair<int, int>{moved.x(), moved.y()};
        }
        ++on_screen_resizes_;
        if (options_.resized)
        {
            const auto resized = options_.resized;
            resized(width, height);
        }
    }

    /** The content's size in native units: the design size at one unit per design pixel, or the exact size
        SetContentSizeInUnits was given.
        @return  the content's width and height */
    gfx::PointI ContentSizeInUnits() const override
    {
        return {options_.width, options_.height};
    }

    /** The content made exactly `width` x `height` units, and told to no one, as every platform has it.
        @param width   the content's width, in units
        @param height  the content's height, in units */
    void SetContentSizeInUnits(int width, int height) override
    {
        LeaveFullScreenAtOnce();
        options_.width  = width;
        options_.height = height;
        ++size_in_units_sets_;
    }

    /** The person's resizing set, kept for the suite to read (`is_user_resizable`, `least_units`, `most_units`).
        @param is_resizable  true for a window the person may resize
        @param least         the least content, in units; {0, 0} for none
        @param most          the most content, in units; {0, 0} for none
        @return              true */
    bool SetUserResizable(bool is_resizable, gfx::PointI least, gfx::PointI most) override
    {
        is_user_resizable = is_resizable;
        least_units       = least;
        most_units        = most;
        return true;
    }

    bool        is_user_resizable{false}; ///< what SetUserResizable last set
    gfx::PointI least_units{0, 0};        ///< the least content SetUserResizable last set
    gfx::PointI most_units{0, 0};         ///< the most content SetUserResizable last set

    /** How many times the app set the size in units (SetContentSizeInUnits).
        @return  the count */
    int size_in_units_sets() const noexcept
    {
        return size_in_units_sets_;
    }

    /** The work area's size, where the suite gave one: the frame being the content alone.
        @return  `work_area`'s width and height, or {0, 0} with none */
    gfx::PointI LargestContent() const override
    {
        return work_area ? gfx::PointI{work_area->width(), work_area->height()} : gfx::PointI{0, 0};
    }

    /** How many times the app sized the window on its screen (SetContentSizeOnScreen).
        @return  the count */
    int on_screen_resizes() const noexcept
    {
        return on_screen_resizes_;
    }

    /** The display's work area the window stands on, in the window's units, which the suite sets; none for a
        platform that cannot say. */
    std::optional<gfx::RectI> work_area;

    /** The title taken, as the options' title.
        @param title  the title bar's text */
    void SetTitle(const std::string &title) override
    {
        options_.title = title;
    }

    /** The title as it is now.
        @return  the options' title */
    std::string Title() const override
    {
        return options_.title;
    }

    /** What the window was opened with, its size and its title as they are now.
        @return  the options */
    const app::WindowOptions &options() const noexcept
    {
        return options_;
    }

    /** How many times the app brought the window to the front.
        @return  the count */
    int brought_to_front() const noexcept
    {
        return brought_to_front_;
    }

    /** The person closes the window: its `closing`, where it has one. */
    void Close()
    {
        if (options_.closing)
        {
            const auto closing = options_.closing;
            closing();
        }
    }

    /** Whether the window was opened with full screen allowed, and is no dialog, as on every platform.
        @return  WindowOptions::may_go_full_screen, for a window that is not a dialog */
    bool CanGoFullScreen() const override
    {
        return options_.may_go_full_screen && !options_.dialog;
    }

    /** Whether the window is full screen, or going there while the suite holds the change (`defers_full_screen`).
        @return  the state last asked for */
    bool IsFullScreen() const override
    {
        return is_full_screen_;
    }

    /** Full screen asked for: the window's content the display's size (`display`), or its own again, told to
        `resized` and then to `full_screen_changed`, as every platform tells them - at once, or once the suite finishes
        the change (FinishFullScreen) while `defers_full_screen` is set, as a Mac's animation finishes it. Where it
        stood is kept, Position giving it throughout.
        @param is_full_screen  true for full screen, false for the window it was
        @return                true when the change was made or begun; false for a window that may not go full
                               screen, or one in the state asked for */
    bool SetFullScreen(bool is_full_screen) override
    {
        if (!CanGoFullScreen() || is_full_screen == is_full_screen_)
        {
            return false;
        }
        is_full_screen_ = is_full_screen;
        if (is_full_screen)
        {
            windowed_size_ = {options_.width, options_.height};
        }
        ++full_screen_changes_;
        is_full_screen_pending_ = true;
        if (!defers_full_screen)
        {
            FinishFullScreen();
        }
        return true;
    }

    /** The change SetFullScreen began made: the content at its new size, told to `resized`, then to
        `full_screen_changed`. Nothing where no change is waiting.
        @return  true when a change was finished */
    bool FinishFullScreen()
    {
        if (!is_full_screen_pending_)
        {
            return false;
        }
        is_full_screen_pending_ = false;
        const gfx::PointI size  = is_full_screen_ ? DisplaySize() : windowed_size_;
        Resize(size.x, size.y);
        if (options_.full_screen_changed)
        {
            const auto changed = options_.full_screen_changed;
            changed(is_full_screen_);
        }
        return true;
    }

    /** How many changes of full screen the window began (SetFullScreen).
        @return  the count */
    int full_screen_changes() const noexcept
    {
        return full_screen_changes_;
    }

    /** The whole display the window stands on, which full screen covers, in the window's units, which the suite sets;
        none for the work area's size, else 1920 x 1080. */
    std::optional<gfx::RectI> display;

    /** Each change of full screen begun by SetFullScreen and finished by FinishFullScreen, as a Mac's animation
        finishes it; false for every change at once, as Windows makes it. */
    bool defers_full_screen{false};

    /** The person resizes the window: its content `width` x `height` design pixels, told to its `resized`.
        @param width   the content's width, in design pixels
        @param height  the content's height, in design pixels */
    void Resize(int width, int height)
    {
        options_.width  = width;
        options_.height = height;
        if (options_.resized)
        {
            const auto resized = options_.resized;
            resized(width, height);
        }
        if (options_.resized_in_units)
        {
            const auto resized = options_.resized_in_units;
            resized(width, height);
        }
    }

  private:
    /** @return  the display's size, which full screen takes: `display`'s, else `work_area`'s, else 1920 x 1080 */
    gfx::PointI DisplaySize() const
    {
        if (display)
        {
            return {display->width(), display->height()};
        }
        return work_area ? gfx::PointI{work_area->width(), work_area->height()} : gfx::PointI{1920, 1080};
    }

    /** Full screen left and the change finished at once, before a size of the app's own, as every platform leaves
        it. */
    void LeaveFullScreenAtOnce()
    {
        if (is_full_screen_)
        {
            SetFullScreen(false);
            FinishFullScreen();
        }
    }

    app::WindowOptions options_;                       ///< what the window was opened with, its size as it is now
    FakeAppPlatform   &platform_;                      ///< the platform that lists it
    int                brought_to_front_{0};           ///< how many times BringToFront ran
    int                on_screen_resizes_{0};          ///< how many times SetContentSizeOnScreen ran
    int                size_in_units_sets_{0};         ///< how many times SetContentSizeInUnits ran
    bool               is_full_screen_{false};         ///< full screen, or going there: the state last asked for
    bool               is_full_screen_pending_{false}; ///< a change begun and not yet finished (FinishFullScreen)
    gfx::PointI        windowed_size_{0, 0};           ///< the content's size before it went full screen
    int                full_screen_changes_{0};        ///< how many changes SetFullScreen began
};

/** The fake platform: windows, timers, the calls after the current event, the menu, the posts from other threads,
    and a Run that runs the calls and the posts until Quit, waiting for a post while it has nothing to do. */
class FakeAppPlatform final : public app::AppPlatform
{
  public:
    /** A platform whose posts wake its Run. */
    FakeAppPlatform()
    {
        posts_->SetWake([this] {
            const std::lock_guard<std::mutex> lock(mutex_);
            woken_ = true;
            wakes_.notify_all();
        });
    }

    /** The posts' queue closed, as a platform's is when it goes. */
    ~FakeAppPlatform() override
    {
        posts_->Close();
    }

    /** Not copyable: its queue wakes it by address. */
    FakeAppPlatform(const FakeAppPlatform &) = delete;
    /** Not assignable: its queue wakes it by address.
        @return  never */
    FakeAppPlatform &operator=(const FakeAppPlatform &) = delete;

    /** A window of `options`, listed in windows() while it lives; null while `refuse_windows` is set, as a platform
        with no display gives.
        @param options  what the window is opened with
        @return         the window, owned by the caller, or null */
    std::unique_ptr<app::AppWindow> OpenWindow(const app::WindowOptions &options) override
    {
        if (refuse_windows)
        {
            return nullptr;
        }
        return std::make_unique<FakeAppWindow>(options, *this);
    }

    /** No run loop: the fake's child windows, if a suite makes any, bring their own.
        @return  null */
    std::unique_ptr<window::RunLoop> ChildLoop() override
    {
        return nullptr;
    }

    /** A timer the suite ticks (Tick): the period is kept, and not run on a clock.
        @param milliseconds  the period, in milliseconds
        @param tick          what each Tick runs */
    void StartTimer(int milliseconds, std::function<void()> tick) override
    {
        timers_.push_back({milliseconds, std::move(tick)});
    }

    /** The fake's loop watches descriptors for the app, as Linux's does.
        @return  true */
    bool CanWatchFileDescriptors() const override
    {
        return true;
    }

    /** A descriptor watched: held until the suite says it is readable (FireDescriptor) or it is unwatched.
        @param fd     the descriptor
        @param ready  what runs when the suite fires it
        @return       a token for UnwatchFileDescriptor */
    int WatchFileDescriptor(int fd, std::function<void()> ready) override
    {
        const int token = ++last_watch_token_;
        watches_[token] = {fd, std::move(ready)};
        return token;
    }

    /** A watch taken back.
        @param token  a token WatchFileDescriptor gave */
    void UnwatchFileDescriptor(int token) override
    {
        watches_.erase(token);
    }

    /** The descriptor `fd` is readable: each watch on it runs once.
        @param fd  the descriptor
        @return    how many watches ran */
    int FireDescriptor(int fd)
    {
        std::vector<std::function<void()>> ready;
        for (const auto &[token, watch] : watches_)
        {
            if (watch.fd == fd)
            {
                ready.push_back(watch.ready);
            }
        }
        for (const auto &call : ready)
        {
            call();
        }
        return static_cast<int>(ready.size());
    }

    /** How many descriptors are watched now.
        @return  the count */
    std::size_t watch_count() const noexcept
    {
        return watches_.size();
    }

    /** `call` after the event being handled: run by Run, or by RunCalls.
        @param call  what runs, once */
    void CallSoon(std::function<void()> call) override
    {
        calls_.push_back(std::move(call));
    }

    /** The app's menu, kept for the suite.
        @param items   the commands, in order
        @param chosen  told the id of the item chosen (Choose) */
    void SetMenu(const std::vector<view::MenuItem> &items, std::function<void(int)> chosen) override
    {
        menu_   = items;
        chosen_ = std::move(chosen);
    }

    /** Run's loop: the calls after the current event and the posts, until Quit, waiting while there is nothing to
        do for a post to wake it; the posts' queue closed when it returns, as a platform's loop closes it.
        @return  0 */
    int Run() override
    {
        quit_ = false;
        while (!quit_)
        {
            RunCalls();
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                woken_ = false;
            }
            RunPosted();
            if (quit_ || !calls_.empty())
            {
                continue;
            }
            std::unique_lock<std::mutex> lock(mutex_);
            wakes_.wait(lock, [this] { return woken_ || quit_; });
        }
        posts_->Close();
        return 0;
    }

    /** Run's loop ends once the call being run returns - unless a terminate request is being answered, which ends the
        process instead, as macOS's does. */
    void Quit() override
    {
        if (!terminate_->Quit())
        {
            return;
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        quit_ = true;
        wakes_.notify_all();
    }

    /** The app's ending, kept for RequestQuit.
        @param handler  what runs when the person asks the app to end from outside its windows */
    void SetQuitHandler(std::function<void()> handler) override
    {
        quit_handler_ = handler;
        terminate_->SetQuitHandler(std::move(handler));
    }

    /** RunApp's ending, run by a terminate request before its yes and by a session's end with no handler of its own.
        @param handler  the app's ending; empty for none */
    void SetEndHandler(std::function<void()> handler) override
    {
        end_handler_ = handler;
        terminate_->SetEndHandler(std::move(handler));
    }

    /** The app held the request pending: a question is up, and the answer comes later. */
    void HoldQuitFromOutside() override
    {
        terminate_->Hold();
    }

    /** The app's no, after the person canceled: replied once to a request that is pending. */
    void DeclineQuitFromOutside() override
    {
        terminate_->Decline();
        if (is_in_query_)
        {
            is_query_declined_ = true;
        }
        is_block_shown_ = false;
    }

    /** @param handler  the app's reason to hold a session's end; empty for none */
    void SetSessionQueryHandler(std::function<std::string()> handler) override
    {
        session_query_handler_ = std::move(handler);
    }

    /** The system asks whether the session may end (WM_QUERYENDSESSION).
        @return  the app's reason to hold it - and the block is then shown until a decline - or empty to let it end */
    std::string QueryEndSession()
    {
        if (!session_query_handler_)
        {
            return {};
        }
        is_in_query_       = true;
        is_query_declined_ = false;
        std::string reason = session_query_handler_();
        is_in_query_       = false;
        is_block_shown_    = !reason.empty() && !is_query_declined_;
        return reason;
    }

    /** @return whether the session's end is being held by a reason that has not been taken away */
    bool IsEndBlocked() const
    {
        return is_block_shown_;
    }

    /** RunApp's yes, after its loop, to a terminate request still owed one: recorded, once. */
    void FinishQuitFromOutside() override
    {
        terminate_->Finish();
    }

    /** The answer given to the last terminate request (RequestQuit), as macOS's delegate gives it: nothing while
        the app is asking or its ending is running, or none was asked; `false` where the app declined; `true` once its
        ending has run after a quit it accepted, when the process ends.
        @return  the reply */
    std::optional<bool> TerminateReply() const
    {
        return reply_;
    }

    /** @return whether a terminate request was answered yes: the real process would have ended there, inside the
                loop, and nothing a suite sees after it - not RunApp's return, nor its code after the loop - runs */
    bool HasProcessEnded() const
    {
        return has_process_ended_;
    }

    /** The app's complete ending for a session's end, kept for EndSession.
        @param handler  what runs when the system ends the session */
    void SetSessionEndHandler(std::function<void()> handler) override
    {
        session_end_handler_ = std::move(handler);
    }

    /** The system ends the session (Windows' WM_ENDSESSION): the session-end handler where one is set, else the quit
        handler and then the app's ending (SetEndHandler), as the Windows platform does.
        @return  true when a handler ran */
    bool EndSession()
    {
        if (session_end_handler_)
        {
            const auto handler = session_end_handler_;
            handler();
            return true;
        }
        if (!quit_handler_ && !end_handler_)
        {
            return false;
        }
        if (quit_handler_)
        {
            const auto handler = quit_handler_;
            handler();
        }
        if (end_handler_)
        {
            const auto end = end_handler_;
            end();
        }
        return true;
    }

    /** The handler the app asked for opened files with, behind the queue a platform keeps them in (OpenFileQueue).
        @param handler  what takes each batch of paths; empty for none */
    void SetOpenFilesHandler(std::function<void(const std::vector<std::string> &paths)> handler) override
    {
        open_files_.SetHandler(std::move(handler));
    }

    /** The system opens files in the app, as macOS's open-file event does: given to the app's handler, or held until
        it has one.
        @param paths  the files' paths, UTF-8 */
    void OpenFiles(std::vector<std::string> paths)
    {
        open_files_.Receive(std::move(paths));
    }

    /** Whether the app has asked for opened files.
        @return  true while a handler is set */
    bool HasOpenFilesHandler() const noexcept
    {
        return open_files_.HasHandler();
    }

    /** The posts' queue, woken into Run.
        @return  the queue */
    std::shared_ptr<core::PostQueue> Posts() override
    {
        return posts_;
    }

    /** The bar kept, for the suite to press keys on (PressKey) and choose from (ChooseCommand), and to show in the
        drawn bars MakeMenuBarView makes.
        @param bar     the menus
        @param chosen  told each chosen entry's id */
    void SetMenuBar(const app::MenuBar &bar, std::function<void(int id)> chosen) override
    {
        bar_->Set(bar, std::move(chosen));
    }

    /** A drawn bar on the fake's menus, as Linux's platform makes one.
        @param style  the bar's look
        @return       the bar */
    std::unique_ptr<app::MenuBarView> MakeMenuBarView(const app::MenuBarStyle &style) override
    {
        return std::make_unique<app::MenuBarView>(bar_, style);
    }

    /** The fake's clipboard: kept here, never the system's.
        @param text  the text, UTF-8
        @return      true */
    bool SetClipboardText(const std::string &text) override
    {
        clipboard = text;
        return true;
    }

    /** The fake's clipboard.
        @return  what the last copy, or the suite, put there */
    std::string ClipboardText() override
    {
        return clipboard;
    }

    std::string clipboard; ///< the fake's clipboard, which a suite may set or read as another program's copy would

    // ---- What the suite does as the person, the system and the clock -----------------------------------------------

    /** Every timer's tick, once, in the order started. */
    void Tick()
    {
        for (std::size_t i = 0; i < timers_.size(); ++i)
        {
            const auto tick = timers_[i].tick;
            tick();
        }
    }

    /** The calls CallSoon queued, in order, including any they queue.
        @return  how many ran */
    int RunCalls()
    {
        int ran = 0;
        while (!calls_.empty() && !has_process_ended_)
        {
            auto call = std::move(calls_.front());
            calls_.pop_front();
            call();
            ++ran;
        }
        return ran;
    }

    /** The posts waiting, run on this thread as the main thread.
        @return  how many ran */
    std::size_t RunPosted()
    {
        return posts_->RunPending();
    }

    /** The person asks the app to end from outside its windows (an app menu's Quit, a session's end): the quit
        handler, where one is set.
        @return  true when a handler ran */
    bool RequestQuit()
    {
        if (!terminate_->HasQuitHandler())
        {
            return false;
        }
        reply_.reset();
        switch (terminate_->ShouldTerminate())
        {
        case app::TerminateAnswer::kNow:
            Reply(true); // NSTerminateNow: the app's ending ran inside the request, and the process ends
            break;
        case app::TerminateAnswer::kLater:
            break; // NSTerminateLater: the reply comes when the person answers
        case app::TerminateAnswer::kCancel:
            reply_ = false;
            break;
        }
        return true;
    }

    /** The person chooses the menu item `id` (SetMenu's `chosen`).
        @param id  the item's id
        @return    true when a menu was set to tell */
    bool Choose(int id)
    {
        if (!chosen_)
        {
            return false;
        }
        const auto chosen = chosen_;
        chosen(id);
        return true;
    }

    /** What took a key the suite pressed (PressKey). */
    enum class Took
    {
        kNothing,  ///< neither a view nor a shortcut
        kView,     ///< the view with the keyboard
        kShortcut, ///< a menu bar entry's shortcut, which chose the entry
    };

    /** The person presses a key, as every platform hands it on: to the view with the keyboard first, through
        `router` - the key as the child windows deliver it (ViewKeyOf: Ctrl or Command with a letter as the letter with
        the primary modifier) - and, where no view takes it, to the menu bar's shortcuts.
        @param pressed  the key and its modifiers
        @param router   the window's router, whose focused view hears the key first; null for a window with no view
                        that has the keyboard
        @return         what took the key */
    Took PressKey(const app::Shortcut &pressed, view::MouseRouter *router = nullptr)
    {
        if (router != nullptr)
        {
            const view::KeyEvent key = ViewKeyOf(pressed);
            if (key.key != view::Key::kNone && router->Key(key))
            {
                return Took::kView;
            }
        }
        return bar_->PressShortcut(pressed) ? Took::kShortcut : Took::kNothing;
    }

    /** The person clicks a menu bar item.
        @param command  its command number (app::MenuBarController::CommandOf)
        @return         true when it was chosen */
    bool ChooseCommand(int command)
    {
        return bar_->Choose(command);
    }

    /** The bar SetMenuBar set, with its numbering.
        @return  the controller */
    app::MenuBarController &menu_bar() noexcept
    {
        return *bar_;
    }

    /** A key as a platform's child window hands it to the views: a letter, digit or mark as the character it types
        (a letter shifted in upper case, unless the primary modifier is held, when it stays the letter, as every
        platform now delivers Ctrl+letter and Command+letter), the editing, moving and function keys by name.
        @param pressed  the key and its modifiers
        @return         the views' key event */
    static view::KeyEvent ViewKeyOf(const app::Shortcut &pressed)
    {
        view::KeyEvent key;
        key.modifiers = {pressed.shift, pressed.primary, pressed.alt, pressed.primary || pressed.control};
        if (pressed.key >= app::ShortcutKey::kF1 && pressed.key <= app::ShortcutKey::kF12)
        {
            key.key = static_cast<view::Key>(static_cast<int>(view::Key::kF1) +
                                             (static_cast<int>(pressed.key) - static_cast<int>(app::ShortcutKey::kF1)));
            return key;
        }
        switch (pressed.key)
        {
        case app::ShortcutKey::kCharacter:
            key.key       = view::Key::kCharacter;
            key.character = pressed.shift && !pressed.primary && pressed.character >= U'a' && pressed.character <= U'z'
                                ? pressed.character - U'a' + U'A'
                                : pressed.character;
            break;
        case app::ShortcutKey::kSpace:
            key.key       = view::Key::kCharacter;
            key.character = U' ';
            break;
        case app::ShortcutKey::kEscape:
            key.key = view::Key::kEscape;
            break;
        case app::ShortcutKey::kReturn:
            key.key = view::Key::kReturn;
            break;
        case app::ShortcutKey::kTab:
            key.key = view::Key::kTab;
            break;
        case app::ShortcutKey::kBackspace:
            key.key = view::Key::kBackspace;
            break;
        case app::ShortcutKey::kDelete:
            key.key = view::Key::kDelete;
            break;
        case app::ShortcutKey::kLeft:
            key.key = view::Key::kLeft;
            break;
        case app::ShortcutKey::kRight:
            key.key = view::Key::kRight;
            break;
        case app::ShortcutKey::kUp:
            key.key = view::Key::kUp;
            break;
        case app::ShortcutKey::kDown:
            key.key = view::Key::kDown;
            break;
        case app::ShortcutKey::kHome:
            key.key = view::Key::kHome;
            break;
        case app::ShortcutKey::kEnd:
            key.key = view::Key::kEnd;
            break;
        case app::ShortcutKey::kPageUp:
            key.key = view::Key::kPageUp;
            break;
        case app::ShortcutKey::kPageDown:
            key.key = view::Key::kPageDown;
            break;
        default:
            break; // none
        }
        return key;
    }

    /** The windows open, oldest first.
        @return  the windows, owned by whoever opened them */
    const std::vector<FakeAppWindow *> &windows() const noexcept
    {
        return windows_;
    }

    /** The menu SetMenu set.
        @return  the items */
    const std::vector<view::MenuItem> &menu() const noexcept
    {
        return menu_;
    }

    /** How many timers were started.
        @return  the count */
    std::size_t timer_count() const noexcept
    {
        return timers_.size();
    }

    bool refuse_windows{false}; ///< OpenWindow gives null while set, as a platform with no display does

  private:
    /** The answer the system is given: recorded; a yes ends the process, stopping the loop for good.
        @param is_ending  true lets the process end */
    void Reply(bool is_ending)
    {
        reply_ = is_ending;
        if (is_ending)
        {
            has_process_ended_ = true;
            const std::lock_guard<std::mutex> lock(mutex_);
            quit_ = true;
            wakes_.notify_all();
        }
    }

    friend class FakeAppWindow;

    /** A timer StartTimer started. */
    struct Timer
    {
        int                   milliseconds{0}; ///< the period it was asked for
        std::function<void()> tick;            ///< what each Tick runs
    };

    std::shared_ptr<core::PostQueue>  posts_{std::make_shared<core::PostQueue>()}; ///< the posts from other threads
    std::mutex                        mutex_;        ///< guards woken_ and quit_ between the posts' wake and Run
    std::condition_variable           wakes_;        ///< what Run waits on while it has nothing to do
    bool                              woken_{false}; ///< a post arrived since Run last looked
    std::atomic<bool>                 quit_{false};  ///< Quit has been asked; Run returns
    std::deque<std::function<void()>> calls_;        ///< the calls CallSoon queued, in order
    std::vector<Timer>                timers_;       ///< the timers, in the order started

    /** A descriptor WatchFileDescriptor watched. */
    struct Watch
    {
        int                   fd{-1}; ///< the descriptor
        std::function<void()> ready;  ///< what FireDescriptor runs
    };

    std::map<int, Watch>         watches_;                  ///< the watches by token
    int                          last_watch_token_{0};      ///< the last token a watch was given
    std::vector<FakeAppWindow *> windows_;                  ///< the windows open, not owned
    std::vector<view::MenuItem>  menu_;                     ///< the menu SetMenu set
    std::function<void(int)>     chosen_;                   ///< SetMenu's chosen
    bool                         is_in_query_{false};       ///< QueryEndSession's handler is running
    bool                         is_query_declined_{false}; ///< the app canceled inside that handler
    bool                         is_block_shown_{false};    ///< a session query was answered with a reason
    std::function<std::string()> session_query_handler_;    ///< SetSessionQueryHandler's handler
    std::optional<bool>          reply_;                    ///< TerminateReply's answer
    bool                         has_process_ended_{false}; ///< a terminate request was answered yes
    std::function<void()>        session_end_handler_;      ///< SetSessionEndHandler's handler
    std::function<void()>        quit_handler_;             ///< SetQuitHandler's handler
    std::function<void()>        end_handler_;              ///< SetEndHandler's handler
    /** The terminate requests' answers, as the macOS platform gives them: the reply recorded, a yes ending the
        process; a deferred call run after the current event, as CallSoon's are. */
    std::shared_ptr<app::TerminateRequest> terminate_{
        std::make_shared<app::TerminateRequest>([this](bool is_ending) { Reply(is_ending); },
                                                [this](std::function<void()> call) { CallSoon(std::move(call)); })};
    app::OpenFileQueue open_files_; ///< the opened files, held until SetOpenFilesHandler's handler
    /** SetMenuBar's bar, shared with the drawn bars. */
    std::shared_ptr<app::MenuBarController> bar_{std::make_shared<app::MenuBarController>()};
};

inline FakeAppWindow::FakeAppWindow(app::WindowOptions options, FakeAppPlatform &platform)
    : options_(std::move(options)), platform_(platform)
{
    platform_.windows_.push_back(this);
}

inline FakeAppWindow::~FakeAppWindow()
{
    auto &list = platform_.windows_;
    list.erase(std::remove(list.begin(), list.end(), this), list.end());
}
} // namespace reckless::test
