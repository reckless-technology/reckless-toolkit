// The child window (window/Window.h) where a suite can make one: on Linux, under xvfb-run, the files a desktop
// drags over an app's top-level window taken by the child window that fills it (ChildWindow::TakeDropsFor), through
// XDND's proxy - a drag source asks the top-level window under the pointer whether it takes files, never the windows
// inside it - the top-level marked as taking files with the child as its proxy, the child naming itself its own as the
// protocol asks of a proxy, the source's messages addressed to the top-level handed to the child, and its answers
// naming the window the source addressed. The suite plays the drag source on a connection of its own: the enter, a
// position, the paths when the child asks the selection for them, and the drop. On macOS, a scroll the system sends
// reaching the views with whether the system inverted the device's direction (natural scrolling), so a knob turns the
// way the wheel does. On Windows and on Linux, Ctrl with a letter reaching a text view as the letter with the primary
// modifier, as Command with a letter does on a Mac, so its Ctrl+A selects and its Ctrl+C copies - but not with Alt held
// too, where Ctrl+Alt may be AltGr. Elsewhere, and with no display, each is skipped; a run that promises a window
// (TestHostWindow's WindowRequired) fails instead. And on every platform, the paths a drag source's text/uri-list names
// (UriList.h), whatever the text holds.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "include/core/SkCanvas.h"
#include "include/core/SkImageInfo.h"

#include "SkiaCanvas.h"
#include "UriList.h"

TEST(ChildWindow, AUriListsFilePathsArePercentDecodedAndAStrayPercentIsItself)
{
    using reckless::window::PathsOfUriList;
    EXPECT_EQ(PathsOfUriList("file:///home/a/Room%20One.wav\r\nfile://machine/home/a/b%2Fc.nam\r\n"),
              (std::vector<std::string>{"/home/a/Room One.wav", "/home/a/b/c.nam"}))
        << "each line's path, decoded, past an empty host or this machine's";
    EXPECT_EQ(PathsOfUriList("# a comment\nhttp://example/x.wav\nfile:///a%c3%A9.wav\n"),
              (std::vector<std::string>{"/a\xc3\xa9.wav"}))
        << "comments and other schemes skipped, either case of hexadecimal digit";
    EXPECT_EQ(PathsOfUriList("file:///mixes/100%_wet.wav\r\n"), (std::vector<std::string>{"/mixes/100%_wet.wav"}))
        << "a '%' a drag source never escaped, followed by no hexadecimal digits: itself";
    EXPECT_EQ(PathsOfUriList("file:///a/1z%1z.wav\nfile:///a/end%\nfile:///a/end%4\nfile:///a/%41"),
              (std::vector<std::string>{"/a/1z%1z.wav", "/a/end%", "/a/end%4", "/a/A"}))
        << "half an escape, and a '%' at the line's end or one digit from it, themselves; a whole one at the end read";
}

#if defined(__linux__)
#include <poll.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "TestHostWindow.h"
#include "TextView.h"
#include "View.h"
#include "Window.h"

// Xlib last: its macros (None, Bool, Status) would reach into the headers above.
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

namespace
{
/** The run loop a Linux host gives a plug-in's window, turned by the suite: every descriptor the window watches - its
    connection, and its display clock's timer once it has one - read and its timer ticked on each turn, or either of
    them alone. Each watch reads only what its descriptor holds, so one turned with nothing to read does nothing. */
class TurnedLoop final : public reckless::window::RunLoop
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

    void Turn()
    {
        TurnWatches();
        TurnTimer();
    }

    /** Every watch called back, whatever its descriptor holds. */
    void TurnWatches()
    {
        for (std::size_t i = 0; i < watches_.size(); ++i)
        {
            watches_[i].ready();
        }
    }

    /** Up to `milliseconds` waited for any watched descriptor to have something to read, then every watch called back:
        what a host's loop does between its timer's ticks.
        @param milliseconds  the longest wait */
    void WaitOnWatches(int milliseconds)
    {
        std::vector<pollfd> descriptors;
        for (const Watch &watch : watches_)
        {
            descriptors.push_back({watch.fd, POLLIN, 0});
        }
        poll(descriptors.data(), descriptors.size(), milliseconds);
        TurnWatches();
    }

    /** The timer ticked, and nothing read. */
    void TurnTimer()
    {
        if (tick_)
        {
            tick_();
        }
    }

    /** @return  how many descriptors the window has asked to be watched */
    std::size_t watches() const noexcept
    {
        return watches_.size();
    }

  private:
    /** A descriptor watched, and what to call when it can be read. */
    struct Watch
    {
        int                   fd;    ///< the descriptor
        std::function<void()> ready; ///< called back on each turn
    };

    std::vector<Watch>    watches_; ///< every watch, in the order asked for
    std::function<void()> tick_;    ///< the timer's callback
};

/** The panel, as far as a drop asks of one: it takes capture files anywhere, and writes down what it hears. */
class DropTarget final : public reckless::view::View
{
  public:
    bool IsInterestedInFiles(const std::vector<std::string> &paths) const override
    {
        for (const std::string &path : paths)
        {
            if (path.ends_with(".nam"))
            {
                return true;
            }
        }
        return false;
    }

    void FileDragEnter(const std::vector<std::string> &paths, reckless::gfx::PointF) override
    {
        log.push_back("enter " + paths.front());
    }

    void FileDragExit() override
    {
        log.push_back("exit");
    }

    void FilesDropped(const std::vector<std::string> &paths, reckless::gfx::PointF) override
    {
        log.push_back("drop " + paths.front());
    }

    std::vector<std::string> log;
};

/** A window-valued property of `window`, or 0 for none. */
::Window WindowProperty(Display *display, ::Window window, Atom property)
{
    Atom           type   = 0;
    int            format = 0;
    unsigned long  count = 0, after = 0;
    unsigned char *data  = nullptr;
    ::Window       value = 0;
    if (XGetWindowProperty(display, window, property, 0, 1, False, XA_WINDOW, &type, &format, &count, &after, &data) ==
            Success &&
        data != nullptr && count == 1 && format == 32)
    {
        value = static_cast<::Window>(*reinterpret_cast<unsigned long *>(data));
    }
    if (data != nullptr)
    {
        XFree(data);
    }
    return value;
}

/** An atom-typed 32-bit property of `window` as a number - XdndAware's version - or -1 for none. */
long AtomProperty(Display *display, ::Window window, Atom property)
{
    Atom           type   = 0;
    int            format = 0;
    unsigned long  count = 0, after = 0;
    unsigned char *data  = nullptr;
    long           value = -1;
    if (XGetWindowProperty(display, window, property, 0, 1, False, XA_ATOM, &type, &format, &count, &after, &data) ==
            Success &&
        data != nullptr && count == 1 && format == 32)
    {
        value = *reinterpret_cast<long *>(data);
    }
    if (data != nullptr)
    {
        XFree(data);
    }
    return value;
}
} // namespace

TEST(ChildWindow, TakesTheDropsDraggedOverTheTopLevelItIsTheProxyOf)
{
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promises a window and there is no display";
        }
        GTEST_SKIP() << "no display";
    }
    top.Show(true);
    DropTarget  root;
    auto        loop  = std::make_unique<TurnedLoop>();
    TurnedLoop &turns = *loop;
    auto        child = reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::move(loop));
    ASSERT_NE(child, nullptr);
    child->TakeDropsFor(top.Parent());
    turns.Turn();

    Display *display = XOpenDisplay(nullptr);
    ASSERT_NE(display, nullptr);
    const auto toplevel   = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(top.Parent()));
    const Atom aware_atom = XInternAtom(display, "XdndAware", False);
    const Atom proxy_atom = XInternAtom(display, "XdndProxy", False);
    // The child's connection is not this one: what it asked of the server is waited for, a few milliseconds at a time.
    for (int i = 0; i < 200 && WindowProperty(display, toplevel, proxy_atom) == 0; ++i)
    {
        turns.Turn();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    ::Window tree_root = 0, tree_parent = 0, *children = nullptr;
    unsigned count = 0;
    ASSERT_NE(XQueryTree(display, toplevel, &tree_root, &tree_parent, &children, &count), 0);
    ASSERT_EQ(count, 1u) << "the child window in the top-level";
    const ::Window proxy = children[0];
    XFree(children);

    EXPECT_EQ(AtomProperty(display, toplevel, aware_atom), 5) << "the top-level takes drops, by XDND's fifth version";
    EXPECT_EQ(WindowProperty(display, toplevel, proxy_atom), proxy) << "through the child";
    EXPECT_EQ(WindowProperty(display, proxy, proxy_atom), proxy) << "which names itself its own proxy";

    // The drag source: a window of its own, owning the drag's selection, sending as a desktop's file manager sends -
    // to the proxy, the top-level named in each message.
    const ::Window source    = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 1, 1, 0, 0, 0);
    const Atom     selection = XInternAtom(display, "XdndSelection", False);
    const Atom     uri_list  = XInternAtom(display, "text/uri-list", False);
    const Atom     copy      = XInternAtom(display, "XdndActionCopy", False);
    XSetSelectionOwner(display, selection, source, CurrentTime);
    const auto send = [&](const char *type, long l1, long l2, long l3, long l4) {
        XEvent message{};
        message.xclient.type         = ClientMessage;
        message.xclient.window       = toplevel;
        message.xclient.message_type = XInternAtom(display, type, False);
        message.xclient.format       = 32;
        message.xclient.data.l[0]    = static_cast<long>(source);
        message.xclient.data.l[1]    = l1;
        message.xclient.data.l[2]    = l2;
        message.xclient.data.l[3]    = l3;
        message.xclient.data.l[4]    = l4;
        XSendEvent(display, proxy, False, NoEventMask, &message);
        XFlush(display);
    };

    // What the source hears: the selection asked for, answered with the file's URI; the child's answers.
    const std::string                file = "/tmp/reckless-dropped.nam";
    std::vector<XClientMessageEvent> heard;
    bool                             asked = false;
    const auto                       serve = [&] {
        while (XPending(display) > 0)
        {
            XEvent event;
            XNextEvent(display, &event);
            if (event.type == SelectionRequest)
            {
                const XSelectionRequestEvent &request = event.xselectionrequest;
                const std::string             uris    = "file://" + file + "\r\n";
                XChangeProperty(display, request.requestor, request.property, request.target, 8, PropModeReplace,
                                reinterpret_cast<const unsigned char *>(uris.data()), static_cast<int>(uris.size()));
                XEvent notify{};
                notify.xselection.type      = SelectionNotify;
                notify.xselection.requestor = request.requestor;
                notify.xselection.selection = request.selection;
                notify.xselection.target    = request.target;
                notify.xselection.property  = request.property;
                notify.xselection.time      = request.time;
                XSendEvent(display, request.requestor, False, NoEventMask, &notify);
                XFlush(display);
                asked = true;
            }
            else if (event.type == ClientMessage)
            {
                heard.push_back(event.xclient);
            }
        }
    };
    const auto settle = [&] {
        for (int i = 0; i < 40; ++i)
        {
            turns.Turn();
            serve();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };

    // The drag's point in the root's coordinates, as a file manager sends it, once the top-level is up: a window
    // manager frames and places a window as it maps it, after Show returns, and a point read before that is off the
    // window by the time the child reads it back (Cinnamon on Xorg, 2026-11-08). Xvfb has no window manager, and no
    // wait.
    for (int i = 0; i < 400; ++i)
    {
        XWindowAttributes attributes{};
        if (XGetWindowAttributes(display, toplevel, &attributes) != 0 && attributes.map_state == IsViewable)
        {
            break;
        }
        turns.Turn();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    XSync(display, False);
    int      x = 0, y = 0;
    ::Window under = 0;
    XTranslateCoordinates(display, proxy, DefaultRootWindow(display), 20, 30, &x, &y, &under);
    send("XdndEnter", 5L << 24, static_cast<long>(uri_list), 0, 0);
    send("XdndPosition", 0, (static_cast<long>(x) << 16) | static_cast<long>(y), CurrentTime, static_cast<long>(copy));
    settle();
    EXPECT_TRUE(asked) << "the child asked the selection for the paths";
    ASSERT_FALSE(heard.empty()) << "the child answered the position";
    EXPECT_EQ(heard.front().message_type, XInternAtom(display, "XdndStatus", False));
    EXPECT_EQ(static_cast<::Window>(heard.front().data.l[0]), toplevel) << "naming the window the source addressed";
    EXPECT_EQ(heard.front().data.l[1] & 1, 1) << "taking the drag";
    EXPECT_EQ(root.log, (std::vector<std::string>{"enter " + file})) << "the panel told the files came";

    heard.clear();
    send("XdndDrop", 0, CurrentTime, 0, 0);
    settle();
    EXPECT_EQ(root.log, (std::vector<std::string>{"enter " + file, "drop " + file}));
    ASSERT_FALSE(heard.empty()) << "the child answered the drop";
    EXPECT_EQ(heard.back().message_type, XInternAtom(display, "XdndFinished", False));
    EXPECT_EQ(static_cast<::Window>(heard.back().data.l[0]), toplevel);
    EXPECT_EQ(heard.back().data.l[1] & 1, 1) << "taken";

    child.reset(); // before the top-level it sits in
    XDestroyWindow(display, source);
    XCloseDisplay(display);
}

TEST(ChildWindow, CtrlWithALetterReachesTheViewsAsTheLetterWithThePrimaryModifier)
{
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promises a window and there is no display";
        }
        GTEST_SKIP() << "no display";
    }
    top.Show(true);
    reckless::view::View     root;
    reckless::view::TextView text{reckless::view::TextView::Style{}};
    root.SetBounds({240, 160});
    text.SetBounds({0, 0, 240, 160});
    root.AddChild(text);
    auto        loop  = std::make_unique<TurnedLoop>();
    TurnedLoop &turns = *loop;
    auto        child = reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::move(loop));
    ASSERT_NE(child, nullptr);
    turns.Turn();
    std::vector<std::string> copied;
    text.SetText("1. c4 e5");
    text.on_copy = [&](std::string copy) { copied.push_back(std::move(copy)); };
    root.host()->RequestKeyboardFocus(&text);

    Display *display = XOpenDisplay(nullptr);
    ASSERT_NE(display, nullptr);
    const auto toplevel  = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(top.Parent()));
    ::Window   tree_root = 0, tree_parent = 0, *children = nullptr;
    unsigned   count = 0;
    ASSERT_NE(XQueryTree(display, toplevel, &tree_root, &tree_parent, &children, &count), 0);
    ASSERT_EQ(count, 1u) << "the child window in the top-level";
    const ::Window window = children[0];
    XFree(children);
    // A key pressed in the child window, as the server delivers one, then the loop turned until it is heard.
    const auto press = [&](KeySym symbol, unsigned state) {
        XEvent key{};
        key.xkey.type        = KeyPress;
        key.xkey.display     = display;
        key.xkey.window      = window;
        key.xkey.root        = DefaultRootWindow(display);
        key.xkey.state       = state;
        key.xkey.keycode     = XKeysymToKeycode(display, symbol);
        key.xkey.same_screen = True;
        XSendEvent(display, window, False, KeyPressMask, &key);
        XFlush(display);
        for (int i = 0; i < 20; ++i)
        {
            turns.Turn();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    press(XK_a, ControlMask); // select all
    press(XK_c, ControlMask); // copy
    EXPECT_EQ(copied, (std::vector<std::string>{"1. c4 e5"})) << "Ctrl+A then Ctrl+C, as Command+A and +C on a Mac";
    press(XK_c, ControlMask | Mod1Mask);
    EXPECT_EQ(copied.size(), 1u) << "not with Alt held too";
    child.reset();
    XCloseDisplay(display);
}

TEST(ChildWindow, AViewThatTakesTheKeyboardBeforeTheWindowIsUpGetsXsFocusOnceItIs)
{
    // A view may take the keyboard as its window opens, before the top-level is mapped - before a window manager has
    // put it up, or before its owner has shown it at all. X's focus set on a window that is not viewable is a BadMatch,
    // which Xlib's default handler answers by ending the process (Cinnamon on Xorg, 2026-11-08): the window waits until
    // it is viewable, and then takes it.
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promises a window and there is no display";
        }
        GTEST_SKIP() << "no display";
    }
    reckless::view::View     root;
    reckless::view::TextView text{reckless::view::TextView::Style{}};
    root.SetBounds({240, 160});
    text.SetBounds({0, 0, 240, 160});
    root.AddChild(text);
    auto        loop  = std::make_unique<TurnedLoop>();
    TurnedLoop &turns = *loop;
    auto        child = reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::move(loop));
    ASSERT_NE(child, nullptr);
    turns.Turn();
    root.host()->RequestKeyboardFocus(&text); // the top-level not shown, so the child is not viewable
    turns.Turn();

    Display *display = XOpenDisplay(nullptr);
    ASSERT_NE(display, nullptr);
    const auto toplevel  = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(top.Parent()));
    ::Window   tree_root = 0, tree_parent = 0, *children = nullptr;
    unsigned   count = 0;
    ASSERT_NE(XQueryTree(display, toplevel, &tree_root, &tree_parent, &children, &count), 0);
    ASSERT_EQ(count, 1u) << "the child window in the top-level";
    const ::Window window = children[0];
    XFree(children);
    const auto focus = [display] {
        ::Window held   = 0;
        int      revert = 0;
        XGetInputFocus(display, &held, &revert);
        return held;
    };
    EXPECT_NE(focus(), window) << "not yet: the window is not viewable";

    top.Show(true);
    bool is_focused = false;
    for (int i = 0; i < 400 && !is_focused; ++i)
    {
        turns.Turn();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        is_focused = focus() == window;
    }
    EXPECT_TRUE(is_focused) << "the child took X's focus once it was viewable";
    child.reset();
    XCloseDisplay(display);
}

namespace
{
/** A panel that counts how often it is painted. */
class PaintCounter final : public reckless::view::View
{
  public:
    void Paint(reckless::gfx::Canvas &) override
    {
        ++painted;
    }

    int painted{0}; ///< how many times the tree was drawn through this view
};
} // namespace

TEST(ChildWindow, ATopLevelThatIsUnmappedIsNotDrawnOrGivenFramesAndDrawsOnceAsItIsMappedAgain)
{
    // The window manager unmaps a minimized top-level window and the child inside it is told nothing: it hears the
    // top-level's UnmapNotify and MapNotify (window/VisibilityGate.h, docs/window/hidden-windows.md).
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promises a window and there is no display";
        }
        GTEST_SKIP() << "no display";
    }
    reckless::view::View root;
    PaintCounter         counter;
    root.SetBounds({240, 160});
    counter.SetBounds({0, 0, 240, 160});
    root.AddChild(counter);
    auto        loop  = std::make_unique<TurnedLoop>();
    TurnedLoop &turns = *loop;
    auto        child = reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::move(loop));
    ASSERT_NE(child, nullptr);
    int frames = 0;
    child->SetFrameCallback([&] {
        ++frames;
        counter.Repaint();
    });
    EXPECT_FALSE(child->IsVisibleOnScreen()) << "made inside a top-level that is not mapped";

    const auto turn_until = [&](auto done) {
        for (int i = 0; i < 400 && !done(); ++i)
        {
            turns.WaitOnWatches(5);
            turns.TurnTimer();
        }
        return done();
    };
    top.Show(true);
    ASSERT_TRUE(turn_until([&] { return child->IsVisibleOnScreen() && counter.painted > 0; }))
        << "visible: drawn, as before";
    EXPECT_GT(frames, 0);

    top.Show(false);
    ASSERT_TRUE(turn_until([&] { return !child->IsVisibleOnScreen(); })) << "the unmap was heard";
    turns.Turn();
    const int painted_before = counter.painted;
    const int frames_before  = frames;
    for (int i = 0; i < 30; ++i)
    {
        counter.Repaint(); // the app asks for a redraw, again and again
        turns.Turn();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(counter.painted, painted_before) << "nothing drawn while unmapped";
    EXPECT_EQ(frames, frames_before) << "no frame callback while unmapped";

    child->SetFrameCallback(nullptr); // so that what is drawn next is the showing's own, and not a frame's
    top.Show(true);
    ASSERT_TRUE(turn_until([&] { return counter.painted > painted_before; })) << "drawn as it is mapped again";
    for (int i = 0; i < 20; ++i)
    {
        turns.Turn(); // anything else queued is read
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(counter.painted, painted_before + 1) << "the 30 requests made while unmapped were one draw, at once";
    EXPECT_TRUE(child->IsVisibleOnScreen());
    child.reset();
}

TEST(ChildWindow, AWindowThatOptedInToDrawingWhileHiddenKeepsGettingFramesAndPaintsWhileUnmapped)
{
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promises a window and there is no display";
        }
        GTEST_SKIP() << "no display";
    }
    reckless::view::View root;
    PaintCounter         counter;
    root.SetBounds({240, 160});
    counter.SetBounds({0, 0, 240, 160});
    root.AddChild(counter);
    auto        loop  = std::make_unique<TurnedLoop>();
    TurnedLoop &turns = *loop;
    auto        child = reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::move(loop));
    ASSERT_NE(child, nullptr);
    int frames = 0;
    child->SetFrameCallback([&] {
        ++frames;
        counter.Repaint();
    });
    child->SetDrawsWhileHidden(true); // as a launch check does; the top-level is not mapped
    for (int i = 0; i < 40 && (frames < 10 || counter.painted < 10); ++i)
    {
        turns.WaitOnWatches(5);
        turns.TurnTimer();
    }
    EXPECT_FALSE(child->IsVisibleOnScreen()) << "still not on a screen";
    EXPECT_GE(frames, 10) << "frames, hidden";
    EXPECT_GE(counter.painted, 10) << "and drawn, hidden";
    child.reset();
}

TEST(ChildWindow, ATopLevelTheWindowManagerHasIconicIsHiddenAndOneItHasNormalIsNot)
{
    // A window manager may keep a minimized window mapped and say so in WM_STATE (and _NET_WM_STATE_HIDDEN): iconic is
    // hidden, read on the PropertyNotify. Nothing else is guessed: a mapped window that is covered is drawn.
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promises a window and there is no display";
        }
        GTEST_SKIP() << "no display";
    }
    reckless::view::View root;
    root.SetBounds({240, 160});
    top.Show(true);
    auto        loop  = std::make_unique<TurnedLoop>();
    TurnedLoop &turns = *loop;
    auto        child = reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::move(loop));
    ASSERT_NE(child, nullptr);
    ASSERT_TRUE(child->IsVisibleOnScreen());

    Display *display = XOpenDisplay(nullptr);
    ASSERT_NE(display, nullptr);
    const auto toplevel  = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(top.Parent()));
    const Atom wm_state  = XInternAtom(display, "WM_STATE", False);
    const auto set_state = [&](long state) {
        const long value[2] = {state, 0};
        XChangeProperty(display, toplevel, wm_state, wm_state, 32, PropModeReplace,
                        reinterpret_cast<const unsigned char *>(value), 2);
        XSync(display, False);
    };
    const auto turn_until = [&](bool wanted) {
        for (int i = 0; i < 400 && child->IsVisibleOnScreen() != wanted; ++i)
        {
            turns.WaitOnWatches(5);
            turns.TurnTimer();
        }
        return child->IsVisibleOnScreen() == wanted;
    };
    set_state(IconicState);
    EXPECT_TRUE(turn_until(false)) << "iconic: hidden";
    set_state(NormalState);
    EXPECT_TRUE(turn_until(true)) << "normal again: visible";
    child.reset();
    XCloseDisplay(display);
}

namespace
{
/** The panel, as far as the keys ask of one: it wants the keyboard, takes every key the views are given, and counts
    them. */
class KeyCounter final : public reckless::view::View
{
  public:
    bool WantsKeyboardFocus() const override
    {
        return true;
    }

    bool KeyPressed(const reckless::view::KeyEvent &) override
    {
        ++taken;
        return true;
    }

    int taken{0}; ///< how many keys the views were given
};
} // namespace

TEST(ChildWindow, TheRawKeysGiveEveryEdgeAndLeaveTheViewsWhatTheyAlwaysHad)
{
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promises a window and there is no display";
        }
        GTEST_SKIP() << "no display";
    }
    top.Show(true);
    KeyCounter root;
    root.SetBounds({240, 160});
    auto        loop  = std::make_unique<TurnedLoop>();
    TurnedLoop &turns = *loop;
    auto        child = reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::move(loop));
    ASSERT_NE(child, nullptr);
    turns.Turn();
    root.host()->RequestKeyboardFocus(&root);

    Display *display = XOpenDisplay(nullptr);
    ASSERT_NE(display, nullptr);
    const auto toplevel  = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(top.Parent()));
    ::Window   tree_root = 0, tree_parent = 0, *children = nullptr;
    unsigned   count = 0;
    ASSERT_NE(XQueryTree(display, toplevel, &tree_root, &tree_parent, &children, &count), 0);
    ASSERT_EQ(count, 1u) << "the child window in the top-level";
    const ::Window window = children[0];
    XFree(children);

    std::vector<reckless::window::RawKeyEvent> heard;
    child->SetRawKeyCallback([&](const reckless::window::RawKeyEvent &key) { heard.push_back(key); });

    // A key edge sent to the child window as the server delivers one, then the loop turned until it is heard. Each
    // carries a server time of its own: two stamped alike would be auto-repeat's release and press (RawKey.h's
    // IsX11AutoRepeatRelease) on a server that does not give detectable auto-repeat.
    Time       stamp = 100;
    const auto edge  = [&](KeySym symbol, bool is_down) {
        XEvent key{};
        key.xkey.type        = is_down ? KeyPress : KeyRelease;
        key.xkey.display     = display;
        key.xkey.window      = window;
        key.xkey.root        = DefaultRootWindow(display);
        key.xkey.state       = 0;
        key.xkey.time        = stamp;
        key.xkey.keycode     = XKeysymToKeycode(display, symbol);
        key.xkey.same_screen = True;
        stamp += 100;
        XSendEvent(display, window, False, is_down ? KeyPressMask : KeyReleaseMask, &key);
        XFlush(display);
        for (int i = 0; i < 20; ++i)
        {
            turns.Turn();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };

    // The right arrow held until it repeats and then let go: three edges, and the views given the two presses they
    // were always given and no release, which they have no event for.
    edge(XK_Right, true);
    edge(XK_Right, true);
    edge(XK_Right, false);
    ASSERT_EQ(heard.size(), 3u);
    EXPECT_TRUE(heard[0].is_down);
    EXPECT_FALSE(heard[0].is_repeat) << "the first press the window delivers is never a repeat";
    EXPECT_EQ(heard[0].named_key, reckless::view::Key::kRight) << "the toolkit's own name, where it has one";
    EXPECT_EQ(heard[0].physical_key_code, static_cast<std::uint32_t>(XKeysymToKeycode(display, XK_Right)))
        << "X's keycode, which is the physical key";
    EXPECT_EQ(heard[0].platform_key_code, heard[0].physical_key_code) << "and its own code besides";
    EXPECT_TRUE(heard[1].is_repeat) << "a press of a key the window has said is down";
    EXPECT_FALSE(heard[2].is_down);
    EXPECT_EQ(root.taken, 2) << "the views were given the two presses and nothing else";

    // The space bar, which the views' own enum does not name, and two keys held at once, each its own.
    heard.clear();
    edge(XK_space, true);
    edge(XK_a, true);
    ASSERT_EQ(heard.size(), 2u);
    EXPECT_EQ(heard[0].named_key, reckless::view::Key::kNone) << "the space bar has no name in the views' enum";
    EXPECT_EQ(heard[0].physical_key_code, static_cast<std::uint32_t>(XKeysymToKeycode(display, XK_space)));
    EXPECT_FALSE(heard[1].is_repeat) << "another key is not a repeat of the one already held";

    // The keyboard gone elsewhere: both keys still held are let go.
    heard.clear();
    XEvent focus{};
    focus.xfocus.type    = FocusOut;
    focus.xfocus.display = display;
    focus.xfocus.window  = window;
    focus.xfocus.mode    = NotifyNormal;
    focus.xfocus.detail  = NotifyAncestor;
    XSendEvent(display, window, False, FocusChangeMask, &focus);
    XFlush(display);
    for (int i = 0; i < 20; ++i)
    {
        turns.Turn();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_EQ(heard.size(), 2u) << "an up for each key still held, oldest first";
    EXPECT_FALSE(heard[0].is_down);
    EXPECT_FALSE(heard[1].is_down);
    EXPECT_EQ(heard[0].physical_key_code, static_cast<std::uint32_t>(XKeysymToKeycode(display, XK_space)));
    EXPECT_EQ(heard[1].physical_key_code, static_cast<std::uint32_t>(XKeysymToKeycode(display, XK_a)));

    // A callback taken back is told nothing more.
    heard.clear();
    child->SetRawKeyCallback(nullptr);
    edge(XK_Right, true);
    edge(XK_Right, false);
    EXPECT_TRUE(heard.empty());
    child.reset();
    XCloseDisplay(display);
}

namespace
{
/** A view that writes down the middle button, the wheel with its modifiers and the function keys it is given. */
class DawProbe final : public reckless::view::View
{
  public:
    DawProbe()
    {
        takes_middle_button = true;
    }

    std::vector<std::string> log;

    bool WantsKeyboardFocus() const override
    {
        return true;
    }

    void MouseDown(const reckless::view::MouseEvent &e) override
    {
        log.push_back(std::string("down") + (e.middle ? " middle" : "") + (e.right ? " right" : ""));
    }

    void MouseUp(const reckless::view::MouseEvent &e) override
    {
        log.push_back(std::string("up") + (e.middle ? " middle" : ""));
    }

    bool MouseWheel(const reckless::view::MouseEvent &e) override
    {
        log.push_back("wheel " + std::to_string(static_cast<int>(e.wheel_x)) + "," +
                      std::to_string(static_cast<int>(e.wheel_y)) + (e.modifiers.control ? " control" : "") +
                      (e.modifiers.command ? " command" : "") + (e.modifiers.shift ? " shift" : ""));
        return true;
    }

    bool KeyPressed(const reckless::view::KeyEvent &key) override
    {
        const int function = static_cast<int>(key.key) - static_cast<int>(reckless::view::Key::kF1);
        log.push_back(function >= 0 && function < 12 ? "F" + std::to_string(function + 1) : "key");
        return true;
    }
};
} // namespace

TEST(ChildWindow, AMiddlePressTheWheelWithItsModifiersAndTheFunctionKeysReachAViewOnLinux)
{
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promises a window and there is no display";
        }
        GTEST_SKIP() << "no display";
    }
    top.Show(true);
    reckless::view::View root;
    DawProbe             probe;
    root.SetBounds({240, 160});
    probe.SetBounds({0, 0, 240, 160});
    root.AddChild(probe);
    auto        loop  = std::make_unique<TurnedLoop>();
    TurnedLoop &turns = *loop;
    auto        child = reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::move(loop));
    ASSERT_NE(child, nullptr);
    turns.Turn();
    root.host()->RequestKeyboardFocus(&probe);

    Display *display = XOpenDisplay(nullptr);
    ASSERT_NE(display, nullptr);
    const auto toplevel  = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(top.Parent()));
    ::Window   tree_root = 0, tree_parent = 0, *children = nullptr;
    unsigned   count = 0;
    ASSERT_NE(XQueryTree(display, toplevel, &tree_root, &tree_parent, &children, &count), 0);
    ASSERT_EQ(count, 1u);
    const ::Window window = children[0];
    XFree(children);
    const auto settle = [&] {
        XFlush(display);
        for (int i = 0; i < 20; ++i)
        {
            turns.Turn();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    const auto button = [&](unsigned which, bool is_down, unsigned state) {
        XEvent e{};
        e.xbutton.type        = is_down ? ButtonPress : ButtonRelease;
        e.xbutton.display     = display;
        e.xbutton.window      = window;
        e.xbutton.root        = DefaultRootWindow(display);
        e.xbutton.x           = 20;
        e.xbutton.y           = 20;
        e.xbutton.state       = state;
        e.xbutton.button      = which;
        e.xbutton.same_screen = True;
        XSendEvent(display, window, False, is_down ? ButtonPressMask : ButtonReleaseMask, &e);
        settle();
    };
    button(Button2, true, 0);
    button(Button2, false, Button2Mask);
    button(Button4, true, ControlMask); // the wheel away from the player, Control held: a zoom
    button(6, true, ShiftMask);         // the wheel tilted left, Shift held
    XEvent key{};
    key.xkey.type        = KeyPress;
    key.xkey.display     = display;
    key.xkey.window      = window;
    key.xkey.root        = DefaultRootWindow(display);
    key.xkey.keycode     = XKeysymToKeycode(display, XK_F5);
    key.xkey.same_screen = True;
    XSendEvent(display, window, False, KeyPressMask, &key);
    settle();
    EXPECT_EQ(probe.log, (std::vector<std::string>{"down middle", "up middle", "wheel 0,20 control command",
                                                   "wheel 20,0 shift", "F5"}))
        << "the middle button as itself, the wheel's travel and the keys held with it (Control is the primary here "
           "too), F5 by name";
    child.reset();
    XCloseDisplay(display);
}

namespace
{
/** A view that wants the keyboard and writes down the stroke of each key it is given. */
class StrokeProbe final : public reckless::view::View
{
  public:
    std::vector<std::string> log;

    bool WantsKeyboardFocus() const override
    {
        return true;
    }

    bool KeyPressed(const reckless::view::KeyEvent &key) override
    {
        log.push_back(Describe(key));
        return true;
    }

    /** A key as "stroke <character or key number> shift keypad".
        @param key  the key
        @return     the text */
    static std::string Describe(const reckless::view::KeyEvent &key)
    {
        using reckless::view::ShortcutKey;
        std::string text = "stroke ";
        text += key.stroke.key == ShortcutKey::kCharacter ? std::string(1, static_cast<char>(key.stroke.character))
                                                          : std::to_string(static_cast<int>(key.stroke.key));
        text += key.stroke.shift ? " shift" : "";
        text += key.stroke.keypad ? " keypad" : "";
        return text;
    }
};
} // namespace

TEST(ChildWindow, AViewIsGivenTheUnshiftedStrokeAndAKeyCaptureTakesTheKeysBeforeIt)
{
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promises a window and there is no display";
        }
        GTEST_SKIP() << "no display";
    }
    top.Show(true);
    reckless::view::View root;
    StrokeProbe          probe;
    root.SetBounds({240, 160});
    probe.SetBounds({0, 0, 240, 160});
    root.AddChild(probe);
    auto        loop  = std::make_unique<TurnedLoop>();
    TurnedLoop &turns = *loop;
    auto        child = reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::move(loop));
    ASSERT_NE(child, nullptr);
    turns.Turn();
    root.host()->RequestKeyboardFocus(&probe);

    Display *display = XOpenDisplay(nullptr);
    ASSERT_NE(display, nullptr);
    const auto toplevel  = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(top.Parent()));
    ::Window   tree_root = 0, tree_parent = 0, *children = nullptr;
    unsigned   count = 0;
    ASSERT_NE(XQueryTree(display, toplevel, &tree_root, &tree_parent, &children, &count), 0);
    ASSERT_EQ(count, 1u);
    const ::Window window = children[0];
    XFree(children);
    const auto press = [&](KeySym symbol, unsigned state) {
        XEvent key{};
        key.xkey.type        = KeyPress;
        key.xkey.display     = display;
        key.xkey.window      = window;
        key.xkey.root        = DefaultRootWindow(display);
        key.xkey.keycode     = XKeysymToKeycode(display, symbol);
        key.xkey.state       = state;
        key.xkey.same_screen = True;
        XSendEvent(display, window, False, KeyPressMask, &key);
        XFlush(display);
        for (int i = 0; i < 20; ++i)
        {
            turns.Turn();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    press(XK_a, ShiftMask);
    press(XK_space, 0);
    press(XK_KP_7, 0);
    EXPECT_EQ(probe.log, (std::vector<std::string>{"stroke a shift", "stroke 5", "stroke 7 keypad"}))
        << "the key unshifted whatever it typed, the space bar by name, the keypad as the keypad's";

    probe.log.clear();
    std::vector<std::string> captured;
    root.host()->SetKeyCapture([&](const reckless::view::KeyEvent &key) {
        captured.push_back(StrokeProbe::Describe(key));
        return true;
    });
    press(XK_space, 0);
    press(XK_a, 0);
    root.host()->SetKeyCapture({});
    press(XK_a, 0);
    EXPECT_EQ(captured, (std::vector<std::string>{"stroke 5", "stroke a"})) << "Space and a letter are the capture's";
    EXPECT_EQ(probe.log, (std::vector<std::string>{"stroke a"})) << "and the view has keys again once it ends";
    child.reset();
    XCloseDisplay(display);
}

TEST(ChildWindow, ADialogForSeveralFilesOrAFolderAsksTheDesktopsDialogForThemAndAnswersEveryPath)
{
    // The desktop's dialog is zenity or kdialog, run as a process: this suite puts a zenity of its own first on the
    // PATH, which writes down the arguments it was run with and answers as the real one does - one path to a line.
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promises a window and there is no display";
        }
        GTEST_SKIP() << "no display";
    }
    top.Show(true);
    char folder_template[] = "/tmp/reckless-dialog-XXXXXX";
    ASSERT_NE(mkdtemp(folder_template), nullptr);
    const std::string folder = folder_template;
    const std::string script = folder + "/zenity";
    {
        std::FILE *file = std::fopen(script.c_str(), "w");
        ASSERT_NE(file, nullptr);
        std::fprintf(file,
                     "#!/bin/sh\nprintf '%%s\\n' \"$*\" > '%s/args'\n"
                     "case \"$*\" in\n"
                     "*--directory*) printf '/home/a/New Project\\n';;\n"
                     "*--multiple*) printf '/home/a/one.wav\\n/home/a/two words.wav\\n/home/a/3.wav\\n';;\n"
                     "*--file-selection*) printf '/home/a/single.wav\\n';;\nesac\n",
                     folder.c_str());
        std::fclose(file);
        ASSERT_EQ(chmod(script.c_str(), 0755), 0);
    }
    const std::string old_path = std::getenv("PATH") != nullptr ? std::getenv("PATH") : "";
    setenv("PATH", (folder + ":" + old_path).c_str(), 1);

    reckless::view::View root;
    root.SetBounds({240, 160});
    auto        loop  = std::make_unique<TurnedLoop>();
    TurnedLoop &turns = *loop;
    auto        child = reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::move(loop));
    ASSERT_NE(child, nullptr);
    turns.Turn();
    const auto arguments = [&folder] {
        std::string text;
        if (std::FILE *file = std::fopen((folder + "/args").c_str(), "r"))
        {
            char buffer[512];
            while (std::fgets(buffer, sizeof(buffer), file) != nullptr)
            {
                text += buffer;
            }
            std::fclose(file);
        }
        return text;
    };
    const auto ask = [&](const reckless::view::FileRequest &request, bool several) {
        std::vector<std::string> answer;
        bool                     answered = false;
        const auto               done     = [&answer, &answered](std::vector<std::string> paths) {
            answer   = std::move(paths);
            answered = true;
        };
        if (several)
        {
            root.host()->ChooseFiles(request, [&done](const std::vector<std::string> &paths) { done(paths); });
        }
        else
        {
            root.host()->ChooseFile(request, [&done](const std::string &path) {
                done(path.empty() ? std::vector<std::string>{} : std::vector<std::string>{path});
            });
        }
        for (int i = 0; i < 500 && !answered; ++i)
        {
            turns.Turn();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        EXPECT_TRUE(answered) << "the dialog answered";
        return answer;
    };

    reckless::view::FileRequest request;
    request.title    = "Add audio";
    request.patterns = {"*.wav"};
    request.multiple = true;
    EXPECT_EQ(ask(request, true),
              (std::vector<std::string>{"/home/a/one.wav", "/home/a/two words.wav", "/home/a/3.wav"}))
        << "every path of a multiple open, in the dialog's order, a space in one of them whole";
    EXPECT_NE(arguments().find("--multiple"), std::string::npos) << arguments();
    EXPECT_NE(arguments().find("*.wav"), std::string::npos) << "the patterns still filter";

    reckless::view::FileRequest project;
    project.title         = "New project";
    project.choose_folder = true;
    project.patterns      = {"*.wav"}; // a folder has no pattern: ignored
    EXPECT_EQ(ask(project, true), (std::vector<std::string>{"/home/a/New Project"})) << "the folder's path";
    EXPECT_NE(arguments().find("--directory"), std::string::npos) << arguments();
    EXPECT_EQ(arguments().find("*.wav"), std::string::npos) << "no pattern asked of a folder";

    reckless::view::FileRequest one;
    one.title = "Open";
    EXPECT_EQ(ask(one, false), (std::vector<std::string>{"/home/a/single.wav"}))
        << "the single dialog as it always was";
    EXPECT_EQ(arguments().find("--multiple"), std::string::npos) << arguments();
    EXPECT_EQ(arguments().find("--directory"), std::string::npos) << arguments();

    // A request for several, through the single dialog, is the first of them: a caller that never asked for the list.
    EXPECT_EQ(ask(request, false), (std::vector<std::string>{"/home/a/one.wav"}));

    child.reset();
    setenv("PATH", old_path.c_str(), 1);
    unlink(script.c_str());
    unlink((folder + "/args").c_str());
    rmdir(folder.c_str());
}
#else
TEST(ChildWindow, TakesTheDropsDraggedOverTheTopLevelItIsTheProxyOf)
{
    GTEST_SKIP() << "XDND is X11's: a drag on macOS and Windows reaches the view or window under it";
}
#endif

#if defined(_WIN32)
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "TextView.h"
#include "View.h"
#include "Window.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

TEST(ChildWindow, CtrlWithALetterReachesTheViewsAsTheLetterWithThePrimaryModifier)
{
    // A window to sit in, never shown: the keys are sent to the child, whose views hear them as its loop would.
    HWND top = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 240, 160, nullptr, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
    ASSERT_NE(top, nullptr);
    reckless::view::View     root;
    reckless::view::TextView text{reckless::view::TextView::Style{}};
    root.SetBounds({240, 160});
    text.SetBounds({0, 0, 240, 160});
    root.AddChild(text);
    auto child = reckless::window::CreateChildWindow(top, root, 240, 160, 1.0f);
    ASSERT_NE(child, nullptr);
    HWND window = GetWindow(top, GW_CHILD);
    ASSERT_NE(window, nullptr);
    std::vector<std::string> copied;
    text.SetText("1. c4 e5");
    text.on_copy = [&](std::string copy) { copied.push_back(std::move(copy)); };
    root.host()->RequestKeyboardFocus(&text);

    // Ctrl held in this thread's keyboard state, which the window reads: a sent message carries none of its own.
    const auto hold = [](BYTE vk, bool down) {
        BYTE state[256]{};
        GetKeyboardState(state);
        state[vk] = down ? 0x80 : 0;
        SetKeyboardState(state);
    };
    hold(VK_CONTROL, true);
    SendMessageW(window, WM_KEYDOWN, 'A', 0); // select all
    SendMessageW(window, WM_KEYDOWN, 'C', 0); // copy
    hold(VK_MENU, true);
    SendMessageW(window, WM_KEYDOWN, 'C', 0);
    hold(VK_MENU, false);
    hold(VK_CONTROL, false);
    EXPECT_EQ(copied, (std::vector<std::string>{"1. c4 e5"}))
        << "Ctrl+A then Ctrl+C, as Command+A and +C on a Mac; not with Alt held too";
    SendMessageW(window, WM_KEYDOWN, 'C', 0);
    EXPECT_EQ(copied.size(), 1u) << "a letter alone is typing, which its WM_CHAR brings";
    child.reset();
    DestroyWindow(top);
}

namespace
{
/** A key message's lparam as Windows writes it.
    @param scan_code  the scan code the keyboard sent
    @param extended   true for one of the extended keys, which Windows marks in bit 24
    @param was_down   true where the key was already down, which Windows marks in bit 30
    @return           the lparam */
LPARAM KeyMessageFlags(UINT scan_code, bool extended, bool was_down)
{
    LPARAM flags = 1 | (static_cast<LPARAM>(scan_code) << 16);
    flags |= extended ? (static_cast<LPARAM>(1) << 24) : 0;
    flags |= was_down ? (static_cast<LPARAM>(1) << 30) : 0;
    return flags;
}

/** The panel, as far as the keys ask of one: it wants the keyboard, takes every key the views are given, and counts
    them. */
class KeyCounter final : public reckless::view::View
{
  public:
    bool WantsKeyboardFocus() const override
    {
        return true;
    }

    bool KeyPressed(const reckless::view::KeyEvent &) override
    {
        ++taken;
        return true;
    }

    int taken{0}; ///< how many keys the views were given
};
} // namespace

TEST(ChildWindow, TheRawKeysGiveEveryEdgeAndLeaveTheViewsWhatTheyAlwaysHad)
{
    HWND top = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 240, 160, nullptr, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
    ASSERT_NE(top, nullptr);
    KeyCounter root;
    root.SetBounds({240, 160});
    auto child = reckless::window::CreateChildWindow(top, root, 240, 160, 1.0f);
    ASSERT_NE(child, nullptr);
    HWND window = GetWindow(top, GW_CHILD);
    ASSERT_NE(window, nullptr);
    root.host()->RequestKeyboardFocus(&root);

    // First with no one asking: the right arrow's down is the views', its up Windows' own, as it always was.
    SendMessageW(window, WM_KEYDOWN, VK_RIGHT, KeyMessageFlags(0x4D, true, false));
    SendMessageW(window, WM_KEYUP, VK_RIGHT, KeyMessageFlags(0x4D, true, true));
    EXPECT_EQ(root.taken, 1) << "a key down to the views, and a key up to no one";
    const int before = root.taken;

    std::vector<reckless::window::RawKeyEvent> heard;
    child->SetRawKeyCallback([&](const reckless::window::RawKeyEvent &key) { heard.push_back(key); });

    // The right arrow again, held until it repeats and then let go: the first down is no repeat whatever Windows' own
    // bit 30 says of it, since the window has not said the key is down.
    SendMessageW(window, WM_KEYDOWN, VK_RIGHT, KeyMessageFlags(0x4D, true, true));
    SendMessageW(window, WM_KEYDOWN, VK_RIGHT, KeyMessageFlags(0x4D, true, true));
    SendMessageW(window, WM_KEYUP, VK_RIGHT, KeyMessageFlags(0x4D, true, true));
    ASSERT_EQ(heard.size(), 3u);
    EXPECT_TRUE(heard[0].is_down);
    EXPECT_FALSE(heard[0].is_repeat) << "the first down the window delivers is never a repeat";
    EXPECT_EQ(heard[0].platform_key_code, static_cast<std::uint32_t>(VK_RIGHT));
    EXPECT_EQ(heard[0].physical_key_code, 0xE04Du) << "the scan code out of the message's flags, extended";
    EXPECT_EQ(heard[0].named_key, reckless::view::Key::kRight) << "the toolkit's own name, where it has one";
    EXPECT_TRUE(heard[1].is_down);
    EXPECT_TRUE(heard[1].is_repeat) << "a down of a key the window has said is down";
    EXPECT_FALSE(heard[2].is_down);
    EXPECT_FALSE(heard[2].is_repeat);
    EXPECT_EQ(root.taken, before + 2) << "the views were given the two downs and nothing else: the key ups are not "
                                         "theirs, and the raw keys took none of the downs away";

    // The space bar, which the views' own enum does not name and whose down they are not given at all - its character
    // comes in a WM_CHAR of its own - delivered raw like any other key.
    heard.clear();
    const int before_space = root.taken;
    SendMessageW(window, WM_KEYDOWN, VK_SPACE, KeyMessageFlags(0x39, false, false));
    SendMessageW(window, WM_KEYUP, VK_SPACE, KeyMessageFlags(0x39, false, true));
    ASSERT_EQ(heard.size(), 2u) << "the space bar's two edges, which the views have no name for";
    EXPECT_EQ(heard[0].physical_key_code, 0x39u);
    EXPECT_EQ(heard[0].named_key, reckless::view::Key::kNone);
    EXPECT_FALSE(heard[1].is_down);
    EXPECT_EQ(root.taken, before_space) << "and the views given nothing of it, as they never were";

    // The two shift keys, whose virtual-key code is one and whose scan codes are two: the second is its own key, not a
    // repeat of the first, and the up pairs with the key that sent it.
    heard.clear();
    SendMessageW(window, WM_KEYDOWN, VK_SHIFT, KeyMessageFlags(0x2A, false, false));
    SendMessageW(window, WM_KEYDOWN, VK_SHIFT, KeyMessageFlags(0x36, false, false));
    SendMessageW(window, WM_KEYUP, VK_SHIFT, KeyMessageFlags(0x2A, false, true));
    ASSERT_EQ(heard.size(), 3u);
    EXPECT_FALSE(heard[1].is_repeat) << "the other shift key is another key";
    EXPECT_EQ(heard[1].physical_key_code, 0x36u);
    EXPECT_FALSE(heard[2].is_down);
    EXPECT_EQ(heard[2].physical_key_code, 0x2Au);

    // The keyboard gone elsewhere: the right shift and the left control are still held, and both are let go.
    heard.clear();
    SendMessageW(window, WM_KEYDOWN, VK_CONTROL, KeyMessageFlags(0x1D, false, false));
    heard.clear();
    SendMessageW(window, WM_KILLFOCUS, 0, 0);
    ASSERT_EQ(heard.size(), 2u) << "an up for each key still held, oldest first";
    EXPECT_EQ(heard[0].physical_key_code, 0x36u);
    EXPECT_EQ(heard[1].physical_key_code, 0x1Du);
    EXPECT_FALSE(heard[0].is_down);
    EXPECT_FALSE(heard[1].is_down);

    // An up for a key whose down was never delivered is no one's, and a callback taken back is told nothing more.
    heard.clear();
    SendMessageW(window, WM_KEYUP, VK_SPACE, KeyMessageFlags(0x39, false, true));
    EXPECT_TRUE(heard.empty()) << "the key went down before the window had the keyboard";
    child->SetRawKeyCallback(nullptr);
    SendMessageW(window, WM_KEYDOWN, VK_SPACE, KeyMessageFlags(0x39, false, false));
    SendMessageW(window, WM_KEYUP, VK_SPACE, KeyMessageFlags(0x39, false, true));
    EXPECT_TRUE(heard.empty()) << "nothing reaches a callback that was taken back";
    child.reset();
    DestroyWindow(top);
}
#endif

#if defined(__APPLE__)
#include "TestHostWindow.h"
#include "View.h"
#include "Window.h"

namespace
{
/** The panel, as far as a wheel asks of one: it takes every scroll, and writes down each one's distance and whether
    the system inverted the device's direction. */
class WheelTarget final : public reckless::view::View
{
  public:
    bool MouseWheel(const reckless::view::MouseEvent &e) override
    {
        heard.emplace_back(e.wheel_y, e.wheel_reversed);
        return true;
    }

    std::vector<std::pair<float, bool>> heard;
};
} // namespace

TEST(ChildWindow, AScrollSaysWhetherTheSystemInvertedTheDevicesDirection)
{
    // Natural scrolling, macOS's default, inverts the device's direction and says so: the views hear it (a knob then
    // follows the wheel rather than the content, as on Windows and Linux), and a scroll from a device it leaves alone
    // says it is not.
    reckless::test::TestHostWindow top(240, 160);
    ASSERT_TRUE(top.Valid());
    WheelTarget root;
    root.SetBounds({240, 160});
    auto child = reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f);
    ASSERT_NE(child, nullptr);
    ASSERT_TRUE(top.ScrollWheel(7.0f, true)) << "the system marks a scroll inverted";
    ASSERT_TRUE(top.ScrollWheel(-3.0f, false));
    EXPECT_EQ(root.heard, (std::vector<std::pair<float, bool>>{{7.0f, true}, {-3.0f, false}}))
        << "each scroll's pixels as sent, and whether it was inverted";
    child.reset(); // before the window it sits in
}
#endif

// ------------------------------------------------------------------------------------------------------------------
// How the window paces its frame callback (window/FramePacing.h, ChildWindow::SetFramePacing), on a real window with
// whatever display clock the machine running the suite has. What each of these holds, and why it holds no rate, is
// tests/FramePacingRule.h, which the macOS half uses too. Windows' and Linux's are here; macOS's are in
// test_child_window_mac.mm, which is compiled as Objective-C++ and so can reach AppKit's run loop.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <vector>

#include "FramePacing.h"
#include "FramePacingRule.h"
#include "View.h"
#include "Window.h"

namespace
{
using reckless::test::HoldsWhicheverPacingItReached;
using reckless::window::ChildWindow;
using reckless::window::FramePacing;
using reckless::window::FramePacingFallback;
using reckless::window::FramePacingState;
using reckless::window::FrameRequest;
} // namespace

#if defined(_WIN32)
#include <tlhelp32.h> // windows.h first, which the top of this file has included and this needs for its types

namespace
{
/** A panel that says what it learned of the canvas it was painted on: whether the canvas has a GPU context, and whether
    its pixels can be written by hand, which a product's skin relies on where it has them. */
class CanvasWitness final : public reckless::view::View
{
  public:
    void Paint(reckless::gfx::Canvas &canvas) override
    {
        canvas.FillAll(reckless::gfx::Color::FromRgb(20, 40, 60));
        ++paints;
        if (auto *skia_canvas = dynamic_cast<reckless::gfx::SkiaCanvas *>(&canvas))
        {
            SkImageInfo info;
            std::size_t row_bytes = 0;
            is_on_gpu             = skia_canvas->skia().recordingContext() != nullptr;
            has_pixels_in_memory  = skia_canvas->skia().accessTopLayerPixels(&info, &row_bytes) != nullptr;
            is_raster_as_before   = info.colorType() == kBGRA_8888_SkColorType && row_bytes == info.width() * 4u;
        }
    }

    int  paints{0};                   ///< how many times it has been painted.
    bool is_on_gpu{false};            ///< the last paint's canvas had a GPU context.
    bool has_pixels_in_memory{false}; ///< the last paint's canvas gave its pixels to be written by hand.
    bool is_raster_as_before{false};  ///< and they were the raster's: B G R A, rows packed, as SetDIBitsToDevice takes.
};
} // namespace

TEST(ChildWindowDrawing, AWindowThatIsNotAskedDrawsWithTheCpuRasterAsItAlwaysDidAndLoadsNoGl)
{
    // What keeps a product that does not opt in unchanged, held from the outside: this suite links the window and not
    // the GPU's back end (reckless_window_gpu), as every plug-in and every app that does not ask does, so nothing of
    // the GL is in the process, and the canvas the views draw on is the raster it always was.
    EXPECT_EQ(GetModuleHandleW(L"opengl32.dll"), nullptr) << "a window that links no GPU back end loads no GL";
    HWND top = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, 100, 100, 240, 160, nullptr, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
    ASSERT_NE(top, nullptr);
    ShowWindow(top, SW_SHOWNOACTIVATE);
    CanvasWitness witness;
    witness.SetBounds({240, 160});
    auto child = reckless::window::CreateChildWindow(top, witness, 240, 160, 1.0f);
    ASSERT_NE(child, nullptr);
    const reckless::window::DrawingState unasked = child->DrawingNow();
    EXPECT_EQ(unasked.drawing, reckless::window::Drawing::kCpuRaster) << "a window no one has asked draws as it did";
    EXPECT_EQ(unasked.why, reckless::window::DrawingFallback::kNotAsked);
    EXPECT_TRUE(unasked.renderer.empty()) << "and has made no GL context";
    EXPECT_EQ(unasked.contexts_lost, 0);

    const ULONGLONG until = GetTickCount64() + 1500;
    MSG             message{};
    while (witness.paints == 0 && GetTickCount64() < until)
    {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    const bool was_painted = witness.paints > 0;
    if (was_painted)
    {
        EXPECT_FALSE(witness.is_on_gpu) << "the canvas has no GPU context";
        EXPECT_TRUE(witness.has_pixels_in_memory) << "its pixels can be written by hand, as a product's skin does";
        EXPECT_TRUE(witness.is_raster_as_before) << "and they are the raster SetDIBitsToDevice is handed";
    }

    // Asked for the GPU with no back end linked: said, and still nothing of the GL loaded.
    const reckless::window::DrawingState not_linked = child->SetDrawing({reckless::window::Drawing::kGpu, nullptr});
    EXPECT_EQ(not_linked.drawing, reckless::window::Drawing::kCpuRaster);
    EXPECT_TRUE(not_linked.why == reckless::window::DrawingFallback::kNotLinked ||
                not_linked.why == reckless::window::DrawingFallback::kForcedOff)
        << reckless::window::TextOf(not_linked.why);
    EXPECT_EQ(child->SetDrawing({}).why, reckless::window::DrawingFallback::kNotAsked) << "and back to not asked";
    EXPECT_EQ(GetModuleHandleW(L"opengl32.dll"), nullptr) << "asking loads no GL where no back end is linked";
    child.reset();
    DestroyWindow(top);
    if (!was_painted)
    {
        GTEST_SKIP() << "nothing painted at all: a window station that shows nothing, so the canvas is not held";
    }
}

TEST(ChildWindowFramePacing, IsOnThePlatformTimerUntilItIsAskedAndSaysWhichItGotAndWhy)
{
    HWND top = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 240, 160, nullptr, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
    ASSERT_NE(top, nullptr);
    reckless::view::View root;
    root.SetBounds({240, 160});
    auto child = reckless::window::CreateChildWindow(top, root, 240, 160, 1.0f);
    ASSERT_NE(child, nullptr);

    const FramePacingState unasked = child->FramePacingNow();
    EXPECT_EQ(unasked.pacing, FramePacing::kPlatformTimer) << "a window no one has asked is paced as it always was";
    EXPECT_EQ(unasked.why, FramePacingFallback::kNotAsked);
    EXPECT_EQ(unasked.display_hertz, 0.0) << "and has read nothing of its display";

    // A lead of 5 ms, which every display a window can be paced on leaves room for at a divisor of 4.
    const FramePacingState asked = child->SetFramePacing({FramePacing::kDisplayClock, 4, 1, 5000});
    HoldsWhicheverPacingItReached(asked, 4, "Windows, asked for a frame every fourth refresh, 5 ms ahead", 5000, true);
    EXPECT_EQ(child->FramePacingNow().pacing, asked.pacing) << "and says the same when asked again";
    EXPECT_EQ(child->FramePacingNow().lead_microseconds, asked.lead_microseconds) << "with the same lead";

    const FramePacingState back = child->SetFramePacing({});
    EXPECT_EQ(back.pacing, FramePacing::kPlatformTimer) << "a default request puts it back on the platform's timer";
    EXPECT_EQ(back.why, FramePacingFallback::kNotAsked);
    child.reset();
    DestroyWindow(top);
}

TEST(ChildWindowFramePacing, AWindowThatIsNotAskedTakesItsFramesFromItsTimerAndStartsNoThread)
{
    // What keeps a product that does not opt in unchanged, held from the outside: which message each frame arrives on,
    // and how many threads the process has. The window that asks is the control, so a count of none here is one that
    // could have been more than none.
    const auto threads_in_this_process = [] {
        int           count    = 0;
        const HANDLE  snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL more = Thread32First(snapshot, &entry); more != FALSE; more = Thread32Next(snapshot, &entry))
        {
            count += entry.th32OwnerProcessID == GetCurrentProcessId() ? 1 : 0;
        }
        CloseHandle(snapshot);
        return count;
    };
    for (const bool does_ask : {false, true})
    {
        HWND top = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 240, 160, nullptr, nullptr,
                                   GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(top, nullptr);
        reckless::view::View root;
        root.SetBounds({240, 160});
        auto child = reckless::window::CreateChildWindow(top, root, 240, 160, 1.0f);
        ASSERT_NE(child, nullptr);
        const int threads_before = threads_in_this_process();
        EXPECT_EQ(child->FramePacingNow().why, FramePacingFallback::kNotAsked);
        const double mode_hertz = child->DisplayModeHertz();
        EXPECT_TRUE(mode_hertz == 0.0 || reckless::window::IsBelievableRefreshRate(mode_hertz)) << mode_hertz;
        EXPECT_EQ(child->FramePacingNow().why, FramePacingFallback::kNotAsked) << "reading the rate asks for nothing";
        if (does_ask)
        {
            child->SetFramePacing({FramePacing::kDisplayClock, 1, 1});
        }
        const bool is_on_the_clock = child->FramePacingNow().pacing == FramePacing::kDisplayClock;
        int        frames          = 0;
        child->SetFrameCallback([&] { ++frames; });
        const int       threads_with_frames = threads_in_this_process();
        int             timers              = 0;
        int             posted              = 0;
        MSG             message{};
        const ULONGLONG until = GetTickCount64() + 3000;
        while (frames < 20 && GetTickCount64() < until)
        {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            {
                timers += message.message == WM_TIMER ? 1 : 0;
                posted += message.message >= WM_APP && message.message < 0xC000 ? 1 : 0;
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        std::printf("[ frame pacing ] Windows, %s: %d frames, %d WM_TIMER, %d of the window's own messages, %d threads "
                    "then %d; the mode %.2f Hz\n",
                    does_ask ? "asked for the display's clock" : "asked for nothing", frames, timers, posted,
                    threads_before, threads_with_frames, mode_hertz);
        std::fflush(stdout);
        EXPECT_GE(frames, 20) << "the callback runs either way";
        if (!is_on_the_clock)
        {
            EXPECT_GE(timers, frames) << "every frame is a WM_TIMER";
            EXPECT_EQ(posted, 0) << "and nothing is posted to the window for one";
        }
        else
        {
            EXPECT_EQ(timers, 0) << "the control: on the clock no frame is a WM_TIMER";
            EXPECT_GE(posted, frames) << "and each is posted to the window";
            EXPECT_EQ(threads_with_frames, threads_before + 1) << "the control: the clock's thread, seen";
        }
        if (!does_ask)
        {
            EXPECT_EQ(threads_with_frames, threads_before) << "no thread of a clock";
        }
        child->SetFrameCallback(nullptr);
        child.reset();
        DestroyWindow(top);
    }
}

TEST(ChildWindowFramePacing, AFrameAHostThrowsAwayIsAskedForAgainAndABusyThreadIsHandedNoBurst)
{
    // A frame is a posted message and one frame is in flight at a time, so a host's pump that took one and did not
    // dispatch it would otherwise leave the window with no frames for good, still saying it is on the clock.
    HWND top = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 240, 160, nullptr, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
    ASSERT_NE(top, nullptr);
    reckless::view::View root;
    root.SetBounds({240, 160});
    auto child = reckless::window::CreateChildWindow(top, root, 240, 160, 1.0f);
    ASSERT_NE(child, nullptr);
    const bool is_on_the_clock =
        child->SetFramePacing({FramePacing::kDisplayClock, 1, 1}).pacing == FramePacing::kDisplayClock;
    int frames = 0;
    child->SetFrameCallback([&] { ++frames; });
    MSG        message{};
    const auto pump_for = [&message](ULONGLONG milliseconds) {
        const ULONGLONG until = GetTickCount64() + milliseconds;
        while (GetTickCount64() < until)
        {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
            while (GetTickCount64() < until && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
    };
    int thrown_away = 0;
    int after_lost  = 0;
    int after_block = 0;
    if (is_on_the_clock)
    {
        pump_for(200);
        const ULONGLONG wait_until = GetTickCount64() + 500;
        while (thrown_away == 0 && GetTickCount64() < wait_until)
        {
            thrown_away += PeekMessageW(&message, nullptr, WM_APP, 0xBFFF, PM_REMOVE) != FALSE ? 1 : 0;
        }
        const int frames_then = frames;
        pump_for(2500);
        after_lost = frames - frames_then;
        // Busy for long enough that the clock has asked several times over, then a moment to take what it asked.
        Sleep(3500);
        const int frames_before = frames;
        pump_for(5);
        after_block = frames - frames_before;
    }
    std::printf(
        "[ frame pacing ] Windows, a posted frame thrown away %d time(s): %d frames in the 2.5 s after; %d in the "
        "5 ms after a 3.5 s block\n",
        thrown_away, after_lost, after_block);
    std::fflush(stdout);
    child->SetFrameCallback(nullptr);
    child.reset();
    DestroyWindow(top);
    if (!is_on_the_clock)
    {
        GTEST_SKIP() << "no display clock on this machine, so no frame to lose";
    }
    if (thrown_away == 0)
    {
        GTEST_SKIP() << "no frame came to throw away: a window station that shows nothing";
    }
    EXPECT_GT(after_lost, 0) << "the window has frames again";
    // At most what was in flight as it went busy, the last asked for, and the one next due: every asking run would be
    // those and the three the clock asked for in between.
    EXPECT_LE(after_block, 3) << "and a thread back from being busy has the last it was asked for, not a burst";
}

TEST(ChildWindowFramePacing, RunsTheFrameCallbackOnTheWindowsOwnThreadWhicheverItIsPacedBy)
{
    // Both ways round, and the unasked window first: a window no product has asked to pace runs its frame callback
    // from WM_TIMER on the timer it always had, which is what keeps a product that does not opt in unchanged.
    for (const bool does_ask : {false, true})
    {
        HWND top = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 240, 160, nullptr, nullptr,
                                   GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(top, nullptr);
        reckless::view::View root;
        root.SetBounds({240, 160});
        auto child = reckless::window::CreateChildWindow(top, root, 240, 160, 1.0f);
        ASSERT_NE(child, nullptr);
        if (does_ask)
        {
            HoldsWhicheverPacingItReached(child->SetFramePacing({FramePacing::kDisplayClock, 4, 1, 2000}), 4,
                                          "Windows, running frames 2 ms ahead", 2000, true);
        }
        else
        {
            ASSERT_EQ(child->FramePacingNow().why, FramePacingFallback::kNotAsked);
        }

        const DWORD        ours   = GetCurrentThreadId();
        int                frames = 0;
        std::vector<DWORD> threads;
        child->SetFrameCallback([&] {
            ++frames;
            if (threads.size() < 4u)
            {
                threads.push_back(GetCurrentThreadId());
            }
        });
        // A generous window, and the messages pumped as the window's own loop would: the frames come from WM_TIMER on
        // the platform's timer and from a message the clock's thread posts on the display's clock, and either way
        // they run from this thread's queue.
        const ULONGLONG until = GetTickCount64() + 3000;
        MSG             message{};
        while (frames < 20 && GetTickCount64() < until)
        {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        std::printf("[ frame pacing ] Windows: %d frames in at most three seconds, %s\n", frames,
                    does_ask ? "having asked for the display's clock" : "having asked for nothing");
        std::fflush(stdout);
        EXPECT_GE(frames, 20) << "the callback runs, whether or not anything was asked";
        for (DWORD thread : threads)
        {
            EXPECT_EQ(thread, ours) << "the callback runs on the window's own thread, never the clock's";
        }
        child->SetFrameCallback(nullptr);
        child.reset();
        DestroyWindow(top);
    }
}

namespace
{
/** A panel whose paint costs what it is told to, and counts them. */
class SlowPanel final : public reckless::view::View
{
  public:
    void Paint(reckless::gfx::Canvas &) override
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(paint_microseconds);
        while (std::chrono::steady_clock::now() < until)
        {
        }
        ++paints;
        if (on_painted)
        {
            on_painted();
        }
    }

    int                   paints{0};             ///< how many times it has been painted.
    int                   paint_microseconds{0}; ///< what a paint costs.
    std::function<void()> on_painted;            ///< told of each paint; may be empty.
};

int host_like_timers = 0; ///< the WM_TIMERs the host-like window has taken.
int host_like_paints = 0; ///< the WM_PAINTs the host-like window has taken.

/** A host's own window beside the panels, on their thread: a timer that invalidates it and a paint of its own.
    @param window   the window
    @param message  the message
    @param wparam   the message's first parameter
    @param lparam   the message's second parameter
    @return         the message's result */
LRESULT CALLBACK HostLikeWindowProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    switch (message)
    {
    case WM_ERASEBKGND:
        return 1;
    case WM_TIMER:
        ++host_like_timers;
        InvalidateRect(window, nullptr, FALSE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        BeginPaint(window, &paint);
        ++host_like_paints;
        EndPaint(window, &paint);
        return 0;
    }
    default:
        return DefWindowProcW(window, message, wparam, lparam);
    }
}
} // namespace

TEST(ChildWindowFramePacing, AThreadWithMorePanelsThanARefreshHasRoomForStarvesNoneOfThemNorItsHost)
{
    // More paint than the thread can do: six panels at 6 ms a paint against frames a sixtieth of a second apart. A
    // posted frame outranks every paint and every timer, so frames that simply ran would keep the windows nearest the
    // top of the z-order invalid, and the rest of the panels and the host's own window would get nothing at all.
    WNDCLASSW host_class{};
    host_class.lpfnWndProc   = HostLikeWindowProcedure;
    host_class.hInstance     = GetModuleHandleW(nullptr);
    host_class.lpszClassName = L"RecklessPacingTestHostLike";
    RegisterClassW(&host_class);
    host_like_timers = 0;
    host_like_paints = 0;
    HWND host        = CreateWindowExW(WS_EX_NOACTIVATE, host_class.lpszClassName, L"", WS_POPUP, 0, 0, 80, 80, nullptr,
                                       nullptr, host_class.hInstance, nullptr);
    ASSERT_NE(host, nullptr);
    ShowWindow(host, SW_SHOWNOACTIVATE);
    SetTimer(host, 1, 20, nullptr);

    constexpr int                             kPanels = 6;
    std::vector<HWND>                         tops;
    std::vector<std::unique_ptr<SlowPanel>>   panels;
    std::vector<std::unique_ptr<ChildWindow>> children;
    bool                                      is_every_panel_on_the_clock = true;
    for (int i = 0; i < kPanels; ++i)
    {
        HWND top = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, 100 + i * 10, 100 + i * 10, 240, 160,
                                   nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(top, nullptr);
        ShowWindow(top, SW_SHOWNOACTIVATE);
        tops.push_back(top);
        panels.push_back(std::make_unique<SlowPanel>());
        SlowPanel &panel = *panels.back();
        panel.SetBounds({240, 160});
        panel.paint_microseconds = 6000;
        children.push_back(reckless::window::CreateChildWindow(top, panel, 240, 160, 1.0f));
        ASSERT_NE(children.back(), nullptr);
        // Whatever the display, a frame near a sixtieth of a second: asked once for its rate, again for the divisor.
        const FramePacingState first = children.back()->SetFramePacing({FramePacing::kDisplayClock, 1, 1});
        const int              divisor =
            first.display_hertz > 0.0 ? std::max(1, static_cast<int>(std::lround(first.display_hertz / 60.0))) : 1;
        const FramePacingState state = children.back()->SetFramePacing({FramePacing::kDisplayClock, divisor, 1});
        is_every_panel_on_the_clock  = is_every_panel_on_the_clock && state.pacing == FramePacing::kDisplayClock;
        children.back()->SetFrameCallback([&panel] { panel.Repaint(); });
    }
    if (is_every_panel_on_the_clock)
    {
        const ULONGLONG until = GetTickCount64() + 2000;
        MSG             message{};
        while (GetTickCount64() < until)
        {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
            while (GetTickCount64() < until && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
    }
    int fewest = panels.front()->paints;
    int most   = panels.front()->paints;
    std::printf("[ frame pacing ] Windows, %d panels on one thread, 6 ms a paint, two seconds:", kPanels);
    for (const auto &panel : panels)
    {
        std::printf(" %d", panel->paints);
        fewest = std::min(fewest, panel->paints);
        most   = std::max(most, panel->paints);
    }
    std::printf("; the host-like window %d timers, %d paints\n", host_like_timers, host_like_paints);
    std::fflush(stdout);
    for (auto &child : children)
    {
        child->SetFrameCallback(nullptr);
    }
    children.clear();
    for (HWND top : tops)
    {
        DestroyWindow(top);
    }
    KillTimer(host, 1);
    DestroyWindow(host);
    UnregisterClassW(host_class.lpszClassName, host_class.hInstance);
    if (!is_every_panel_on_the_clock)
    {
        GTEST_SKIP() << "no display clock on this machine, so no frame to outrank anything";
    }
    if (most == 0)
    {
        GTEST_SKIP() << "nothing painted at all: a window station that shows nothing";
    }
    EXPECT_GE(fewest, 5) << "every panel goes on being painted";
    EXPECT_GE(fewest * 2, most) << "every panel has its turn, wherever it is in the z-order";
    EXPECT_GE(host_like_timers, 5) << "and the host's timer still runs";
    EXPECT_GE(host_like_paints, 5) << "and so does its paint";
}

TEST(ChildWindowFramePacing, PanelsThatFitARefreshPaintInOneOrderEveryRefresh)
{
    // The frames of one refresh read the queue before any of them invalidates a window, so they all run and the windows
    // paint in the one order the queue paints them in. Had each frame run as it asked, the first to wake would run and
    // paint alone, the others standing back for its paint, and a window's picture would land first in one refresh and
    // last in the next, whichever of the clocks' threads woke first.
    constexpr int                             kPanels = 4;
    std::vector<HWND>                         tops;
    std::vector<std::unique_ptr<SlowPanel>>   panels;
    std::vector<std::unique_ptr<ChildWindow>> children;
    std::vector<int>                          painted;
    bool                                      is_every_panel_on_the_clock = true;
    for (int i = 0; i < kPanels; ++i)
    {
        HWND top = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP, 100 + i * 10, 100 + i * 10, 240, 160,
                                   nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(top, nullptr);
        ShowWindow(top, SW_SHOWNOACTIVATE);
        tops.push_back(top);
        panels.push_back(std::make_unique<SlowPanel>());
        SlowPanel &panel = *panels.back();
        panel.SetBounds({240, 160});
        panel.paint_microseconds = 1000;
        panel.on_painted         = [&painted, i] { painted.push_back(i); };
        children.push_back(reckless::window::CreateChildWindow(top, panel, 240, 160, 1.0f));
        ASSERT_NE(children.back(), nullptr);
        const FramePacingState first = children.back()->SetFramePacing({FramePacing::kDisplayClock, 1, 1});
        const int              divisor =
            first.display_hertz > 0.0 ? std::max(1, static_cast<int>(std::lround(first.display_hertz / 60.0))) : 1;
        const FramePacingState state = children.back()->SetFramePacing({FramePacing::kDisplayClock, divisor, 1});
        is_every_panel_on_the_clock  = is_every_panel_on_the_clock && state.pacing == FramePacing::kDisplayClock;
        children.back()->SetFrameCallback([&panel] { panel.Repaint(); });
    }
    if (is_every_panel_on_the_clock)
    {
        const ULONGLONG until = GetTickCount64() + 2000;
        MSG             message{};
        while (GetTickCount64() < until)
        {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 50, QS_ALLINPUT);
            while (GetTickCount64() < until && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
    }
    // One order a refresh, whichever it is: each paint a whole round after the same panel's.
    int compared = 0;
    int the_same = 0;
    for (std::size_t i = 0; i + kPanels < painted.size(); ++i)
    {
        ++compared;
        the_same += painted[i] == painted[i + kPanels] ? 1 : 0;
    }
    std::printf("[ frame pacing ] Windows, %d panels on one thread with room: %d of %d paints a round after the same "
                "panel's\n",
                kPanels, the_same, compared);
    std::fflush(stdout);
    for (auto &child : children)
    {
        child->SetFrameCallback(nullptr);
    }
    children.clear();
    for (HWND top : tops)
    {
        DestroyWindow(top);
    }
    if (!is_every_panel_on_the_clock)
    {
        GTEST_SKIP() << "no display clock on this machine, so no frames to order";
    }
    if (compared == 0)
    {
        GTEST_SKIP() << "nothing painted at all: a window station that shows nothing";
    }
    EXPECT_GE(the_same * 10, compared * 7) << "the panels paint in one order, so a window's picture holds its place";
}

namespace
{
/** A thread of this process: its id, where it starts (the module and the offset in it) and its description. */
std::string DescribeThread(DWORD id)
{
    std::string text   = "tid " + std::to_string(id) + " ";
    HANDLE      thread = OpenThread(THREAD_QUERY_INFORMATION | THREAD_QUERY_LIMITED_INFORMATION, FALSE, id);
    if (thread == nullptr)
    {
        return text + "(cannot open)";
    }
    using QueryFunction = LONG(NTAPI *)(HANDLE, int, PVOID, ULONG, PULONG);
    const auto query    = reinterpret_cast<QueryFunction>(
        reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread")));
    PVOID start = nullptr;
    if (query != nullptr && query(thread, 9, &start, sizeof(start), nullptr) == 0)
    {
        HMODULE module = nullptr;
        char    name[MAX_PATH]{};
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               static_cast<LPCWSTR>(start), &module) != FALSE)
        {
            GetModuleFileNameA(module, name, MAX_PATH);
            const char *slash = std::strrchr(name, '\\');
            char        offset[32];
            std::snprintf(offset, sizeof(offset), "+0x%llx",
                          static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(start) -
                                                          reinterpret_cast<std::uintptr_t>(module)));
            text += std::string(slash != nullptr ? slash + 1 : name) + offset;
        }
        else
        {
            text += "(start in no module)";
        }
    }
    PWSTR description = nullptr;
    if (SUCCEEDED(GetThreadDescription(thread, &description)) && description != nullptr)
    {
        char narrow[128]{};
        WideCharToMultiByte(CP_UTF8, 0, description, -1, narrow, sizeof(narrow) - 1, nullptr, nullptr);
        text += std::string(" desc='") + narrow + "'";
        LocalFree(description);
    }
    CloseHandle(thread);
    return text;
}

std::vector<DWORD> ThreadIdsOfThisProcess()
{
    std::vector<DWORD> ids;
    const HANDLE       snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32      entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = Thread32First(snapshot, &entry); more != FALSE; more = Thread32Next(snapshot, &entry))
    {
        if (entry.th32OwnerProcessID == GetCurrentProcessId())
        {
            ids.push_back(entry.th32ThreadID);
        }
    }
    CloseHandle(snapshot);
    return ids;
}
} // namespace

TEST(ChildWindowFramePacing, DiagnosticWhichThreadsAppearWhileAWindowThatAsksForNothingRuns)
{
    std::printf("[ diag ] threads at start:\n");
    for (const DWORD id : ThreadIdsOfThisProcess())
    {
        std::printf("[ diag ]   %s\n", DescribeThread(id).c_str());
    }
    std::vector<DWORD> seen     = ThreadIdsOfThisProcess();
    int                appeared = 0;
    const auto         look     = [&](int round, const char *step) {
        for (const DWORD id : ThreadIdsOfThisProcess())
        {
            if (std::find(seen.begin(), seen.end(), id) == seen.end())
            {
                seen.push_back(id);
                ++appeared;
                std::printf("[ diag ] round %d, after %s, a thread appeared: %s\n", round, step,
                            DescribeThread(id).c_str());
            }
        }
    };
    const ULONGLONG budget_end = GetTickCount64() + 8000;
    int             round      = 0;
    for (; GetTickCount64() < budget_end; ++round)
    {
        HWND top = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 240, 160, nullptr, nullptr,
                                   GetModuleHandleW(nullptr), nullptr);
        ASSERT_NE(top, nullptr);
        look(round, "creating the top window");
        reckless::view::View root;
        root.SetBounds({240, 160});
        auto child = reckless::window::CreateChildWindow(top, root, 240, 160, 1.0f);
        ASSERT_NE(child, nullptr);
        look(round, "CreateChildWindow");
        static_cast<void>(child->FramePacingNow());
        look(round, "FramePacingNow");
        static_cast<void>(child->DisplayModeHertz());
        look(round, "DisplayModeHertz");
        int frames = 0;
        child->SetFrameCallback([&] { ++frames; });
        look(round, "SetFrameCallback");
        MSG             message{};
        const ULONGLONG until = GetTickCount64() + 10;
        while (GetTickCount64() < until)
        {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 2, QS_ALLINPUT);
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            look(round, "a pump");
        }
        child.reset();
        look(round, "destroying the child");
        DestroyWindow(top);
        look(round, "destroying the top window");
    }
    std::printf("[ diag ] %d threads appeared over %d rounds\n", appeared, round);
    std::fflush(stdout);
    ADD_FAILURE() << "diagnostic only: fails so that ctest prints the output";
}
#endif

#if !defined(_WIN32) && !defined(__APPLE__)
namespace
{
/** Whether this build can use Present at all: the headers window/linux/DisplayClockLinux.h needs were there to build
    against. Where they were not (a machine without libxpresent-dev) that file compiles the fallback alone, and a window
    has no display clock whatever the server offers; the same test the window's own build makes, so the two agree.
    @return  true where the build can ask Present for blanks */
constexpr bool CanThisBuildUsePresent()
{
#if __has_include(<X11/extensions/Xpresent.h>) && __has_include(<X11/extensions/Xrandr.h>)
    return true;
#else
    return false;
#endif
}

/** Whether the X server the suite runs on has the Present extension, asked on a connection of the suite's own.
    @return  true where it has */
bool DoesTheServerHavePresent()
{
    Display *display = XOpenDisplay(nullptr);
    if (display == nullptr)
    {
        return false;
    }
    int        opcode      = 0;
    int        event_base  = 0;
    int        error_base  = 0;
    const bool has_present = XQueryExtension(display, "Present", &opcode, &event_base, &error_base) == True;
    XCloseDisplay(display);
    return has_present;
}
} // namespace

TEST(ChildWindowFramePacing, IsOnTheDisplaysClockExactlyWhereTheServerHasPresentAndTheMonitorsModeNamesARate)
{
    // The two branches, told apart from the outside rather than by the window's own word: the suite asks the server
    // whether it has Present, and the window what rate its monitor's mode names. On a desktop both are there and the
    // window paces on its monitor's blanks; under Xvfb, CI's server, Present answers from a timer of its own and the
    // mode names no timing, so the window stays on the loop's timer and says the rate is unknown.
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promised a window and there is none";
        }
        GTEST_SKIP() << "no display to make a window on";
    }
    reckless::view::View root;
    root.SetBounds({240, 160});
    auto        loop  = std::make_unique<TurnedLoop>();
    TurnedLoop &turns = *loop;
    auto        child = reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::move(loop));
    ASSERT_NE(child, nullptr);
    EXPECT_EQ(child->FramePacingNow().why, FramePacingFallback::kNotAsked) << "until someone asks";
    const std::size_t watched    = turns.watches();
    const double      mode_hertz = child->DisplayModeHertz();
    EXPECT_TRUE(mode_hertz == 0.0 || reckless::window::IsBelievableRefreshRate(mode_hertz)) << mode_hertz;
    EXPECT_EQ(child->FramePacingNow().why, FramePacingFallback::kNotAsked) << "reading the rate asks for nothing";
    EXPECT_EQ(turns.watches(), watched) << "and watches nothing more";

    const FramePacingState asked = child->SetFramePacing({FramePacing::kDisplayClock, 4, 1, 5000});
    HoldsWhicheverPacingItReached(asked, 4, "Linux, asked for a frame every fourth refresh, 5 ms ahead", 5000, true);
    // A server's Present is of use only to a build that can speak it: one compiled without the Present headers has no
    // display clock to offer whatever the server has, and says so.
    const bool has_present = CanThisBuildUsePresent() && DoesTheServerHavePresent();
    const bool has_rate    = reckless::window::IsBelievableRefreshRate(mode_hertz);
    EXPECT_EQ(asked.pacing == FramePacing::kDisplayClock, has_present && has_rate)
        << "Present " << has_present << ", the mode " << mode_hertz << " Hz: " << reckless::window::TextOf(asked.why);
    if (asked.pacing == FramePacing::kDisplayClock)
    {
        EXPECT_DOUBLE_EQ(asked.display_hertz, mode_hertz) << "the rate divided is the mode's";
        EXPECT_EQ(turns.watches(), watched + 1) << "and the clock's timer is watched on the window's loop";
    }
    else if (!has_present)
    {
        EXPECT_EQ(asked.why, FramePacingFallback::kNoDisplayClock)
            << "no Present to use, in the build or on the server, so no clock";
    }
    else
    {
        EXPECT_EQ(asked.why, FramePacingFallback::kRefreshRateUnknown) << "a mode that names no timing has no rate";
    }
    EXPECT_EQ(child->FramePacingNow().pacing, asked.pacing) << "and it says the same again";
    EXPECT_EQ(child->FramePacingNow().why, asked.why);

    const FramePacingState back = child->SetFramePacing({});
    EXPECT_EQ(back.why, FramePacingFallback::kNotAsked) << "a default request is a window asking for nothing";
    EXPECT_EQ(child->FramePacingNow().why, FramePacingFallback::kNotAsked);
    child.reset(); // before the window it sits in
}

namespace
{
/** How many X errors the process heard, and of them the Present extension's, while CountedXErrors held the handler. */
int g_x_errors       = 0;
int g_present_errors = 0; ///< The errors whose request was the Present extension's.
int g_present_opcode = 0; ///< The Present extension's major opcode on this server; 0 where it has none.

/** An X error counted rather than ending the process, as Xlib's own handler would.
    @param display  the connection it came on
    @param error    the error
    @return         0, as Xlib ignores */
int CountXError(Display *display, XErrorEvent *error)
{
    (void)display;
    ++g_x_errors;
    if (g_present_opcode != 0 && error->request_code == g_present_opcode)
    {
        ++g_present_errors;
    }
    return 0;
}

/** The process's X error handler counting, for as long as it lives: the handler is the process's, so it hears the
    errors of every connection, the child window's own included, and the suite runs on one thread. */
class CountedXErrors
{
  public:
    CountedXErrors()
    {
        g_x_errors       = 0;
        g_present_errors = 0;
        Display *display = XOpenDisplay(nullptr);
        if (display != nullptr)
        {
            int event_base = 0;
            int error_base = 0;
            if (XQueryExtension(display, "Present", &g_present_opcode, &event_base, &error_base) != True)
            {
                g_present_opcode = 0;
            }
            XCloseDisplay(display);
        }
        previous_ = XSetErrorHandler(CountXError);
    }

    ~CountedXErrors()
    {
        XSetErrorHandler(previous_);
    }

    CountedXErrors(const CountedXErrors &)            = delete;
    CountedXErrors &operator=(const CountedXErrors &) = delete;

  private:
    XErrorHandler previous_{nullptr}; ///< The handler before, put back.
};
} // namespace

TEST(ChildWindowFramePacing, AWindowClosedOnTheDisplaysClockAsksNothingOfTheWindowItWas)
{
    // The clock's Present selection is on the window, and the clock is the window's connection's, which outlives the
    // window by a step: the window is destroyed first, and a clock still running then freed its selection on a window
    // that was gone - a BadWindow on Present's SelectInput at every close of a window paced on the display. The window
    // stops the clock on itself before it is destroyed. Under Xvfb, whose mode names no rate, the clock never runs, so
    // the case is a desktop's; this says so rather than pass on nothing.
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promised a window and there is none";
        }
        GTEST_SKIP() << "no display to make a window on";
    }
    const CountedXErrors errors;
    reckless::view::View root;
    root.SetBounds({240, 160});
    auto child =
        reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::make_unique<TurnedLoop>());
    ASSERT_NE(child, nullptr);
    const bool is_on_the_clock =
        child->SetFramePacing({FramePacing::kDisplayClock, 1, 1}).pacing == FramePacing::kDisplayClock;
    child.reset(); // the window, its connection and the clock, on the clock where it runs
    EXPECT_EQ(g_present_errors, 0) << "nothing asked of Present about a window that is gone";
    EXPECT_EQ(g_x_errors, 0) << "and no other error either";
    if (!is_on_the_clock)
    {
        GTEST_SKIP() << "the display's clock does not run here (Xvfb's mode names no rate), so a desktop proves this";
    }
}

TEST(ChildWindowFramePacing, TakesItsFramesFromWhicheverItIsPacedOnAndNeverFromBoth)
{
    // On the display's clock the frames come from the clock's timer, which the loop watches, and the loop's own timer
    // runs everything else but no frame; on the loop's timer, the other way round. Turning each alone shows which, and
    // that the window is never paced by both - which would be two frames a refresh, or frames on two phases.
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promised a window and there is none";
        }
        GTEST_SKIP() << "no display to make a window on";
    }
    top.Show(true); // a window nobody can see is given no frames (docs/window/hidden-windows.md)
    reckless::view::View root;
    root.SetBounds({240, 160});
    auto        loop  = std::make_unique<TurnedLoop>();
    TurnedLoop &turns = *loop;
    auto        child = reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::move(loop));
    ASSERT_NE(child, nullptr);
    std::vector<std::chrono::steady_clock::time_point> frames;
    child->SetFrameCallback([&] { frames.push_back(std::chrono::steady_clock::now()); });
    const FramePacingState state       = child->SetFramePacing({FramePacing::kDisplayClock, 1, 1});
    const bool             is_on_clock = state.pacing == FramePacing::kDisplayClock;

    for (int turn = 0; turn < 30; ++turn)
    {
        turns.TurnTimer();
    }
    EXPECT_EQ(frames.size(), is_on_clock ? 0u : 30u) << "the loop's timer runs a frame only off the display's clock";

    frames.clear();
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (std::chrono::steady_clock::now() < until)
    {
        turns.WaitOnWatches(5);
    }
    if (is_on_clock)
    {
        // Liveness, not a rate: half a second of a monitor of at least twenty hertz is ten frames.
        EXPECT_GE(frames.size(), 10u) << "the display's clock wakes the frames by itself";
        double sum     = 0.0;
        double squares = 0.0;
        for (std::size_t i = 1; i < frames.size(); ++i)
        {
            const double gap = std::chrono::duration<double, std::milli>(frames[i] - frames[i - 1]).count();
            sum += gap;
            squares += gap * gap;
        }
        const double count = static_cast<double>(frames.size() > 1 ? frames.size() - 1 : 1);
        const double mean  = sum / count;
        std::printf(
            "[ frame pacing ] Linux, on the display's clock at %.4f Hz: %zu frames, %.3f ms apart, sd %.3f ms\n",
            state.display_hertz, frames.size(), mean, std::sqrt(std::max(0.0, squares / count - mean * mean)));
    }
    else
    {
        EXPECT_TRUE(frames.empty()) << "off the display's clock, nothing the loop watches runs a frame";
    }

    child->SetFramePacing({});
    frames.clear();
    turns.WaitOnWatches(50);
    turns.WaitOnWatches(50);
    EXPECT_TRUE(frames.empty()) << "back on the loop's timer, the clock wakes nothing";
    for (int turn = 0; turn < 5; ++turn)
    {
        turns.TurnTimer();
    }
    EXPECT_EQ(frames.size(), 5u) << "and the timer runs every frame";
    child.reset(); // before the window it sits in
}
#endif

#if defined(__linux__)
#include "GpuDrawing.h"
#include "LoadedLibrariesLinux.h"

TEST(ChildWindowDrawing, AWindowThatIsNotAskedLoadsNoEglOrGlAndAnswersNotLinked)
{
    // What keeps a product that does not opt in unchanged, held from the outside: this suite links the window and not
    // the GPU's back end (reckless_window_gpu), as every plug-in and every app that does not ask does, so nothing of
    // EGL or GL is linked or loaded - read from the dynamic linker's own list, which holds every library the program
    // was linked against. The GPU's suite reads its own the same way and finds libEGL, the control that this read can
    // see it.
    const std::string loaded = reckless::test::LoadedLibrariesOfThisProcess();
    ASSERT_FALSE(loaded.empty());
    for (const char *library : {"libEGL.so", "libGL.so", "libGLX.so", "libOpenGL.so", "libGLdispatch.so"})
    {
        EXPECT_FALSE(reckless::test::NamesLibrary(loaded, library)) << library << " is loaded:\n" << loaded;
    }
    reckless::test::TestHostWindow top(240, 160);
    if (!top.Valid())
    {
        if (reckless::test::WindowRequired())
        {
            FAIL() << "the run promised a window and there is none";
        }
        GTEST_SKIP() << "no display to make a window on";
    }
    reckless::view::View root;
    root.SetBounds({240, 160});
    auto child =
        reckless::window::CreateChildWindow(top.Parent(), root, 240, 160, 1.0f, std::make_unique<TurnedLoop>());
    ASSERT_NE(child, nullptr);
    const reckless::window::DrawingState unasked = child->DrawingNow();
    EXPECT_EQ(unasked.drawing, reckless::window::Drawing::kCpuRaster) << "a window no one has asked draws as it did";
    EXPECT_EQ(unasked.why, reckless::window::DrawingFallback::kNotAsked);
    EXPECT_TRUE(unasked.renderer.empty());
    // Asked for the GPU with no back end linked: said, and still nothing of EGL loaded.
    const reckless::window::DrawingState not_linked = child->SetDrawing({reckless::window::Drawing::kGpu, nullptr});
    EXPECT_EQ(not_linked.drawing, reckless::window::Drawing::kCpuRaster);
    EXPECT_TRUE(not_linked.why == reckless::window::DrawingFallback::kNotLinked ||
                not_linked.why == reckless::window::DrawingFallback::kForcedOff)
        << reckless::window::TextOf(not_linked.why);
    EXPECT_EQ(child->SetDrawing({}).why, reckless::window::DrawingFallback::kNotAsked) << "and back to not asked";
    EXPECT_FALSE(reckless::test::NamesLibrary(reckless::test::LoadedLibrariesOfThisProcess(), "libEGL.so"))
        << "asking loads no EGL where no back end is linked";
    child.reset(); // before the window it sits in
}
#endif
