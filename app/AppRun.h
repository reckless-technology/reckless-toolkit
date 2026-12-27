#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "AppPlatform.h"
#include "Geometry.h"
#include "View.h"
#include "Window.h"

namespace reckless::app
{
/** What the command line asks of an app's window, of what every app on the toolkit takes. */
struct AppOptions
{
    bool                     is_smoke{false}; ///< --smoke: a launch's check - the window shown for a few frames, closed
    int                      smoke_frames{30}; ///< --smoke [frames]: the frames the window must draw before it quits
    std::vector<std::string> unknown;          ///< the arguments not understood, in order, for the product's own
};

/** The options of a command line: `--smoke`, with an optional count of frames after it, and every other argument
    kept in `unknown` in order - the product reads its own flags from there and leaves what it does not know, which
    RunApp reports.
    @param arguments  the arguments after the program's name
    @return           the options */
AppOptions ParseAppOptions(const std::vector<std::string> &arguments);

/** Makes the child window a top-level window's views are drawn in: window::CreateChildWindow, or a suite's own where
    there is no display.
    @param parent  the top-level window's native handle
    @param root    the views to draw; outlive the child window
    @param width   the content's width, in design pixels
    @param height  the content's height, in design pixels
    @param scale   the window's units per design pixel
    @param loop    the run loop the child window runs on, or null for its own
    @return        the child window, or null where none can be made */
using ChildMaker = std::function<std::unique_ptr<window::ChildWindow>(
    void *parent, view::View &root, int width, int height, float scale, std::unique_ptr<window::RunLoop> loop)>;

/** An app's answer to being asked whether it may end (AppRunHooks::on_end_query). */
enum class EndAnswer
{
    kEnd,    ///< end now
    kNotYet, ///< go on: the app is asking the person, or finishing something, and ends or declines later
};

/** What RunApp says of the app and its window: its name and version, and the hooks it calls. */
struct AppRunHooks
{
    /** Called once a display frame with the seconds since the last (view::FrameSteps); may be empty. */
    std::function<void(double seconds)> on_frame;
    /** Asked, on the main thread, before anything from outside the app's own code ends it: the window's close button,
        macOS's terminate request (the app menu's Quit, the Dock, a logout) and a termination signal (SIGTERM, SIGINT,
        SIGHUP on macOS and Linux). `kEnd` ends the app. `kNotYet` keeps the loop running, for as long as the app needs,
        with a macOS request held unanswered; the app then either

        - **ends itself** with `AppPlatform::Quit`, which always ends the app and is never asked about, or
        - **declines** with `AppPlatform::DeclineQuitFromOutside`, when the person cancels: a held macOS request is
          answered no, and a reason Windows shows for holding the session's end is taken away.

        Either may also be called inside the hook, before it returns `kNotYet`, and is then the answer.

        It is asked again at every further request, also while a question is already up: answer `kNotYet` and raise no
        second one; the one answer settles them all. RunApp keeps no note of a question being up, so an answer that is
        forgotten never leaves an app that cannot be closed. **An app that answers `kNotYet` to a termination signal
        stays alive** until it ends itself. An app's own Quit command asks its own question and then calls `Quit`. A
        smoke run is never asked, nor is an app whose session Windows ends by force (`on_session_end`, or without one
        `on_end`, runs at once); to hold a session's end on Windows, set `on_session_query`. Empty, as every app was
        before, ends the app at once. */
    std::function<EndAnswer()> on_end_query;
    /** The app's ending: called once with where the window stood, before it closes, whichever way the app ends;
        may be empty. Mostly as the loop returns; but **a macOS terminate request** (the app menu's Quit, the Dock, a
        logout) **and a Windows session end with no `on_session_end` call it while the loop is still running**, and the
        process ends after it with the loop never returning and no code after `RunApp` run: close and save what the
        app keeps here, never after `RunApp` returns. It runs on the main thread, never inside the app's own call to
        `Quit` (a card answered yes calls `Quit`, which returns first); nothing is drawn after it. */
    std::function<void(std::optional<std::pair<int, int>> position)> on_end;
    /** Called once the window is open, with it, before the loop runs - the place to hand a product the window it set
        a menu or a dialog's owner by; may be empty. */
    std::function<void(AppWindow &window)> on_open;
    /** Called once the child window the views are drawn in is made, with it, before the window is open to the person
        and before `on_open` - the place to ask it for what only it can give, the raw keys
        (window::ChildWindow::SetRawKeyCallback, window/RawKey.h); may be empty. */
    std::function<void(window::ChildWindow &child)> on_child;
    /** The window carries the app's menu bar (AppPlatform::SetMenuBar): opened with WindowOptions::menu_bar, so it
        shows the bar where the platform puts one on a window (Windows), and its child window handing on the keys its
        views do not take (ChildWindow::HandOnKeysTo), so the bar's shortcuts work whichever has the keyboard. */
    bool has_menu_bar{false};
    /** The window may go full screen (WindowOptions::may_go_full_screen): the app offers it - FullScreenMenuEntry in
        its View menu (app/AppFullScreen.h), a key of its own - and on macOS the green button takes the window to a
        full-screen space. Off, as every app was before, the window never goes full screen. */
    bool may_go_full_screen{false};
    /** The window goes full screen as the loop starts, where it may: an app that kept full screen at its last end
        (AppWindow::IsFullScreen in `on_end`) and chooses to open that way again. Its place and size are still the
        window's (`position`, the root's size), which it comes back to. Never in a smoke run, which ends before a Mac's
        animation would. */
    bool opens_full_screen{false};
    /** Called when the window goes full screen (true) or comes back (false), whoever asked: the place to set a menu's
        tick again (FullScreenMenuEntry) and to keep the choice (WindowOptions::full_screen_changed); may be empty. */
    std::function<void(bool is_full_screen)> on_full_screen;
    /** Called with the paths (UTF-8) of the files the system opens in the app, on the main thread, once the window
        exists and the loop runs - **never before** - both for a launch by document (a double-clicked file on macOS
        starts the program, and the paths come as the loop starts) and for a document opened while it runs. Each call
        is one batch, in the order the system gave them. Only macOS has such an event; **on Linux and Windows the
        callback is never called**, and the product reads its own command line (AppOptions::unknown) as it always did.
        Empty, as every app was before, leaves the program's open-file events unanswered exactly as they were. */
    std::function<void(const std::vector<std::string> &paths)> on_open_files;
    /** Called when the system ends the session (Windows, a log off or shut down), on the main thread, in place of the
        quit: the process may end as soon as it returns, so it must finish what the app keeps - close the project,
        write the settings - synchronously, asking nothing. The loop has not ended; the app's own ending after `RunApp`
        returns may run too, so the work is safe to repeat. Empty keeps the old behavior, the ordinary quit. */
    std::function<void()> on_session_end;
    /** Called when the system asks whether the session may end (Windows, a log off or shut down), on the main thread:
        returns why the end should wait - the app has begun asking the person, who answers through the platform's `Quit`
        or `DeclineQuitFromOutside` - or an empty string to let it end. Empty (the hook), as every app was before,
        lets the session end. If the system ends the session anyway, `on_session_end` runs. */
    std::function<std::string()> on_session_query;
};

/** An app on `platform`: its window, titled "<name>  v<version>", opened round `root` at the root's size (held to what
    fits the display it opens on, never under `minimum`) where it stood last (`position`) or centered, resizable down to
    `minimum`, its views drawn by `make_child`, the event loop run until the window is closed or the app is quit, the
    hooks called. Each argument the options did not understand is reported and ignored. A smoke run prints the name and
    the version, ends once the window has drawn its frames, and fails (3) where it drew none in twenty seconds.
    @param platform    the platform's windows and loop
    @param root        the window's views, sized to the window's content
    @param minimum     the smallest content the window may be resized to, in design pixels
    @param options     the command line's options
    @param name        the app's name, as the title bar, a smoke run and the messages give it
    @param version     the app's version, "MAJOR.MINOR.BUILD"
    @param make_child  makes the child window the views are drawn in
    @param hooks       what the app is told: each frame, the window opened, the loop's end
    @param position    where the window stood last, if known; else it is centered
    @return            the exit code: the loop's, 1 where no window could be shown, 3 for a smoke run that drew too
                       few frames */
int RunApp(AppPlatform &platform, view::View &root, gfx::PointI minimum, const AppOptions &options,
           const std::string &name, const std::string &version, const ChildMaker &make_child,
           const AppRunHooks &hooks = {}, std::optional<std::pair<int, int>> position = std::nullopt);
} // namespace reckless::app
