// The child window on Linux: an X11 window inside the host's, drawing a view tree through Skia into a raster the size
// of the window and putting what changed into a pixmap off screen, which reaches the window in one copy a frame
// (FramePixmap.h), on the host's event loop - the display connection's
// descriptor watched for events and a timer for the frame callback, the repaint and the calls deferred to it - since a
// plug-in runs no loop of its own in the host's process. The child window has a connection of its own to the display,
// which its popups share, so every event on it is one of theirs, sent to the window it names. A popup is the same
// surface in an override-redirect window over everything, under a pointer grab that shows every press outside the
// connection's windows to the popups. The file dialog is the desktop's zenity, or kdialog, read without blocking;
// files dragged from the desktop arrive by XDND.
// Where a product has asked for the GPU (ChildWindow::SetDrawing) and linked its back end, the child window's tree is
// drawn into a surface on the GPU instead and presented with an EGL swap (GpuPresenterLinux.h), and nothing of the GPU
// is touched until then; the popups stay on the CPU raster.
// Where a product has asked for the display's clock (ChildWindow::SetFramePacing), the frame callback runs on the
// blanks of the window's monitor as the X server's Present extension reports them, woken on a timerfd the same loop
// watches (DisplayClockLinux.h); the loop's timer goes on running everything else.
// A window paints at most once a frame of whichever it is paced on, however many batches of events arrive in the frame:
// what changes after its paint is held for the next frame's (docs/window/redraw.md, "One paint a frame").
// Screen points are the root window's, opaque to the views.
#include <fcntl.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "include/core/SkCanvas.h"
#include "include/core/SkPixmap.h"
#include "include/core/SkSurface.h"

#include "DirtyRegion.h"
#include "LocalFileOpening.h"
#include "PixelMove.h"
#include "Redraw.h"
#include "RedrawCheck.h"
#include "RegionPaint.h"
#include "SkiaCanvas.h"
#include "UriList.h"
#include "Window.h"

// Xlib last: it defines macros (None, Bool, Status, Success, Always) that would reach into the headers above.
#include <X11/Xlib.h>
#include <X11/Xresource.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>

// XKBlib.h after Xlib.h, which it needs for Display and the rest: detectable auto-repeat, which a window asks for when
// it is asked for raw keys.
#include "KeySymShortcut.h"
#include <X11/XKBlib.h>

#include "DisplayClockLinux.h"
#include "FramePixmap.h"
#include "GpuPresenterLinux.h"
#include "SharedRaster.h"
#include "X11Clipboard.h"

namespace reckless::window
{
namespace
{
constexpr int   kFrameMilliseconds = 16;    ///< the frame callback's and the repaint's tick, about 60 Hz
constexpr Time  kDoubleClickMs     = 400;   ///< a second press this soon after the first, near it, is a double click
constexpr float kDoubleClickSlop   = 4.0f;  ///< how far a second press may land from the first, in pixels
constexpr float kNotchPixels       = 20.0f; ///< one click of a wheel, in the views' pixels

/** Xlib's visual for the raster's layout: 32 bits a pixel in memory as B, G, R, A, which a TrueColor visual of 24 or
    32 bits reads with these masks on a little-endian machine.
    @param visual  the visual to test; may be null
    @param depth   the window's depth, in bits
    @return        true when the raster can be put on a window of that visual as it lies */
bool TakesBgra(const Visual *visual, int depth) noexcept
{
    return visual != nullptr && visual->c_class == TrueColor && visual->red_mask == 0xff0000 &&
           visual->green_mask == 0x00ff00 && visual->blue_mask == 0x0000ff && (depth == 24 || depth == 32);
}

/** The modifier keys held in an X event's state.
    @param state  the event's `state` mask
    @return       Shift, Control and Alt (Mod1) as the views read them */
view::Modifiers ModifiersOf(unsigned state) noexcept
{
    return {(state & ShiftMask) != 0, (state & ControlMask) != 0, (state & Mod1Mask) != 0, (state & ControlMask) != 0};
}

/** The cursor font's shape for a view's cursor.
    @param cursor  the view's cursor
    @return        an XC_ shape from X11/cursorfont.h; the left pointer for the arrow */
unsigned CursorShapeFor(view::Cursor cursor)
{
    switch (cursor)
    {
    case view::Cursor::kPointingHand:
        return XC_hand2;
    case view::Cursor::kIBeam:
        return XC_xterm;
    case view::Cursor::kGrab:
    case view::Cursor::kGrabbing:
        return XC_fleur;
    case view::Cursor::kUpDown:
        return XC_sb_v_double_arrow;
    case view::Cursor::kLeftRight:
        return XC_sb_h_double_arrow;
    case view::Cursor::kCrosshair:
        return XC_crosshair;
    case view::Cursor::kArrow:
        break;
    }
    return XC_left_ptr;
}

/** The toolkit's name for the key a key symbol stands for: the editing and moving keys, and Key::kNone for every
    other, which names a key the views know only by the character it types. The one table the views' keys (KeyOf) and
    the raw keys (RawKeyOf) are both named from.
    @param symbol  the key symbol
    @return        the key, or Key::kNone where the toolkit has no name for it */
view::Key NamedKeyOfKeySym(KeySym symbol) noexcept
{
    switch (symbol)
    {
    case XK_Escape:
        return view::Key::kEscape;
    case XK_Return:
    case XK_KP_Enter:
        return view::Key::kReturn;
    case XK_Tab:
    case XK_ISO_Left_Tab: // Shift+Tab, which the server names as a key of its own
        return view::Key::kTab;
    case XK_BackSpace:
        return view::Key::kBackspace;
    case XK_Delete:
        return view::Key::kDelete;
    case XK_Left:
        return view::Key::kLeft;
    case XK_Right:
        return view::Key::kRight;
    case XK_Up:
        return view::Key::kUp;
    case XK_Down:
        return view::Key::kDown;
    case XK_Home:
        return view::Key::kHome;
    case XK_End:
        return view::Key::kEnd;
    case XK_Page_Up:
        return view::Key::kPageUp;
    case XK_Page_Down:
        return view::Key::kPageDown;
    default:
        return view::Key::kNone;
    }
}

/** The function key a key symbol stands for, F1 to F12: not part of the table the raw keys are named from
    (NamedKeyOfKeySym), which the products that read raw keys have always seen without them.
    @param symbol  the key symbol
    @return        kF1 to kF12, or Key::kNone for any other symbol */
view::Key FunctionKeyOfKeySym(KeySym symbol) noexcept
{
    if (symbol >= XK_F1 && symbol <= XK_F12)
    {
        return static_cast<view::Key>(static_cast<int>(view::Key::kF1) + static_cast<int>(symbol - XK_F1));
    }
    return view::Key::kNone;
}

/** A key event as the views' key: the editing and moving keys by their key symbols, the rest as the character it
    types (Latin-1, as XLookupString gives it with no input method).
    @param event  the key press, which XLookupString reads
    @return       the key, with its modifiers; kCharacter with no character when the key is neither of those */
view::KeyEvent KeyOf(XKeyEvent &event)
{
    char           text[8]{};
    KeySym         symbol = 0;
    const int      length = XLookupString(&event, text, sizeof(text), &symbol, nullptr);
    view::KeyEvent key;
    key.modifiers = ModifiersOf(event.state);
    key.stroke    = app::ShortcutOfKeySym(XLookupKeysym(&event, 0), event.state);
    if (const view::Key named = NamedKeyOfKeySym(symbol); named != view::Key::kNone)
    {
        key.key = named;
        return key;
    }
    if (const view::Key function = FunctionKeyOfKeySym(symbol); function != view::Key::kNone)
    {
        key.key = function;
        return key;
    }
    // Ctrl with a letter as the letter with the primary modifier, as a Mac's Command-letter reaches the views:
    // XLookupString gives a control byte for it, which no view reads. Not with Alt, as on Windows.
    if (const KeySym base = XLookupKeysym(&event, 0);
        key.modifiers.command && !key.modifiers.alt && base >= XK_a && base <= XK_z)
    {
        key.key       = view::Key::kCharacter;
        key.character = static_cast<char32_t>(U'a' + (base - XK_a));
        return key;
    }
    if (length > 0 && static_cast<unsigned char>(text[0]) >= 32)
    {
        key.key       = view::Key::kCharacter;
        key.character = static_cast<char32_t>(static_cast<unsigned char>(text[0]));
    }
    return key;
}

/** One edge of one key as a raw key event: X's keycode, which names the physical key whatever the layout makes it
    type, and the toolkit's name for the key symbol that keycode stands for by itself (group and shift left out, which
    name the same editing and moving keys either way).
    @param event    the key press or key release
    @param is_down  true for a press, false for a release
    @return         the edge, its repeat flag left for the window to answer */
RawKeyEvent RawKeyOf(XKeyEvent &event, bool is_down)
{
    RawKeyEvent key;
    key.is_down           = is_down;
    key.named_key         = NamedKeyOfKeySym(XLookupKeysym(&event, 0));
    key.platform_key_code = event.keycode;
    key.physical_key_code = event.keycode; // X's keycode is the physical key: it has no second code beside it
    key.modifiers         = ModifiersOf(event.state);
    return key;
}

/** A key edge's window, keycode and time, for the auto-repeat test (IsX11AutoRepeatRelease).
    @param event  the key press or release
    @return       its stamp */
X11KeyStamp StampOf(const XKeyEvent &event) noexcept
{
    return {static_cast<unsigned long>(event.window), event.keycode, event.time};
}

/** Whether `program` is on the PATH.
    @param program  an executable's name, with no directory
    @return         true when a directory on the PATH holds an executable of that name */
bool OnPath(const std::string &program)
{
    const char *path = std::getenv("PATH");
    if (path == nullptr)
    {
        return false;
    }
    std::string all(path);
    std::size_t start = 0;
    while (start <= all.size())
    {
        const std::size_t end = all.find(':', start);
        const std::string dir = all.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!dir.empty() && access((dir + "/" + program).c_str(), X_OK) == 0)
        {
            return true;
        }
        if (end == std::string::npos)
        {
            break;
        }
        start = end + 1;
    }
    return false;
}
} // namespace

class LinuxSurface;
class LinuxPopup;

/** A child window's connection to the display, shared by its popups: the events read and sent to the window they name,
    the presses shown to the open popups, the calls deferred to the next tick, the cursors, and a file dialog in
    flight. The deferred calls and the dialog's answer are the connection's, run on its loop's timer, so neither
    outlives the window: as it goes the loop stops, the calls are dropped and the dialog is killed unanswered. */
class LinuxConnection
{
  public:
    /** A connection on `display` and the host's loop.
        @param display  the display connection, which the connection closes at its destruction
        @param loop     the host's event loop, owned; its callbacks stop when the connection goes */
    LinuxConnection(Display *display, std::unique_ptr<RunLoop> loop) : display_(display), loop_(std::move(loop))
    {
    }

    /** The host's loop released so no callback follows, a file dialog still open stopped and reaped, the clipboard let
        go where this connection held it, then the cursors, colormaps and display connection freed. */
    ~LinuxConnection()
    {
        loop_.reset(); // no callback after this
        clipboard_.reset();
        clock_.reset(); // before the connection its Present selection is on
        if (dialog_pid_ > 0)
        {
            kill(dialog_pid_, SIGTERM);
            waitpid(dialog_pid_, nullptr, 0);
            close(dialog_fd_);
        }
        for (const auto &[shape, cursor] : cursors_)
        {
            XFreeCursor(display_, cursor);
        }
        for (const auto &[visual, colormap] : colormaps_)
        {
            XFreeColormap(display_, colormap);
        }
        XCloseDisplay(display_);
    }

    /** Watches the display's descriptor and starts the frame timer.
        @param tick  run on every frame tick, before the deferred calls; the window's frame callback
        @return      true when the host's loop took both the watch and the timer */
    bool Start(std::function<void()> tick)
    {
        tick_ = std::move(tick);
        return loop_->WatchFd(ConnectionNumber(display_), [this] { Pump(); }) &&
               loop_->StartTimer(kFrameMilliseconds, [this] { Tick(); });
    }

    /** The frame callback paced as `request` asks: on the blanks of `window`'s monitor where it asks for the display's
        clock and the server and the monitor can give one (X11DisplayClock), and on the loop's timer otherwise, with the
        reason. The clock is made the first time it is asked for and its timer watched on the loop from then; a host's
        loop that will not watch it leaves the window on the timer.
        @param request  what the product asks for
        @param window   the window whose monitor is paced on
        @return         what the frame callback is paced on */
    FramePacingState SetFramePacing(const FrameRequest &request, ::Window window)
    {
        is_clock_asked_ = false;
        if (clock_)
        {
            clock_->Stop();
        }
        if (request.pacing == FramePacing::kDisplayClock && !clock_)
        {
            clock_            = std::make_unique<x11::X11DisplayClock>(display_);
            is_clock_watched_ = clock_->timer() >= 0 && loop_->WatchFd(clock_->timer(), [this] { RunDisplayFrame(); });
        }
        if (request.pacing != FramePacing::kDisplayClock || !is_clock_watched_)
        {
            pacing_ = ChosenPacing(request, DisplayClockReading{}); // not asked, or no clock the loop will wake on
            return pacing_;
        }
        is_clock_asked_        = true;
        display_frame_seconds_ = x11::SteadySeconds(); // the clock's first frame is a period away, not overdue
        return clock_->Start(window, request);
    }

    /** The display's clock stopped where it paces `window`, so that Present's selection on it is freed while the
        window is still there: the clock is the connection's and outlives the window by a step, and freed after the
        window's destruction its selection was a BadWindow at every close of a window on the display's clock.
        @param window  the window about to be destroyed */
    void StopClockOn(::Window window)
    {
        if (clock_ && clock_->window() == window)
        {
            clock_->Stop();
        }
    }

    /** What the frame callback is paced on now: the display's clock's state where it was asked for, which says
        where the display under the window has since stopped being one to divide, and otherwise the answer
        SetFramePacing gave.
        @return  the pacing in force */
    FramePacingState FramePacingNow() const
    {
        return is_clock_asked_ ? clock_->state() : pacing_;
    }

    /** The display connection.
        @return  the display, owned by the connection */
    Display *display() const noexcept
    {
        return display_;
    }

    /** A surface's window listed, so the events that name it reach the surface.
        @param window   the surface's X window
        @param surface  the surface, which stays listed until Remove */
    void Add(::Window window, LinuxSurface *surface)
    {
        surfaces_[window] = surface;
    }

    /** A surface's frame pixmap (FramePixmap.h) listed, so that the completion of a put into it, which names the pixmap
        and not the window, reaches the surface: unheard, the surface would wait for it for ever.
        @param pixmap   the pixmap
        @param surface  the surface, which stays listed for it until RemoveFrame */
    void AddFrame(Drawable pixmap, LinuxSurface *surface)
    {
        frames_[pixmap] = surface;
    }

    /** A frame pixmap taken off the list; nothing else of its surface's.
        @param pixmap  the pixmap, as it was given to AddFrame */
    void RemoveFrame(Drawable pixmap)
    {
        frames_.erase(pixmap);
    }

    /** A window taken off the list, and any top-level it was the proxy of.
        @param window  the surface's X window, as it was given to Add */
    void Remove(::Window window)
    {
        const auto it = surfaces_.find(window);
        if (it != surfaces_.end())
        {
            std::erase_if(proxied_, [surface = it->second](const auto &entry) { return entry.second == surface; });
            std::erase_if(parent_watch_, [surface = it->second](const auto &entry) { return entry.second == surface; });
            surfaces_.erase(it);
        }
    }

    /** `surface` told when `parent` - the window it sits in - is mapped, unmapped or covered, which its own events
       never say: a window manager unmaps a minimized top-level window and the child inside it hears nothing. Selected
       on the connection's own, so a host's selection on the same window is left as it is.
        @param parent   the window the surface sits in
        @param surface  the surface, listed already with Add */
    void WatchParent(::Window parent, LinuxSurface *surface)
    {
        parent_watch_[parent] = surface;
        XSelectInput(display_, parent, StructureNotifyMask | VisibilityChangeMask | PropertyChangeMask);
    }

    /** `surface` takes the drops dragged over `top_level`, a window of another's that names it its XDND proxy: the
        messages a drag source addresses to the top-level - sent to the proxy, the top-level named in them - handed to
        it, as the messages addressed to it are.
        @param top_level  the top-level window the drag source addresses
        @param surface    the surface that takes the messages, listed already with Add */
    void ProxyFor(::Window top_level, LinuxSurface *surface)
    {
        proxied_[top_level] = surface;
    }

    /** A popup listed, and the pointer grabbed for it where nothing holds the grab, so a press anywhere reaches the
        popups.
        @param popup   the popup, which stays listed until RemovePopup
        @param window  the popup's X window */
    void AddPopup(LinuxPopup *popup, ::Window window);

    /** A popup taken off the list; the pointer released when no popup is left.
        @param popup  the popup, as it was given to AddPopup */
    void RemovePopup(LinuxPopup *popup);

    /** A call deferred to the next tick, on the loop's thread; dropped if the connection goes first.
        @param call  what to run */
    void CallSoon(std::function<void()> call)
    {
        calls_.push_back(std::move(call));
    }

    /** A call deferred to the first tick at least `milliseconds` from now, on the loop's thread; dropped if the
        connection goes first.
        @param milliseconds  the least time to wait
        @param call          what to run */
    void CallAfter(int milliseconds, std::function<void()> call)
    {
        timed_calls_.push_back(
            {std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds), std::move(call)});
    }

    /** The X cursor for a view's cursor, made the first time it is asked for and freed with the connection.
        @param cursor  the view's cursor
        @return        the cursor, owned by the connection */
    ::Cursor CursorFor(view::Cursor cursor)
    {
        const unsigned shape = CursorShapeFor(cursor);
        auto           it    = cursors_.find(shape);
        if (it == cursors_.end())
        {
            it = cursors_.emplace(shape, XCreateFontCursor(display_, shape)).first;
        }
        return it->second;
    }

    /** The colormap a popup's window of `visual` is made with: one a visual, made the first time a popup asks and
        shared by every popup after - a window's colormap outlives the window, so one made a popup would stand in the
        server until the connection closed, a menu's worth each time one opened.
        @param visual  the visual the popup's window is made with
        @return        the colormap, owned by the connection */
    Colormap ColormapFor(Visual *visual)
    {
        const VisualID id = XVisualIDFromVisual(visual);
        auto           it = colormaps_.find(id);
        if (it == colormaps_.end())
        {
            it =
                colormaps_.emplace(id, XCreateColormap(display_, DefaultRootWindow(display_), visual, AllocNone)).first;
        }
        return it->second;
    }

    /** zenity's or kdialog's answer to `request`, given to `picked` on a later tick; a dialog already open is
        refused (the path empty).
        @param request  the dialog's title, folder, file patterns and whether it saves
        @param picked   run on a later tick with the path chosen, UTF-8; empty when the person cancels, a dialog is
                        already open or the desktop has neither dialog program */
    void ChooseFile(const view::FileRequest &request, std::function<void(const std::string &)> picked);

    /** zenity's or kdialog's answer to `request`, every path of it, given to `picked` on a later tick: the files of a
        multiple open, the folder of a folder dialog, the one path of the rest. None for a cancel; a dialog already
        open is canceled at once.
        @param request  the dialog's title, folder, file patterns, and whether it saves, takes several or a folder
        @param picked   run on a later tick with the paths chosen; empty when canceled */
    void ChooseFiles(const view::FileRequest &request, std::function<void(const std::vector<std::string> &)> picked);

    /** `text` on the CLIPBOARD selection, for a copy: held by the loop where it keeps the clipboard for the windows on
        it (an app's, RunLoop::SetClipboardText), else by an owner on this connection, answering pastes while the
        connection lives (a plug-in's window in a host).
        @param text  the text, UTF-8
        @return      true when the selection was taken */
    bool SetClipboardText(const std::string &text)
    {
        if (loop_->SetClipboardText(text))
        {
            return true;
        }
        if (!clipboard_)
        {
            clipboard_ = std::make_unique<x11::ClipboardOwner>(display_);
        }
        return clipboard_->Take(text);
    }

    /** Every event the connection holds, each to its window, then the repaint of each window that has not painted in
        this frame: a window paints at most once a frame, however many batches of events arrive in it. */
    void Pump();

  private:
    /** A frame begun for the windows' paints: each may paint once more, at the first Pump that finds it something to
        paint - the frame's own, at its end, where the window is changing every frame. */
    void BeginFrame()
    {
        ++frame_;
    }

    /** One frame tick: a frame begun and the window's frame callback, unless the display's clock runs them, then the
        calls deferred to the tick, the dialog's answer and the events. */
    void Tick();

    /** One frame of the display's clock: its timer read, a frame begun, the frame callback and the events with the
        repaints it asked for, and the clock's next frame set (X11DisplayClock::Advance). */
    void RunDisplayFrame();

    /** Reads what the file dialog has written; once it has closed, its path is given to the callback. */
    void PollDialog();

    Display                           *display_;      ///< the display connection, closed at destruction
    std::unique_ptr<RunLoop>           loop_;         ///< the host's loop, reset first so no callback follows
    std::function<void()>              tick_;         ///< the window's frame callback, run on every tick
    std::map<::Window, LinuxSurface *> surfaces_;     ///< every surface by its window, the child window and its popups
    std::map<::Window, LinuxSurface *> proxied_;      ///< top-level windows whose drops a surface takes (ProxyFor)
    std::map<::Window, LinuxSurface *> parent_watch_; ///< the windows a surface sits in, watched for their mapping
    std::map<Drawable, LinuxSurface *> frames_; ///< the surfaces' frame pixmaps, which their puts' completions name
    std::vector<LinuxPopup *>          popups_; ///< the open popups, oldest first
    ::Window                           grab_window_{0}; ///< the window holding the pointer grab; 0 for none
    std::deque<std::function<void()>>  calls_;          ///< the calls deferred to the next tick

    /** A call that waits for a time (CallAfter). */
    struct TimedCall
    {
        std::chrono::steady_clock::time_point due;  ///< the time it may run
        std::function<void()>                 call; ///< what to run
    };

    std::vector<TimedCall>       timed_calls_;    ///< the calls CallAfter deferred, in the order asked
    std::map<unsigned, ::Cursor> cursors_;        ///< the cursors made, by shape
    std::map<VisualID, Colormap> colormaps_;      ///< the popups' (ColormapFor)
    pid_t                        dialog_pid_{-1}; ///< the file dialog's process; -1 for none open
    int                          dialog_fd_{-1};  ///< the read end of the dialog's output; -1 for none
    std::string                  dialog_output_;  ///< what the dialog has written so far
    std::function<void(const std::vector<std::string> &)> dialog_picked_; ///< given the paths when the dialog closes
    bool dialog_is_list_{false}; ///< the dialog was asked for several files: its output is a path to a line
    /** The CLIPBOARD selection's owner on this connection, made by the first copy the loop does not keep; null until
        then. */
    std::unique_ptr<x11::ClipboardOwner> clipboard_;
    /** The display's clock, made the first time a product asks for it and kept; null until then. */
    std::unique_ptr<x11::X11DisplayClock> clock_;
    bool                                  is_clock_watched_{false}; ///< the loop watches the clock's timer
    bool             is_clock_asked_{false}; ///< the last request asked for the clock, and the loop can wake on it
    FramePacingState pacing_{};              ///< the answer to the last request, where it did not reach the clock
    std::uint64_t    frame_{1};              ///< the frame the windows paint in, counted from 1 (BeginFrame)
    double display_frame_seconds_{0.0}; ///< when the display's clock last ran a frame, or was started (SteadySeconds)
};

/** A view tree drawn in an X window on a shared connection: the raster, the drawing, the mouse and keys to a router,
    and the host the tree lives in. The child window and every popup are one. */
class LinuxSurface : public view::Host
{
  public:
    /** A surface on an X window, drawing `root` and listing itself with the connection.
        @param connection  the connection the window is on, which outlives the surface
        @param window      the X window to draw in; destroyed with the surface
        @param visual      the window's visual, a TrueColor one that TakesBgra
        @param depth       the window's depth, in bits
        @param root        the root of the view tree to draw, which outlives the surface
        @param scale       window pixels per design pixel */
    LinuxSurface(LinuxConnection &connection, ::Window window, Visual *visual, int depth, view::View &root, float scale)
        : connection_(connection), display_(connection.display()), window_(window), visual_(visual), depth_(depth),
          root_(root), router_(root, this), scale_(scale)
    {
        gc_ = XCreateGC(display_, window_, 0, nullptr);
        connection_.Add(window_, this);
        root_.SetHost(this);
        ResizeRaster();
        DirtyWhole();
    }

    /** The surface released (Release): its popups closed, the tree's host dropped, the X window and its drawing gone.
     */
    ~LinuxSurface() override
    {
        Release();
    }

    /** Every popup opened over the surface closed, and theirs, each `closed_by_window` gathered into `heard` for
        whoever let the surface go to run once everything is closed.
        @param heard  the callbacks to run afterwards, appended to */
    void EndPopups(std::vector<std::function<void()>> &heard);

    /** `popup`, going on its own, off the list of those opened over the surface.
        @param popup  the popup, which is no longer listed after this */
    void Forget(const LinuxPopup *popup)
    {
        popups_.erase(std::remove(popups_.begin(), popups_.end(), popup), popups_.end());
    }

    // ---- view::Host -----------------------------------------------------------------------------------------------

    /** The part of the root to paint again, kept as pixels for the next frame.
        @param area  the part, in the root's coordinates */
    void Invalidate(gfx::RectI area) override
    {
        const gfx::RectI pixels = ToPixels(area);
        region_.Add(pixels);
        check_.Asked(pixels, counts_);
    }

    /** Whether a view's request is cut to what shows of it: while the window keeps a list of rectangles.
        @return  true while the window keeps a list */
    bool DoesClipInvalidations() const override
    {
        return redraw_ == Redraw::kRectangles;
    }

    /** A view's pixels moved (View::MovePixels): owed at the next paint, where the raster's pixels of the area are
        moved after the server has read the last frame and before the list is painted, and the area is put on screen
        with the frame. What was owed inside the area is owed again where it went, and what came in, and the area's
        edge pixels, are owed. Declined (false, nothing done) unless the window keeps a list of rectangles and draws on
        the CPU raster where it can be seen, and where the move is not one PendingPixelMove takes.
        @param root_area    the area, in design pixels, cut to what shows
        @param root_offset  how far, in design pixels
        @return             true where the move is owed */
    bool MovePixels(gfx::RectF root_area, gfx::PointF root_offset) override
    {
        if (redraw_ != Redraw::kRectangles || gpu_ || !surface_ || (image_ == nullptr && !shared_.IsActive()) ||
            !gate_.MayDraw())
        {
            return false;
        }
        const std::optional<PixelMove> move =
            PixelMoveOf(root_area, root_offset, scale_, gfx::RectI{pixel_width_, pixel_height_});
        if (!move || !pending_move_.Add(*move))
        {
            return false;
        }
        region_.Move(move->area, move->offset);
        for (const gfx::RectI &pixels : PixelsToPaintAfter(*move))
        {
            region_.Add(pixels);
        }
        check_.Moved(move->touched, counts_);
        return true;
    }

    float TextWidth(const gfx::Font &font, std::string_view text) const override
    {
        return gfx::MeasureText(font, text);
    }

    /** The display's scale, which the window draws its root at: the zoom a JUCE editor's DPI transform gives it.
        @return  window pixels per design pixel */
    float Zoom() const override
    {
        return scale_;
    }

    // A surface let go reaches nothing through its host: a popup closed with the window it opened over outlives the
    // connection, which the child window's going takes with it.

    void CallSoon(std::function<void()> call) override
    {
        if (!released_)
        {
            connection_.CallSoon(std::move(call));
        }
    }

    void CallAfter(int milliseconds, std::function<void()> call) override
    {
        if (!released_)
        {
            connection_.CallAfter(milliseconds, std::move(call));
        }
    }

    void SetCursor(view::Cursor cursor) override
    {
        if (released_)
        {
            return;
        }
        XDefineCursor(display_, window_, connection_.CursorFor(cursor));
        XFlush(display_);
    }

    void RequestKeyboardFocus(view::View *view) override
    {
        router_.Focus(view);
    }

    /** The router takes every key with a stroke first while a capture is set (Host::SetKeyCapture).
        @param taker  takes each such key first; empty to end */
    void SetKeyCapture(std::function<bool(const view::KeyEvent &key)> taker) override
    {
        router_.SetKeyCapture(std::move(taker));
    }

    void KeyboardFocusChanged(bool a_view_has_it) override
    {
        if (released_)
        {
            return;
        }
        if (a_view_has_it)
        {
            int revert = 0;
            XGetInputFocus(display_, &previous_focus_, &revert);
            focus_taken_ = true;
            TakeXFocusOnceViewable();
        }
        else if (focus_taken_)
        {
            focus_taken_ = false;
            GiveXFocusBack();
        }
        XFlush(display_);
    }

    void ViewLeaving(const view::View &view) override
    {
        router_.Forget(view);
    }

    /** A popup as an override-redirect X window over everything, kept whole on the screen, under the connection's
        pointer grab while it takes the mouse.
        @param content          the popup's root, sized by its bounds, which outlives the popup
        @param at               the popup's top left, in this surface's coordinates
        @param pressed_outside  run with the screen point of a press outside the popup's windows
        @param takes_mouse      false for a popup that only shows
        @return                 the popup, closed when it is dropped; null once the surface is let go or no window was
       made */
    std::unique_ptr<view::Popup> OpenPopup(view::View &content, gfx::PointI at,
                                           std::function<void(gfx::PointI)> pressed_outside, bool takes_mouse) override;

    /** The CLIPBOARD selection's text, for a paste (x11::ReadClipboardText): this process's own copy where it holds
        the selection, else asked of its owner.
        @return  the text in UTF-8, or empty */
    std::string ClipboardText() override
    {
        return released_ ? std::string() : x11::ReadClipboardText();
    }

    /** `text` on the CLIPBOARD selection, for a copy (LinuxConnection::SetClipboardText); nothing once the surface is
        let go.
        @param text  the text, UTF-8
        @return      true when the selection was taken */
    bool SetClipboardText(const std::string &text) override
    {
        return !released_ && connection_.SetClipboardText(text);
    }

    /** The connection's file dialog; nothing once the surface is let go.
        @param request  the dialog's title, folder, file patterns and whether it saves
        @param picked   run on a later tick with the path chosen; empty when canceled */
    void ChooseFile(const view::FileRequest &request, std::function<void(const std::string &)> picked) override
    {
        if (!released_)
        {
            connection_.ChooseFile(request, std::move(picked));
        }
    }

    /** The connection's file dialog for several files or a folder; nothing once the surface is let go.
        @param request  the dialog's title, folder, file patterns, and whether it saves, takes several or a folder
        @param picked   run on a later tick with the paths chosen; empty when canceled */
    void ChooseFiles(const view::FileRequest                              &request,
                     std::function<void(const std::vector<std::string> &)> picked) override
    {
        if (!released_)
        {
            connection_.ChooseFiles(request, std::move(picked));
        }
    }

    // ---- Events ---------------------------------------------------------------------------------------------------

    /** The window takes files dragged from the desktop (XDND, version 5): what the child window does. */
    void AcceptDrops()
    {
        atoms_.aware       = XInternAtom(display_, "XdndAware", False);
        atoms_.proxy       = XInternAtom(display_, "XdndProxy", False);
        atoms_.enter       = XInternAtom(display_, "XdndEnter", False);
        atoms_.position    = XInternAtom(display_, "XdndPosition", False);
        atoms_.status      = XInternAtom(display_, "XdndStatus", False);
        atoms_.leave       = XInternAtom(display_, "XdndLeave", False);
        atoms_.drop        = XInternAtom(display_, "XdndDrop", False);
        atoms_.finished    = XInternAtom(display_, "XdndFinished", False);
        atoms_.selection   = XInternAtom(display_, "XdndSelection", False);
        atoms_.copy        = XInternAtom(display_, "XdndActionCopy", False);
        atoms_.uri_list    = XInternAtom(display_, "text/uri-list", False);
        atoms_.property    = XInternAtom(display_, "RECKLESS_DROP", False);
        const long version = 5;
        XChangeProperty(display_, window_, atoms_.aware, 4 /* XA_ATOM */, 32, PropModeReplace,
                        reinterpret_cast<const unsigned char *>(&version), 1);
        XFlush(display_);
    }

    /** Files dragged over `top_level` - a window this one fills, whose owner hands it its drops - taken here, by XDND's
        proxy: a drag source asks the top-level window under the pointer whether it takes files, never the windows
        inside it, so the top-level is marked as taking them (XdndAware) with this window as its proxy (XdndProxy),
        this window naming itself its own proxy as the protocol has a proxy prove it is one, and the connection hands
        it the messages a source addresses to the top-level.
        @param top_level  the X window id of the top-level window; 0 does nothing */
    void ProxyDropsFor(::Window top_level)
    {
        if (atoms_.aware == 0 || top_level == 0)
        {
            return;
        }
        const long version = 5;
        XChangeProperty(display_, top_level, atoms_.aware, 4 /* XA_ATOM */, 32, PropModeReplace,
                        reinterpret_cast<const unsigned char *>(&version), 1);
        XChangeProperty(display_, top_level, atoms_.proxy, 33 /* XA_WINDOW */, 32, PropModeReplace,
                        reinterpret_cast<const unsigned char *>(&window_), 1);
        XChangeProperty(display_, window_, atoms_.proxy, 33 /* XA_WINDOW */, 32, PropModeReplace,
                        reinterpret_cast<const unsigned char *>(&window_), 1);
        XFlush(display_);
        connection_.ProxyFor(top_level, this);
    }

    /** One X event on this surface's window: a repaint, the mouse, a key, the focus, or a step of a file drag.
        @param event  the event; a run of moves is read ahead into it */
    void Handle(XEvent &event)
    {
        if (shared_.IsCompletion(event))
        {
            shared_.Completed(); // the server has read the last put: the raster may be drawn into again
            return;
        }
        if (atoms_.aware != 0 && (event.type == ClientMessage || event.type == SelectionNotify))
        {
            HandleDrag(event);
            return;
        }
        switch (event.type)
        {
        case MapNotify:
        case UnmapNotify:
            UpdateVisibility();
            break;
        case VisibilityNotify:
            is_fully_obscured_ = event.xvisibility.state == VisibilityFullyObscured;
            UpdateVisibility();
            break;
        case Expose:
            region_.Add({event.xexpose.x, event.xexpose.y, event.xexpose.width, event.xexpose.height});
            if (is_focus_waiting_)
            {
                TakeXFocusOnceViewable(); // the window has come on screen since a view took the keyboard
            }
            break;
        case ButtonPress:
            Press(event.xbutton);
            break;
        case ButtonRelease:
            if (event.xbutton.button == Button1 || event.xbutton.button == Button2 || event.xbutton.button == Button3)
            {
                pressed_ = false;
                router_.Up(ToDesign(event.xbutton.x, event.xbutton.y), ModifiersOf(event.xbutton.state));
            }
            break;
        case MotionNotify: {
            // Only the latest of a run of moves matters.
            while (XCheckTypedWindowEvent(display_, window_, MotionNotify, &event))
            {
            }
            const gfx::PointF point = ToDesign(event.xmotion.x, event.xmotion.y);
            if (pressed_)
            {
                router_.Drag(point, ModifiersOf(event.xmotion.state));
            }
            else
            {
                router_.Move(point, ModifiersOf(event.xmotion.state));
            }
            break;
        }
        case EnterNotify:
            if (!pressed_)
            {
                router_.Move(ToDesign(event.xcrossing.x, event.xcrossing.y), ModifiersOf(event.xcrossing.state));
            }
            break;
        case LeaveNotify:
            if (!pressed_)
            {
                router_.Exit();
            }
            break;
        case KeyPress:
            TellRawKey(event.xkey, true); // nothing where no owner asked; the views are given what they always were
            if (!router_.Key(KeyOf(event.xkey)))
            {
                HandOnKey(event);
            }
            break;
        case KeyRelease:
            // Only an owner that asked for the raw keys hears a key let go, and only such a window asks the server for
            // the release at all: the views have no key up, and nothing here gives them one.
            if (!IsAutoRepeat(event.xkey))
            {
                TellRawKey(event.xkey, false);
            }
            break;
        case FocusOut:
            if (event.xfocus.mode == NotifyNormal)
            {
                LetGoOfHeldRawKeys(); // nothing the raw keys said was down stays down
                if (focus_taken_)
                {
                    focus_taken_ = false;
                    router_.Focus(nullptr); // the keyboard went elsewhere
                }
            }
            break;
        default:
            break;
        }
    }

    /** The tree painted as Paint paints it, unless this surface has painted in the connection's frame `frame`
        already: at most one paint a frame, however many batches of events arrive in it. What was invalidated since
        the frame's paint stays in `region_` for the next frame's (docs/window/redraw.md, "One paint a frame").
        @param frame  the connection's frame now (LinuxConnection::BeginFrame) */
    void PaintOnceIn(std::uint64_t frame)
    {
        if (painted_frame_ != frame && Paint())
        {
            painted_frame_ = frame;
        }
    }

    /** The tree drawn over what was invalidated, and that part put on screen - or, on the GPU, presented with that
        part named as the change, which the presenter copies alone where it knows what the back buffer holds and the
        whole surface where it does not (window/PartialPresent.h).
        @return  true where something was put on screen or presented; false where there was nothing to paint, nobody
                 can see the window, or the GPU was lost */
    bool Paint()
    {
        if (!gate_.MayDraw())
        {
            return false; // nobody can see it: what was invalidated stays in `region_` and is drawn as the window shows
        }
        const gfx::RectI               window_area{pixel_width_, pixel_height_};
        const std::vector<gfx::RectI>  dirty = region_.Take(); // cut to the window
        const std::optional<PixelMove> move  = pending_move_.Take();
        if (dirty.empty() || !surface_ || (!gpu_ && image_ == nullptr && !shared_.IsActive()))
        {
            return false;
        }
        if (gpu_ && !gpu_->BeginFrame())
        {
            GpuLost();
            return false;
        }
        // Only the dirty part is drawn again: the rest of the raster still holds the last frame. The design pixels
        // that cover each rectangle are drawn whole, and all of them put on screen.
        std::vector<gfx::RectI> design;
        design.reserve(dirty.size());
        for (const gfx::RectI &rectangle : dirty)
        {
            design.push_back(gfx::RectF{rectangle.x() / scale_, rectangle.y() / scale_, rectangle.width() / scale_,
                                        rectangle.height() / scale_}
                                 .SmallestIntegerContainer());
        }
        // The server reads a shared raster when it reaches the put, so nothing is drawn into it until it has said it
        // has read the last one.
        if (shared_.WaitForCompletion())
        {
            ++counts_.completion_waits;
        }
        // A view's move (MovePixels) is made in the raster now, after the server's read of the last frame and before
        // the list, which holds what came in, is painted over it.
        const bool is_owed  = move && (move->offset.x != 0 || move->offset.y != 0);
        const bool is_moved = is_owed && !gpu_ && MoveRaster(*move);
        if (is_owed && !is_moved)
        {
            design.push_back(DesignPixelsCovering(move->touched, scale_)); // not moved, so painted
        }
        PaintRectangles(*surface_, root_, scale_, design, false);
        ++counts_.frames;
        counts_.rectangles += design.size();
        for (const gfx::RectI &rectangle : design)
        {
            const gfx::RectI put = ToPixels(rectangle).Intersection(window_area);
            counts_.pixels += static_cast<std::uint64_t>(put.width()) * static_cast<std::uint64_t>(put.height());
        }
        if (gpu_)
        {
            // The part drawn again, as the CPU raster would put it, is the change the presenter is told of: it copies
            // that and what its back buffer missed of the frames before, or the whole surface wherever that is in
            // doubt.
            std::vector<gfx::RectI> changed;
            changed.reserve(design.size());
            for (const gfx::RectI &rectangle : design)
            {
                changed.push_back(ToPixels(rectangle).Intersection(window_area));
            }
            if (!gpu_->Present(changed))
            {
                GpuLost();
                return false;
            }
            const PresentOutcome outcome = gpu_->LastPresent();
            ++(outcome.is_partial ? counts_.partial_presents : counts_.whole_presents);
            counts_.largest_back_buffer_age = std::max(counts_.largest_back_buffer_age, outcome.back_buffer_age);
            return true;
        }
        // The rectangles go into the frame's pixmap and reach the window in one copy (FramePixmap.h): a compositor
        // that reads the window between two of the puts would show part of this frame and part of the last.
        const Drawable target = frame_.Target(window_);
        puts_.clear();
        for (const gfx::RectI &rectangle : design)
        {
            puts_.push_back(ToPixels(rectangle).Intersection(window_area));
        }
        if (is_moved)
        {
            puts_.push_back(move->area); // the moved pixels reach the screen with the frame, in the same copy
        }
        if (shared_.IsActive())
        {
            for (std::size_t i = 0; i < puts_.size(); ++i)
            {
                const gfx::RectI &put = puts_[i];
                shared_.Put(target, gc_, put.x(), put.y(), put.width(), put.height(), i + 1 == puts_.size());
            }
            ++counts_.shared_memory_frames;
        }
        else
        {
            for (const gfx::RectI &put : puts_)
            {
                XPutImage(display_, target, gc_, image_, put.x(), put.y(), put.x(), put.y(),
                          static_cast<unsigned>(put.width()), static_cast<unsigned>(put.height()));
            }
        }
        if (frame_.IsActive())
        {
            frame_.Show(window_, puts_);
            ++counts_.one_copy_frames;
        }
        XFlush(display_);
        SkPixmap kept;
        check_.AfterPaint(root_, scale_, pixel_width_, pixel_height_, counts_,
                          check_.Every() > 0 && surface_->peekPixels(&kept) ? &kept : nullptr);
        return true;
    }

    /** The raster's pixels of a view's move moved in place, and counted.
        @param move  the move, in window pixels
        @return      true where the pixels were moved; false where the raster could not be reached */
    bool MoveRaster(const PixelMove &move)
    {
        SkPixmap pixels;
        if (!surface_->peekPixels(&pixels))
        {
            return false;
        }
        MoveKeptPixels(pixels, move);
        const gfx::RectI filled = MovedPixels(move);
        ++counts_.moves;
        counts_.moved_pixels +=
            static_cast<std::uint64_t>(filled.width()) * static_cast<std::uint64_t>(filled.height());
        return true;
    }

    /** The whole window to be painted again, and the check's baseline given up: a paint made for the window's own
        reasons (a resize, a new scale, a show, a change of drawing) changes pixels no view asked about. */
    void DirtyWhole()
    {
        region_.AddWhole();
        check_.Restart();
        pending_move_.Clear(); // every pixel it would have moved is painted
    }

    /** How the window keeps what is to be painted again (ChildWindow::SetRedraw): the environment's word applied to
        the request, the list or the one rectangle kept from here on and the whole window painted once on a change.
        The child window's alone: a popup is never asked and keeps one rectangle.
        @param request  what the owner asks for
        @return         what the window now does */
    Redraw SetRedraw(const RedrawRequest &request)
    {
        const RedrawRequest chosen = ChosenRedraw(request, core::EnvironmentVariable(kRedrawEnvironmentVariable),
                                                  core::EnvironmentVariable(kRedrawCheckEnvironmentVariable));
        check_.SetMovedLevelsAllowed(chosen.moved_levels_allowed); // what the check allows; nothing painted for it
        if (chosen.redraw == redraw_ && chosen.check_every == check_.Every())
        {
            return redraw_;
        }
        redraw_ = chosen.redraw;
        check_.SetEvery(chosen.check_every);
        region_.SetMostRectangles(redraw_ == Redraw::kRectangles ? DirtyRegion::kMostRectangles : 1);
        DirtyWhole();
        return redraw_;
    }

    /** What the window has painted: its counts, kept in both modes.
        @return  the counts */
    const RedrawCounts &RedrawCountsNow() const noexcept
    {
        return counts_;
    }

    /** A point in the root's coordinates as a point on the screen (the root window's).
        @param at  the point, in the root's coordinates
        @return    the point, in screen pixels */
    gfx::PointI ToScreen(gfx::PointI at) const
    {
        int      x = 0, y = 0;
        ::Window child = 0;
        XTranslateCoordinates(display_, window_, DefaultRootWindow(display_),
                              static_cast<int>(std::lround(at.x * scale_)),
                              static_cast<int>(std::lround(at.y * scale_)), &x, &y, &child);
        return {x, y};
    }

    /** The surface's X window.
        @return  the X window id */
    ::Window window() const noexcept
    {
        return window_;
    }

  protected:
    /** Every raw key edge told to `raw_key` (ChildWindow::SetRawKeyCallback), and with the first callback the two
        things the server must be asked for before it will send them: the key releases, which the window does not ask
        for otherwise - so a window no one has asked is sent exactly what it always was - and detectable auto-repeat,
        which has the server leave out the release auto-repeat would otherwise send before each repeated press. The
        keys held are let go first, so a callback replaced mid-press leaves nothing owed and nothing held.
        @param raw_key  told of each edge; empty for none */
    void TakeRawKeys(RawKeyCallback raw_key)
    {
        LetGoOfHeldRawKeys();
        const bool had_none = !raw_key_;
        raw_key_            = std::move(raw_key);
        if (had_none && raw_key_ && !released_)
        {
            XWindowAttributes attributes{};
            if (XGetWindowAttributes(display_, window_, &attributes) != 0)
            {
                XSelectInput(display_, window_, attributes.your_event_mask | KeyReleaseMask);
            }
            Bool supported = False;
            XkbSetDetectableAutoRepeat(display_, True, &supported);
            detectable_auto_repeat_ = supported != False;
            XFlush(display_);
        }
    }

    /** One edge of one key told to whoever asked for the raw keys, and nothing where no one has: X's keycode as the
        physical key and the platform's own code alike, the toolkit's name for it where it has one, and the modifiers
        the event carries. A down of a key already held is auto-repeat's (`is_repeat`), as a repeated press is where
        the server gives detectable auto-repeat; an up is told only for a key whose down was.
        @param event    the key press or release
        @param is_down  true for a press, false for a release */
    void TellRawKey(XKeyEvent &event, bool is_down)
    {
        if (!raw_key_)
        {
            return;
        }
        RawKeyEvent key = RawKeyOf(event, is_down);
        if (is_down)
        {
            key.is_repeat = raw_keys_held_.NoteDown(key);
            raw_key_(key);
        }
        else if (raw_keys_held_.NoteUp(key.physical_key_code))
        {
            raw_key_(key);
        }
    }

    /** Whether a key release is one auto-repeat made and not a person letting the key go, which it can be only where
        the server refused detectable auto-repeat: then the release is followed at once by a press of the same key, in
        the same window, stamped at the same millisecond, and the queue already holds it.
        @param release  the release in hand
        @return         true when the release is to be passed over */
    bool IsAutoRepeat(const XKeyEvent &release)
    {
        if (detectable_auto_repeat_ || XEventsQueued(display_, QueuedAlready) <= 0)
        {
            return false;
        }
        XEvent next{};
        XPeekEvent(display_, &next); // the queue holds one: this reads nothing from the connection and cannot block
        return next.type == KeyPress && IsX11AutoRepeatRelease(StampOf(release), true, StampOf(next.xkey));
    }

    /** An up told for every key the raw key callback was told is down, and nothing held afterwards: what the window
        does as it loses the keyboard (FocusOut), so no key it said was down stays down. */
    void LetGoOfHeldRawKeys()
    {
        for (const RawKeyEvent &up : raw_keys_held_.TakeUps())
        {
            if (raw_key_)
            {
                raw_key_(up);
            }
        }
    }

    /** The surface let go, once - what its destruction does, and what a popup's closing with the window it opened
        over does early, while the connection still lives: the popups opened over it close, and theirs; the tree loses
        its host; the X window and what draws it go. Then each closed popup's `closed_by_window` runs - a menu ends
        dismissed, its owner free to drop it there - when nothing of the surface is left for it to reach. */
    void Release()
    {
        std::vector<std::function<void()>> heard;
        ReleaseInto(heard);
        for (const auto &closed : heard)
        {
            closed();
        }
    }

    /** Release's letting go, the closed popups' `closed_by_window` gathered into `heard` for the caller to run.
        @param heard  the callbacks to run afterwards, appended to */
    void ReleaseInto(std::vector<std::function<void()>> &heard)
    {
        if (released_)
        {
            return;
        }
        released_ = true;
        EndPopups(heard);
        root_.SetHost(nullptr);
        if (focus_taken_)
        {
            GiveXFocusBack();
        }
        connection_.Remove(window_);
        // The views' surface before the GPU it may be on, and both while the window and its connection are there.
        surface_.reset();
        gpu_.reset();
        DestroyImage();
        XFreeGC(display_, gc_);
        connection_.StopClockOn(window_); // Present's selection freed while the window it is on is still there
        XDestroyWindow(display_, window_);
        XFlush(display_);
    }

    /** A key no view took (MouseRouter::Key's false, "for the window to hand on"): a popup has nowhere to hand it.
        @param event  the key press; the base does nothing with it */
    virtual void HandOnKey(XEvent &event)
    {
        (void)event;
    }

    /** The raster and its XImage made again at the root's size times the scale - or, on the GPU, the GPU's surface at
        that size, and the CPU raster instead where the GPU will not make one. */
    void ResizeRaster()
    {
        pixel_width_  = std::max(1, static_cast<int>(std::lround(root_.width() * scale_)));
        pixel_height_ = std::max(1, static_cast<int>(std::lround(root_.height() * scale_)));
        region_.SetBounds({pixel_width_, pixel_height_});
        DestroyImage();
        if (gpu_)
        {
            surface_.reset();
            surface_ = gpu_->SurfaceOfSize(pixel_width_, pixel_height_);
            if (surface_)
            {
                std::vector<std::uint32_t>().swap(pixels_); // no raster while the GPU draws
                return;
            }
            // No surface of this size on the GPU, or the GPU gone: the CPU raster from here, and the reason kept.
            gpu_.reset();
            drawing_.drawing            = Drawing::kCpuRaster;
            drawing_.is_present_partial = false;
            drawing_.why                = DrawingFallback::kNoSurface;
        }
        const std::size_t row_bytes = static_cast<std::size_t>(pixel_width_) * 4u;
        if (shared_.Create(display_, visual_, depth_, pixel_width_, pixel_height_))
        {
            // The raster is in a segment the server reads in place (docs/window/shared-memory.md): the same pixels,
            // put another way, and zeroed as the vector below is.
            std::vector<std::uint32_t>().swap(pixels_);
            surface_ = SkSurfaces::WrapPixels(
                SkImageInfo::Make(pixel_width_, pixel_height_, kBGRA_8888_SkColorType, kPremul_SkAlphaType),
                shared_.Pixels(), shared_.RowBytes());
            CreateFrame();
            return;
        }
        pixels_.assign(static_cast<std::size_t>(pixel_width_) * static_cast<std::size_t>(pixel_height_), 0u);
        surface_ = SkSurfaces::WrapPixels(
            SkImageInfo::Make(pixel_width_, pixel_height_, kBGRA_8888_SkColorType, kPremul_SkAlphaType), pixels_.data(),
            row_bytes);
        image_ = XCreateImage(display_, visual_, static_cast<unsigned>(depth_), ZPixmap, 0,
                              reinterpret_cast<char *>(pixels_.data()), static_cast<unsigned>(pixel_width_),
                              static_cast<unsigned>(pixel_height_), 32, static_cast<int>(row_bytes));
        if (image_ != nullptr)
        {
            image_->byte_order = LSBFirst; // the raster's bytes as they lie, whatever the server's order
            CreateFrame();
        }
    }

    /** The window drawn as `request` asks (ChildWindow::SetDrawing): on the GPU where the request names a back end,
        the environment has not turned the GPU off and the back end makes one on this window, and with the CPU raster
        otherwise. A request for the CPU raster on a window that was never on the GPU touches nothing; one that changes
        what the window draws with draws the whole window again on the new one. The child window's alone: a popup is
        never asked, and stays on the CPU raster.
        @param request  what the product asks for; DrawingRequest{} for the CPU raster
        @return         what the window is drawing with, and why where it fell back */
    DrawingState SetDrawing(const DrawingRequest &request)
    {
        const DrawingState chosen = ChosenDrawing(
            request, IsGpuDrawingForcedOff(core::EnvironmentVariable(kGpuDrawingEnvironmentVariable)), true);
        if (chosen.drawing != Drawing::kGpu)
        {
            LetGoOfTheGpu(chosen.why);
            drawing_.drawing            = chosen.drawing;
            drawing_.is_present_partial = false;
            drawing_.why                = chosen.why;
            return drawing_;
        }
        if (gpu_ && request.gpu_backend == gpu_backend_)
        {
            gpu_cache_ = GpuCacheOf(request);
            gpu_->SetCache(gpu_cache_); // asked again for what it has, with the cache's numbers as now asked
            return drawing_;
        }
        LetGoOfTheGpu(DrawingFallback::kNotAsked);
        gpu_backend_           = request.gpu_backend;
        gpu_cache_             = GpuCacheOf(request);
        drawing_.contexts_lost = 0;
        drawing_.renderer.clear();
        MakeGpu();
        ResizeRaster();
        DirtyWhole();
        return drawing_;
    }

    /** What the window is drawing with now: what SetDrawing answered, or the CPU raster and why where the GPU has since
        been lost and not made again, or would not make a surface at a new size.
        @return  the drawing in force */
    const DrawingState &DrawingNow() const noexcept
    {
        return drawing_;
    }

    LinuxConnection  &connection_;      ///< the connection the window is on
    Display          *display_;         ///< the connection's display
    ::Window          window_;          ///< the X window drawn in
    Visual           *visual_;          ///< the window's visual
    int               depth_;           ///< the window's depth, in bits
    view::View       &root_;            ///< the root of the tree drawn
    view::MouseRouter router_;          ///< hands the mouse and keys to the tree
    float             scale_;           ///< window pixels per design pixel
    int               pixel_width_{1};  ///< the raster's width, in pixels
    int               pixel_height_{1}; ///< the raster's height, in pixels
    DirtyRegion       region_{1};       ///< the parts of the raster to draw and put on screen again, in pixels: one
                                        ///< bounding rectangle until the window is asked for a list
    Redraw            redraw_{Redraw::kBoundingRectangle}; ///< how it is kept (SetRedraw)
    RedrawCheck       check_;            ///< the window's own check of the views' requests, off until asked
    PendingPixelMove  pending_move_;     ///< a view's move owed at the next paint (MovePixels)
    RedrawCounts      counts_;           ///< what has been painted
    std::uint64_t     painted_frame_{0}; ///< the connection's frame this surface last painted in; 0 for none yet
    bool              released_{false};  ///< true once Release ran: nothing of the surface reaches the display
    VisibilityGate    gate_;             ///< whether the window may draw and be given frames, by what X says of it
    bool              is_fully_obscured_{false}; ///< the last VisibilityNotify said fully obscured
    ::Window          iconic_window_{0}; ///< the window whose iconic state hides this one: the host's; 0 for none
    bool              popup_does_not_watch_{false}; ///< a popup is shown by its opener, and tracks nothing

  private:
    /** The atoms XDND names its messages and its selection by, interned once by AcceptDrops. */
    struct DragAtoms
    {
        Atom aware{0},    ///< XdndAware, the window property that says it takes drops
            proxy{0},     ///< XdndProxy, the window property that names another window to send the messages to
            enter{0},     ///< XdndEnter, a drag came over the window
            position{0},  ///< XdndPosition, the drag moved
            status{0},    ///< XdndStatus, the answer to a position
            leave{0},     ///< XdndLeave, the drag went away
            drop{0},      ///< XdndDrop, the drag was dropped
            finished{0},  ///< XdndFinished, the answer to a drop
            selection{0}, ///< XdndSelection, the selection that holds the dragged data
            copy{0},      ///< XdndActionCopy, the one action taken
            uri_list{0},  ///< text/uri-list, the data's type
            property{0};  ///< RECKLESS_DROP, the property the selection is converted into
    };

    /** A drag from the desktop: the paths fetched once (the selection converted at the first position), each
        position answered with whether the view under it takes them, the drop handed to the router.
        @param event  a ClientMessage of the XDND protocol, or the SelectionNotify that brings the paths */
    void HandleDrag(XEvent &event)
    {
        if (event.type == SelectionNotify)
        {
            if (event.xselection.property == atoms_.property)
            {
                Atom           type   = 0;
                int            format = 0;
                unsigned long  count = 0, after = 0;
                unsigned char *data = nullptr;
                XGetWindowProperty(display_, window_, atoms_.property, 0, 1 << 20, True, AnyPropertyType, &type,
                                   &format, &count, &after, &data);
                drag_paths_ = data != nullptr ? PathsOfUriList(std::string(reinterpret_cast<char *>(data), count))
                                              : std::vector<std::string>{};
                if (data != nullptr)
                {
                    XFree(data);
                }
                have_paths_ = true;
                if (drop_waiting_)
                {
                    FinishDrop();
                }
                else
                {
                    router_.DragFiles(drag_point_, drag_paths_); // the view under the drag hears of it at once
                }
            }
            return;
        }
        const XClientMessageEvent &message = event.xclient;
        // The window the source addressed - this one, or the top-level it is the proxy of - which the answers name.
        if (message.message_type == atoms_.enter || message.message_type == atoms_.position ||
            message.message_type == atoms_.drop)
        {
            drag_target_ = message.window;
        }
        if (message.message_type == atoms_.enter)
        {
            drag_source_  = static_cast<::Window>(message.data.l[0]);
            drag_paths_   = {};
            have_paths_   = false;
            requested_    = false;
            drop_waiting_ = false;
        }
        else if (message.message_type == atoms_.position)
        {
            drag_source_ = static_cast<::Window>(message.data.l[0]);
            const int rx = static_cast<int>((message.data.l[2] >> 16) & 0xffff);
            const int ry = static_cast<int>(message.data.l[2] & 0xffff);
            int       x = 0, y = 0;
            ::Window  child = 0;
            XTranslateCoordinates(display_, DefaultRootWindow(display_), window_, rx, ry, &x, &y, &child);
            drag_point_ = {static_cast<float>(x) / scale_, static_cast<float>(y) / scale_};
            if (!requested_)
            {
                requested_ = true;
                XConvertSelection(display_, atoms_.selection, atoms_.uri_list, atoms_.property, window_,
                                  static_cast<Time>(message.data.l[3]));
            }
            // Until the paths arrive, accept: the drop waits for them and the router decides then.
            const bool accept = !have_paths_ || router_.DragFiles(drag_point_, drag_paths_);
            SendToSource(atoms_.status, {static_cast<long>(drag_target_), accept ? 3L : 2L, 0, 0,
                                         accept ? static_cast<long>(atoms_.copy) : 0L});
        }
        else if (message.message_type == atoms_.leave)
        {
            drag_source_ = 0;
            router_.EndFileDrag();
        }
        else if (message.message_type == atoms_.drop)
        {
            drag_source_  = static_cast<::Window>(message.data.l[0]);
            drop_waiting_ = true;
            if (have_paths_)
            {
                FinishDrop();
            }
            else if (!requested_)
            {
                requested_ = true;
                XConvertSelection(display_, atoms_.selection, atoms_.uri_list, atoms_.property, window_,
                                  static_cast<Time>(message.data.l[2]));
            }
        }
    }

    /** The drop handed to the router and the source told whether it was taken. */
    void FinishDrop()
    {
        drop_waiting_       = false;
        const bool accepted = router_.DropFiles(drag_point_, drag_paths_);
        SendToSource(atoms_.finished, {static_cast<long>(drag_target_), accepted ? 1L : 0L,
                                       accepted ? static_cast<long>(atoms_.copy) : 0L, 0, 0});
        drag_source_ = 0;
    }

    /** A client message to the drag source; nothing when there is none.
        @param type  the message type, an XDND atom
        @param data  the five longs of the message's data */
    void SendToSource(Atom type, std::array<long, 5> data)
    {
        if (drag_source_ == 0)
        {
            return;
        }
        XEvent reply{};
        reply.xclient.type         = ClientMessage;
        reply.xclient.window       = drag_source_;
        reply.xclient.message_type = type;
        reply.xclient.format       = 32;
        for (std::size_t i = 0; i < data.size(); ++i)
        {
            reply.xclient.data.l[i] = data[i];
        }
        XSendEvent(display_, drag_source_, False, NoEventMask, &reply);
        XFlush(display_);
    }

    /** Whether `window` is mapped with every window above it mapped: what X's focus may be set to, since setting it
        to a window that is not viewable is a BadMatch error, which Xlib's default handler answers by ending the
        process.
        @param window  the window
        @return        true when X reports it viewable */
    bool IsWindowViewable(::Window window) const
    {
        XWindowAttributes attributes{};
        return XGetWindowAttributes(display_, window, &attributes) != 0 && attributes.map_state == IsViewable;
    }

  public:
    /** The window's visibility taken from X again, after a signal that may have changed it. Hidden **only** where the
        window is unmapped or a window it sits in is (not viewable), the host's window is iconic (WM_STATE, or
        _NET_WM_STATE_HIDDEN), or X said VisibilityFullyObscured - which a compositor never says, and that is fine.
        Coverage is never worked out from the geometry of the windows above: a false hidden freezes a window a person
        can see, which is far worse than drawing one nobody can. The server is asked only here, on a signal, never
        once a frame. A change is told to the gate; a window that shows draws the whole of itself at the next paint. */
    void UpdateVisibility()
    {
        if (released_ || popup_does_not_watch_)
        {
            return;
        }
        if (gate_.SetVisible(IsWindowViewable(window_) && !is_fully_obscured_ && !IsIconic(iconic_window_)) &&
            gate_.IsVisible())
        {
            DirtyWhole();
        }
    }

    /** The window this one sits in has an event: a map, unmap or visibility change, or a change of the window
        manager's word on it (WM_STATE, _NET_WM_STATE), and the visibility is read again. Any other property is no
        signal.
        @param event  the event, on the window this one sits in */
    void ParentEvent(const XEvent &event)
    {
        if (event.type == PropertyNotify)
        {
            if (event.xproperty.atom != XInternAtom(display_, "WM_STATE", False) &&
                event.xproperty.atom != XInternAtom(display_, "_NET_WM_STATE", False))
            {
                return;
            }
        }
        else if (event.type != MapNotify && event.type != UnmapNotify && event.type != VisibilityNotify)
        {
            return;
        }
        UpdateVisibility();
    }

    /** Whether the window manager has `window` iconic: WM_STATE says IconicState, or _NET_WM_STATE holds
        _NET_WM_STATE_HIDDEN. False for no window, and where neither is set (a host's embedding window).
        @param window  the host's window; 0 for none
        @return        true when it is iconic */
    bool IsIconic(::Window window) const
    {
        if (window == 0)
        {
            return false;
        }
        const Atom     wm_state = XInternAtom(display_, "WM_STATE", False);
        Atom           type     = 0;
        int            format   = 0;
        unsigned long  items = 0, after = 0;
        unsigned char *data      = nullptr;
        bool           is_iconic = false;
        if (XGetWindowProperty(display_, window, wm_state, 0, 2, False, wm_state, &type, &format, &items, &after,
                               &data) == Success &&
            data != nullptr && format == 32 && items >= 1)
        {
            is_iconic = reinterpret_cast<const long *>(data)[0] == IconicState; // format 32 arrives as longs
        }
        if (data != nullptr)
        {
            XFree(data);
        }
        if (is_iconic)
        {
            return true;
        }
        const Atom hidden = XInternAtom(display_, "_NET_WM_STATE_HIDDEN", False);
        data              = nullptr;
        if (XGetWindowProperty(display_, window, XInternAtom(display_, "_NET_WM_STATE", False), 0, 64, False, XA_ATOM,
                               &type, &format, &items, &after, &data) == Success &&
            data != nullptr && format == 32)
        {
            for (unsigned long i = 0; i < items; ++i)
            {
                is_iconic = is_iconic || static_cast<Atom>(reinterpret_cast<const long *>(data)[i]) == hidden;
            }
        }
        if (data != nullptr)
        {
            XFree(data);
        }
        return is_iconic;
    }

    /** The rule for a window nobody can see, as this surface keeps it.
        @return  the gate */
    VisibilityGate &gate() noexcept
    {
        return gate_;
    }

  private:
    /** X's focus given to this window now where it is viewable, or as soon as it is (its next Expose) where it is not:
        a view may take the keyboard before the window manager has put the top-level up, as one does that asks for the
        keyboard as its window opens. */
    void TakeXFocusOnceViewable()
    {
        is_focus_waiting_ = !IsWindowViewable(window_);
        if (!is_focus_waiting_)
        {
            XSetInputFocus(display_, window_, RevertToParent, CurrentTime);
        }
    }

    /** X's focus handed back to the window that held it before this one took it - the pointer's window where that one
        is no longer viewable - and nothing where this one never had it, still waiting to be viewable. */
    void GiveXFocusBack()
    {
        if (is_focus_waiting_)
        {
            is_focus_waiting_ = false;
            return;
        }
        const bool is_window = previous_focus_ != None && previous_focus_ != PointerRoot;
        XSetInputFocus(display_, is_window && IsWindowViewable(previous_focus_) ? previous_focus_ : PointerRoot,
                       RevertToParent, CurrentTime);
    }

    /** The GPU made on the window by the back end it was asked for with (`gpu_backend_`), and `drawing_` saying
        whichever it came to: the GPU, or the CPU raster and the step that refused. The surface is the caller's to make
        (ResizeRaster).
        @return  true when the window now draws on the GPU */
    bool MakeGpu()
    {
        GpuPresenterMade made = gpu_backend_->make(display_, window_, visual_);
        if (!made.renderer.empty())
        {
            drawing_.renderer = std::move(made.renderer);
        }
        if (!made.presenter)
        {
            drawing_.drawing            = Drawing::kCpuRaster;
            drawing_.is_present_partial = false;
            drawing_.why                = made.why;
            return false;
        }
        gpu_                        = std::move(made.presenter);
        drawing_.drawing            = Drawing::kGpu;
        drawing_.why                = DrawingFallback::kNone;
        drawing_.is_present_partial = gpu_->IsPresentPartial();
        gpu_->SetCache(gpu_cache_);
        return true;
    }

    /** The GPU let go - its surface first - and the window back on the CPU raster, `why` kept; the whole window drawn
        again. Nothing for a window that was not on the GPU.
        @param why  why the window draws with the CPU raster now */
    void LetGoOfTheGpu(DrawingFallback why)
    {
        if (gpu_)
        {
            surface_.reset();
            gpu_.reset();
            drawing_.drawing            = Drawing::kCpuRaster;
            drawing_.is_present_partial = false;
            drawing_.why                = why;
            ResizeRaster();
            DirtyWhole();
        }
    }

    /** The GPU lost - the driver reset, the context abandoned, or the context no longer made current - and made again
        in its place, at most kMostGpuContextsLost times; the CPU raster where it is not made again, and either way the
        whole window drawn again on the next tick, since nothing of the lost surface is left. */
    void GpuLost()
    {
        surface_.reset();
        gpu_.reset();
        ++drawing_.contexts_lost;
        if (!MayMakeTheGpuContextAgain(drawing_.contexts_lost))
        {
            drawing_.drawing            = Drawing::kCpuRaster;
            drawing_.is_present_partial = false;
            drawing_.why                = DrawingFallback::kContextLostTooOften;
        }
        else if (!MakeGpu())
        {
            drawing_.why = DrawingFallback::kContextNotMadeAgain;
        }
        ResizeRaster();
        DirtyWhole();
    }

    /** The XImage destroyed, leaving the raster's pixels to the vector. */
    void DestroyImage()
    {
        DestroyFrame();
        shared_.Destroy();
        if (image_ != nullptr)
        {
            image_->data = nullptr; // the pixels are the vector's, not Xlib's to free
            XDestroyImage(image_);
            image_ = nullptr;
        }
    }

    /** The frame pixmap made at the raster's size (FramePixmap.h) and listed with the connection, which hands this
        surface the completions of the puts into it; where the server refuses it the puts go on the window itself. */
    void CreateFrame()
    {
        if (frame_.Create(display_, window_, depth_, pixel_width_, pixel_height_))
        {
            connection_.AddFrame(frame_.Target(window_), this);
        }
    }

    /** The frame pixmap let go of, after the last put into it has been read, and taken off the connection's list. */
    void DestroyFrame()
    {
        if (frame_.IsActive())
        {
            shared_.WaitForCompletion(); // its completion names the pixmap, and is heard while the pixmap is listed
            connection_.RemoveFrame(frame_.Target(window_));
        }
        frame_.Destroy();
    }

    /** The design pixels `area` covers, in the window's pixels, rounded out.
        @param area  a rectangle, in design pixels
        @return      the smallest pixel rectangle that holds it */
    gfx::RectI ToPixels(gfx::RectI area) const noexcept
    {
        return gfx::RectF{area.x() * scale_, area.y() * scale_, area.width() * scale_, area.height() * scale_}
            .SmallestIntegerContainer();
    }

    /** A point in the window's pixels as a point in design pixels.
        @param x  the x, in window pixels
        @param y  the y, in window pixels
        @return   the point, in design pixels */
    gfx::PointF ToDesign(int x, int y) const noexcept
    {
        return {static_cast<float>(x) / scale_, static_cast<float>(y) / scale_};
    }

    /** A button press: a click with a double click's count, a right press, or a notch of the wheel.
        @param press  the event; buttons 4 to 7 are the wheel and its tilt */
    void Press(const XButtonEvent &press)
    {
        const gfx::PointF     point     = ToDesign(press.x, press.y);
        const view::Modifiers modifiers = ModifiersOf(press.state);
        switch (press.button)
        {
        case Button1: {
            // X has no double click: a second press soon after the first and near it is one.
            const bool second = press.time - last_press_time_ <= kDoubleClickMs &&
                                std::abs(static_cast<float>(press.x) - last_press_x_) <= kDoubleClickSlop &&
                                std::abs(static_cast<float>(press.y) - last_press_y_) <= kDoubleClickSlop;
            last_press_time_  = second ? 0 : press.time; // a third press starts again
            last_press_x_     = static_cast<float>(press.x);
            last_press_y_     = static_cast<float>(press.y);
            pressed_          = true;
            router_.Down(point, second ? 2 : 1, false, modifiers);
            break;
        }
        case Button2:
            router_.Down(point, 1, view::MouseButton::kMiddle, modifiers);
            pressed_ = router_.HasPress(); // a press no view asked for is nothing, as it was
            break;
        case Button3:
            pressed_ = true;
            router_.Down(point, 1, true, modifiers);
            break;
        case Button4: // the wheel away from the player
            router_.Wheel(point, 0.0f, kNotchPixels, modifiers);
            break;
        case Button5:
            router_.Wheel(point, 0.0f, -kNotchPixels, modifiers);
            break;
        case 6: // a tilt to the left
            router_.Wheel(point, kNotchPixels, 0.0f, modifiers);
            break;
        case 7:
            router_.Wheel(point, -kNotchPixels, 0.0f, modifiers);
            break;
        default:
            break;
        }
    }

    GC                         gc_{};   ///< the graphics context the raster is put on screen with
    std::vector<std::uint32_t> pixels_; ///< the raster: B, G, R, A in memory, premultiplied, a row after a row
    /** The GPU the tree is drawn on (SetDrawing): **null until a product asks for the GPU** and its back end makes one,
        so a popup's and an unasked child window's is null for the window's whole life and the tree is rastered and
        handed to XPutImage exactly as it always was. Declared before `surface_`, which may be on it and so goes
        first. */
    std::unique_ptr<GpuPresenter> gpu_;
    /** The raster in a segment of shared memory where the server can read one (SharedRaster.h); inactive otherwise,
        and then pixels_ is the raster. Declared before `surface_`, which is on it and so goes first. */
    SharedRaster     shared_;
    sk_sp<SkSurface> surface_;        ///< Skia's surface the tree is drawn into: on pixels_, the segment or the GPU
    XImage          *image_{nullptr}; ///< the XImage on pixels_, which XPutImage reads; null on the GPU
    /** The frame off screen that the CPU raster's rectangles are put into and copied to the window from in one
        request (FramePixmap.h); inactive on the GPU, and where the server refuses it or the environment turns it off,
        when the rectangles are put on the window itself. */
    FramePixmap             frame_;
    std::vector<gfx::RectI> puts_; ///< the rectangles of the frame being put, in window pixels; kept for reuse
    /** The back end the GPU was asked for with, to make it again with when it is lost; null until a product asks. */
    const GpuBackend *gpu_backend_{nullptr};
    /** The cache the product asked for, put on each presenter made. */
    GpuCacheRequest           gpu_cache_;
    DrawingState              drawing_{};               ///< what the window draws with, and why where it fell back
    bool                      pressed_{false};          ///< a button is down, so moves are drags
    Time                      last_press_time_{0};      ///< the server time of the last press; 0 after a double click
    float                     last_press_x_{0.0f};      ///< the last press's x, in window pixels
    float                     last_press_y_{0.0f};      ///< the last press's y, in window pixels
    bool                      focus_taken_{false};      ///< a view has the keyboard and this window holds X's focus
    bool                      is_focus_waiting_{false}; ///< a view has the keyboard and the window is not viewable yet
    ::Window                  previous_focus_{0};       ///< the window that held X's focus before this one took it
    DragAtoms                 atoms_;                   ///< the XDND atoms; zero until AcceptDrops
    ::Window                  drag_source_{0};          ///< the window the drag comes from; 0 for none
    ::Window                  drag_target_{0};          ///< the window the source addressed: this one, or its top-level
    std::vector<std::string>  drag_paths_;              ///< the paths being dragged, once fetched
    gfx::PointF               drag_point_{};            ///< the drag's last position, in design pixels
    bool                      have_paths_{false};       ///< drag_paths_ has been fetched
    bool                      requested_{false};        ///< the selection has been asked for
    bool                      drop_waiting_{false};     ///< a drop came before the paths and waits for them
    std::vector<LinuxPopup *> popups_;                  ///< the popups opened over it, which go with it
    /** Told of every raw key edge (ChildWindow::SetRawKeyCallback); empty until an owner asks, until when the window
        asks the server for no key release and reads nothing of the raw keys. */
    RawKeyCallback raw_key_;
    /** The keys the raw key callback has been told are down, which answer whether a down is auto-repeat's, whether an
        up is owed, and what is to be let go as the window loses the keyboard. */
    RawKeysHeld raw_keys_held_;
    /** Whether the server gave detectable auto-repeat when the raw keys were asked for: then a repeated press comes
        with no release before it, and no release has to be tested for being one of auto-repeat's. */
    bool detectable_auto_repeat_{false};
};

/** A popup: the surface in an override-redirect window at a point on the screen, its presses outside shown to it by
    the connection. It goes with the surface it opened over (CloseInto) if that goes first - as the child window
    does, the connection with it, so a popup its owner drops afterwards must reach nothing. */
class LinuxPopup final : public view::Popup, public LinuxSurface
{
  public:
    /** A popup in an X window already made.
        @param opener      the surface it opened over, which tells it to close if it goes first
        @param connection  the connection the window is on
        @param window      the override-redirect X window; destroyed with the popup
        @param visual      the window's visual
        @param depth       the window's depth, in bits
        @param content     the popup's root, which outlives the popup
        @param scale       window pixels per design pixel
        @param screen      the window's top left, in screen pixels
        @param outside     run with the screen point of a press outside the popup */
    LinuxPopup(LinuxSurface &opener, LinuxConnection &connection, ::Window window, Visual *visual, int depth,
               view::View &content, float scale, gfx::PointI screen, std::function<void(gfx::PointI)> outside)
        : LinuxSurface(connection, window, visual, depth, content, scale), opener_(&opener), screen_(screen),
          outside_(std::move(outside))
    {
        popup_does_not_watch_ = true; // a popup is open while its opener shows it: nothing is hidden under a menu
        connection_.AddPopup(this, window_);
    }

    /** The popup taken off its opener's list and, if it has not closed, off the connection's. */
    ~LinuxPopup() override
    {
        if (opener_ != nullptr)
        {
            opener_->Forget(this);
        }
        if (!closed_)
        {
            connection_.RemovePopup(this);
        }
    }

    bool Contains(gfx::PointI screen) const override
    {
        return !closed_ && gfx::RectI{screen_.x, screen_.y, pixel_width_, pixel_height_}.Contains(screen);
    }

    /** Closed with the surface it opened over, while the connection lives: off the connection's popups, then the
        surface let go - its own popups with it - and its `closed_by_window` gathered into `heard` after theirs, the
        handle left inert for its owner to drop, its destruction then reaching nothing.
        @param heard  the callbacks to run afterwards, appended to */
    void CloseInto(std::vector<std::function<void()>> &heard)
    {
        if (closed_)
        {
            return;
        }
        closed_ = true;
        opener_ = nullptr;
        connection_.RemovePopup(this);
        ReleaseInto(heard);
        if (closed_by_window)
        {
            heard.push_back(closed_by_window);
        }
    }

    /** A press on the screen, which the popup tells its owner of when it lands outside it.
        @param screen  the press, in screen pixels */
    void PressedAt(gfx::PointI screen)
    {
        if (!Contains(screen) && outside_)
        {
            outside_(screen);
        }
    }

  private:
    LinuxSurface                    *opener_;        ///< the surface it opened over; null once that went first
    gfx::PointI                      screen_;        ///< the window's top left, in screen pixels
    std::function<void(gfx::PointI)> outside_;       ///< run with the screen point of a press outside the popup
    bool                             closed_{false}; ///< the connection has dropped it: it contains nothing
};

void LinuxSurface::EndPopups(std::vector<std::function<void()>> &heard)
{
    for (LinuxPopup *popup : std::exchange(popups_, {}))
    {
        popup->CloseInto(heard);
    }
}

void LinuxConnection::AddPopup(LinuxPopup *popup, ::Window window)
{
    popups_.push_back(popup);
    if (grab_window_ == 0)
    {
        // Every press anywhere comes to this client while a popup is open: on its own windows as usual, elsewhere to
        // the first popup, so a press outside them all can close them.
        if (XGrabPointer(display_, window, True, ButtonPressMask | ButtonReleaseMask | PointerMotionMask, GrabModeAsync,
                         GrabModeAsync, 0, 0, CurrentTime) == GrabSuccess)
        {
            grab_window_ = window;
        }
    }
}

void LinuxConnection::RemovePopup(LinuxPopup *popup)
{
    const auto listed = std::find(popups_.begin(), popups_.end(), popup);
    if (listed != popups_.end())
    {
        popups_.erase(listed);
    }
    if (popups_.empty() && grab_window_ != 0)
    {
        XUngrabPointer(display_, CurrentTime);
        grab_window_ = 0;
        XFlush(display_);
    }
}

void LinuxConnection::Pump()
{
    while (XPending(display_) > 0)
    {
        XEvent event;
        XNextEvent(display_, &event);
        if (clock_ && clock_->Handle(event))
        {
            continue; // a blank of the window's monitor, or a report of a present the GPU made
        }
        if (clipboard_ && clipboard_->Handle(event))
        {
            continue; // a paste asking the copy this connection holds, or word that another copy took it
        }
        if (event.type == ButtonPress && !popups_.empty())
        {
            const gfx::PointI               at{event.xbutton.x_root, event.xbutton.y_root};
            const std::vector<LinuxPopup *> now = popups_; // a popup may close as it hears
            for (LinuxPopup *popup : now)
            {
                if (std::find(popups_.begin(), popups_.end(), popup) != popups_.end())
                {
                    popup->PressedAt(at);
                }
            }
        }
        LinuxSurface *surface = nullptr;
        if (const auto it = surfaces_.find(event.xany.window); it != surfaces_.end())
        {
            surface = it->second;
        }
        else if (const auto proxied = proxied_.find(event.xany.window);
                 event.type == ClientMessage && proxied != proxied_.end())
        {
            surface = proxied->second; // a drag source's word to a top-level whose drops it takes
        }
        else if (const auto frame = frames_.find(event.xany.window); frame != frames_.end())
        {
            surface = frame->second; // the completion of a put into the surface's frame pixmap
        }
        else if (const auto parent = parent_watch_.find(event.xany.window); parent != parent_watch_.end())
        {
            parent->second->ParentEvent(event); // the window it sits in was mapped, unmapped, iconified or covered
            continue;
        }
        if (surface != nullptr)
        {
            const bool outside = event.type == ButtonPress && event.xany.window == grab_window_ &&
                                 (event.xbutton.x < 0 || event.xbutton.y < 0); // a grabbed press elsewhere
            if (!outside)
            {
                surface->Handle(event);
            }
        }
    }
    for (const auto &[window, surface] : surfaces_)
    {
        surface->PaintOnceIn(frame_);
    }
}

void LinuxConnection::Tick()
{
    const bool is_on_the_clock = clock_ && clock_->is_running();
    if (DoesLoopTickBeginAFrame(is_on_the_clock, display_frame_seconds_, x11::SteadySeconds()))
    {
        BeginFrame();
    }
    if (tick_ && !is_on_the_clock)
    {
        tick_();
    }
    // The calls deferred to this tick, and any they defer in turn to the next.
    std::deque<std::function<void()>> due;
    due.swap(calls_);
    for (auto &call : due)
    {
        call();
    }
    // The calls whose time has come, in the order they were asked.
    if (!timed_calls_.empty())
    {
        const auto                         now = std::chrono::steady_clock::now();
        std::vector<std::function<void()>> ready;
        for (auto it = timed_calls_.begin(); it != timed_calls_.end();)
        {
            if (it->due <= now)
            {
                ready.push_back(std::move(it->call));
                it = timed_calls_.erase(it);
            }
            else
            {
                ++it;
            }
        }
        for (auto &call : ready)
        {
            call();
        }
    }
    PollDialog();
    Pump();
}

void LinuxConnection::RunDisplayFrame()
{
    if (!clock_ || !clock_->TakeWaking())
    {
        return;
    }
    display_frame_seconds_ = x11::SteadySeconds();
    BeginFrame();
    if (tick_)
    {
        tick_();
    }
    Pump();
    clock_->Advance();
}

void LinuxConnection::ChooseFile(const view::FileRequest &request, std::function<void(const std::string &)> picked)
{
    ChooseFiles(request, [picked = std::move(picked)](const std::vector<std::string> &paths) {
        picked(paths.empty() ? std::string() : paths.front());
    });
}

void LinuxConnection::ChooseFiles(const view::FileRequest                              &request,
                                  std::function<void(const std::vector<std::string> &)> picked)
{
    const bool zenity = OnPath("zenity");
    if (dialog_pid_ > 0 || (!zenity && !OnPath("kdialog")))
    {
        CallSoon([picked] { picked({}); });
        return;
    }
    // A folder is chosen by neither a save nor a pattern; several files are an open's alone.
    const bool               is_folder = request.choose_folder;
    const bool               is_list   = request.multiple && !request.save && !is_folder;
    std::vector<std::string> args;
    std::string              start = request.folder.empty() ? std::string() : request.folder + "/";
    if (request.save && !is_folder)
    {
        start += request.file_name;
    }
    std::string patterns;
    for (const auto &p : request.patterns)
    {
        if (!is_folder) // a folder has no extension to match
        {
            patterns += (patterns.empty() ? "" : " ") + p;
        }
    }
    if (zenity)
    {
        args = {"zenity", "--file-selection", "--title=" + request.title};
        if (is_folder)
        {
            args.emplace_back("--directory");
        }
        else if (request.save)
        {
            args.emplace_back("--save");
            args.emplace_back("--confirm-overwrite");
        }
        if (is_list)
        {
            args.emplace_back("--multiple");
            args.emplace_back("--separator=\n"); // one path to a line: zenity's own "|" may be in a name
        }
        if (!start.empty())
        {
            args.push_back("--filename=" + start);
        }
        if (!patterns.empty())
        {
            args.push_back("--file-filter=Files | " + patterns);
        }
    }
    else
    {
        args = {"kdialog", "--title", request.title,
                is_folder      ? "--getexistingdirectory"
                : request.save ? "--getsavefilename"
                               : "--getopenfilename",
                start.empty() ? std::string(".") : start};
        if (!patterns.empty())
        {
            args.push_back(patterns + "|Files");
        }
        if (is_list)
        {
            args.emplace_back("--multiple");
            args.emplace_back("--separate-output"); // one path to a line
        }
    }
    int fds[2];
    if (pipe(fds) != 0)
    {
        CallSoon([picked] { picked({}); });
        return;
    }
    const pid_t pid = fork();
    if (pid == 0)
    {
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        std::vector<char *> argv;
        for (auto &a : args)
        {
            argv.push_back(a.data());
        }
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    close(fds[1]);
    if (pid < 0)
    {
        close(fds[0]);
        CallSoon([picked] { picked({}); });
        return;
    }
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    dialog_pid_     = pid;
    dialog_fd_      = fds[0];
    dialog_output_  = {};
    dialog_is_list_ = is_list;
    dialog_picked_  = std::move(picked);
}

void LinuxConnection::PollDialog()
{
    if (dialog_pid_ <= 0)
    {
        return;
    }
    char buffer[512];
    for (;;)
    {
        const ssize_t n = read(dialog_fd_, buffer, sizeof(buffer));
        if (n > 0)
        {
            dialog_output_.append(buffer, static_cast<std::size_t>(n));
            continue;
        }
        if (n == 0)
        {
            break; // the dialog has closed its end: its answer is all here
        }
        return; // nothing more yet
    }
    close(dialog_fd_);
    int status = 0;
    waitpid(dialog_pid_, &status, 0);
    dialog_pid_      = -1;
    dialog_fd_       = -1;
    std::string path = dialog_output_;
    while (!path.empty() && (path.back() == '\n' || path.back() == '\r'))
    {
        path.pop_back();
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
    {
        path.clear(); // canceled, or no dialog after all
    }
    std::vector<std::string> paths;
    if (!dialog_is_list_)
    {
        if (!path.empty())
        {
            paths.push_back(path); // the one path, whole, as it always was
        }
    }
    else
    {
        // One path to a line, in the order the dialog gave them.
        for (std::size_t start = 0; start < path.size();)
        {
            std::size_t end = path.find('\n', start);
            end             = end == std::string::npos ? path.size() : end;
            if (end > start)
            {
                paths.push_back(path.substr(start, end - start));
            }
            start = end + 1;
        }
    }
    auto picked = std::move(dialog_picked_);
    picked(paths);
}

std::unique_ptr<view::Popup> LinuxSurface::OpenPopup(view::View &content, gfx::PointI at,
                                                     std::function<void(gfx::PointI)> pressed_outside, bool takes_mouse)
{
    if (released_)
    {
        return nullptr;
    }
    gfx::PointI screen = ToScreen(at);
    {
        // Kept whole on the screen: moved in from an edge it would cross.
        const int width  = static_cast<int>(std::lround(content.width() * scale_));
        const int height = static_cast<int>(std::lround(content.height() * scale_));
        const int right  = DisplayWidth(display_, DefaultScreen(display_));
        const int bottom = DisplayHeight(display_, DefaultScreen(display_));
        screen = {std::max(0, std::min(screen.x, right - width)), std::max(0, std::min(screen.y, bottom - height))};
    }
    XSetWindowAttributes attributes{};
    attributes.override_redirect = True; // no frame, no window manager between it and the screen
    attributes.event_mask        = ExposureMask | EnterWindowMask | LeaveWindowMask |
                                   (takes_mouse ? ButtonPressMask | ButtonReleaseMask | PointerMotionMask : 0);
    attributes.background_pixmap = 0;
    attributes.border_pixel      = 0;
    attributes.colormap          = connection_.ColormapFor(visual_);
    const auto width  = static_cast<unsigned>(std::max(1, static_cast<int>(std::lround(content.width() * scale_))));
    const auto height = static_cast<unsigned>(std::max(1, static_cast<int>(std::lround(content.height() * scale_))));
    const ::Window window = XCreateWindow(
        display_, DefaultRootWindow(display_), screen.x, screen.y, width, height, 0, depth_, InputOutput, visual_,
        CWOverrideRedirect | CWEventMask | CWBackPixmap | CWBorderPixel | CWColormap, &attributes);
    if (window == 0)
    {
        return nullptr;
    }
    XMapRaised(display_, window);
    XFlush(display_);
    auto popup = std::make_unique<LinuxPopup>(*this, connection_, window, visual_, depth_, content, scale_, screen,
                                              std::move(pressed_outside));
    popups_.push_back(popup.get());
    return popup;
}

/** The child window inside the host's editor: the surface as a child of the host's window, owning the connection it
    and its popups share. */
class LinuxChildWindow final : public ChildWindow
{
  public:
    /** The child window on a window already made, which it takes under the host's.
        @param connection  the connection, owned
        @param parent      the host's X window the window sits in
        @param window      the child's X window
        @param visual      the parent's visual
        @param depth       the parent's depth, in bits
        @param root        the root of the tree to show, which outlives the window
        @param scale       window pixels per design pixel */
    LinuxChildWindow(std::unique_ptr<LinuxConnection> connection, ::Window parent, ::Window window, Visual *visual,
                     int depth, view::View &root, float scale)
        : connection_(std::move(connection))
    {
        surface_ = std::make_unique<ChildSurface>(*connection_, window, visual, depth, root, scale);
        surface_->SetParent(parent);
        surface_->AcceptDrops();
    }

    /** The surface released, then the connection it draws on. */
    ~LinuxChildWindow() override
    {
        surface_.reset(); // before the connection it draws on
        connection_.reset();
    }

    /** Hands the connection to the host's loop, the frame callback on its timer.
        @return  true when the loop took the watch and the timer */
    bool Start()
    {
        return connection_->Start([this] {
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count();
            if (frame_ && surface_->gate().IsFrameCallbackDue(now))
            {
                frame_();
            }
        });
    }

    void SetScale(float scale) override
    {
        surface_->SetScale(scale);
    }

    void SetFrameCallback(std::function<void()> frame) override
    {
        frame_ = std::move(frame);
    }

    /** The frame callback on the blanks of the monitor the window is on, as the X server's Present extension reports
        them, where a product asks for the display's clock and there is one: a frame every `refresh_divisor`th blank,
        woken the request's lead before it (DisplayClockLinux.h, docs/window/frame-pacing.md). The rate divided is the
        one the monitor's mode names (RandR). Where the server has no Present, or the mode names no timing - Xvfb, whose
        Present answers from a timer of its own - the window stays on the loop's timer and says why.
        @param request  what the product asks for
        @return         what the window is paced on, and why where it fell back */
    FramePacingState SetFramePacing(const FrameRequest &request) override
    {
        return connection_->SetFramePacing(request, surface_->window());
    }

    /** What the window is pacing on: the display's clock, or the timer and the reason, as SetFramePacing answered or as
        the display under the window has since made it.
        @return  the pacing in force */
    FramePacingState FramePacingNow() const override
    {
        return connection_->FramePacingNow();
    }

    /** The refresh rate of the mode of the monitor the most of the window is on, as RandR names it, read afresh each
        time; asks nothing of the display's clock.
        @return  the rate, in hertz; 0 where nothing can say, as under Xvfb */
    double DisplayModeHertz() const override
    {
        return x11::ModeHertzUnder(connection_->display(), surface_->window());
    }

    /** The window drawn as `request` asks: on the GPU through EGL where the request names the back end and it makes
        one on this window, with the CPU raster and XPutImage otherwise (docs/window/gpu-drawing.md). The swap interval
        is 0, so a swap never waits for the display: the pacing is SetFramePacing's either way.
        @param request  what the product asks for; DrawingRequest{} for the CPU raster
        @return         what the window is drawing with, and why where it fell back */
    Redraw SetRedraw(const RedrawRequest &request) override
    {
        return surface_->SetRedraw(request);
    }

    /** What the window has painted: the surface's counts.
        @return  the counts */
    RedrawCounts RedrawCountsNow() const override
    {
        return surface_->RedrawCountsNow();
    }

    DrawingState SetDrawing(const DrawingRequest &request) override
    {
        return surface_->SetDrawing(request);
    }

    /** What the window is drawing with now, a lost GPU given up for the CPU raster included.
        @return  the drawing in force */
    DrawingState DrawingNow() const override
    {
        return surface_->DrawingNow();
    }

    /** Viewable: mapped, with every window above it mapped - a window manager unmaps a minimized top-level window,
        which leaves it unviewable. A round trip to the server a frame.
        @return  true when the window is viewable */
    bool Showing() const override
    {
        return surface_->Viewable();
    }

    /** Tracked from the display's own signals (MapNotify, UnmapNotify and VisibilityNotify on the window and the one
        it sits in), with a slow watch for the windows above; no round trip to the server here.
        @return  true when a person can see the window */
    bool IsVisibleOnScreen() const override
    {
        return surface_->gate().IsVisible();
    }

    void SetHiddenFrameInterval(int milliseconds) override
    {
        surface_->gate().SetHiddenFrameInterval(milliseconds);
    }

    void SetDrawsWhileHidden(bool does_draw) override
    {
        surface_->DrawWholeAgain(does_draw);
    }

    void TakeDropsFor(void *top_level) override
    {
        surface_->ProxyDropsFor(static_cast<::Window>(reinterpret_cast<std::uintptr_t>(top_level)));
    }

    /** Every raw key edge told to `raw_key`: the key presses the views are given too, and the key releases the window
        asks the server for only once it is asked for them, with everything let go at a FocusOut.
        @param raw_key  told of each edge, on the window's thread; empty to ask for no more */
    void SetRawKeyCallback(RawKeyCallback raw_key) override
    {
        surface_->TakeRawKeys(std::move(raw_key));
    }

  private:
    /** The child window's surface: the window resized to its raster, the keys it does not take passed up. */
    class ChildSurface final : public LinuxSurface
    {
      public:
        /** The constructor of LinuxSurface.
            @param connection  the connection the window is on, which outlives the surface
            @param window      the X window to draw in; destroyed with the surface
            @param visual      the window's visual
            @param depth       the window's depth, in bits
            @param root        the root of the view tree to draw, which outlives the surface
            @param scale       window pixels per design pixel */
        using LinuxSurface::LinuxSurface;

        /** LinuxSurface::TakeRawKeys, for the child window to hand its owner's callback to
            (ChildWindow::SetRawKeyCallback).
            @param raw_key  told of each raw key edge; empty for none */
        using LinuxSurface::TakeRawKeys;

        /** LinuxSurface::DrawingNow, for the child window's ChildWindow::DrawingNow.
            @return  the drawing in force */
        using LinuxSurface::DrawingNow;

        /** LinuxSurface::SetDrawing, for the child window's ChildWindow::SetDrawing: the child window's surface is the
            one a product asks to draw on the GPU, never a popup's.
            @param request  what the product asks for; DrawingRequest{} for the CPU raster
            @return         what the window is drawing with, and why where it fell back */
        using LinuxSurface::SetDrawing;

        /** LinuxSurface::SetRedraw, for the child window's ChildWindow::SetRedraw: the child window's surface is the
            one an app asks for a list, never a popup's.
            @param request  what the app asks for
            @return         what the window now does */
        using LinuxSurface::SetRedraw;

        /** LinuxSurface::RedrawCountsNow, for the child window's ChildWindow::RedrawCountsNow.
            @return  the counts */
        using LinuxSurface::RedrawCountsNow;

        /** The window drawn at a new scale and resized to its raster.
            @param scale  window pixels per design pixel */
        void SetScale(float scale)
        {
            scale_ = scale;
            ResizeRaster();
            XResizeWindow(display_, window_, static_cast<unsigned>(pixel_width_), static_cast<unsigned>(pixel_height_));
            DirtyWhole();
            XFlush(display_);
        }

        /** The opt-in to keep drawing while hidden set, and the whole window drawn again where it is on.
            @param does_draw  true to keep drawing while hidden */
        void DrawWholeAgain(bool does_draw)
        {
            gate_.SetDrawsWhileHidden(does_draw);
            if (does_draw)
            {
                DirtyWhole();
            }
        }

        /** Whether the window is mapped with every window above it mapped.
            @return  true when X reports it viewable */
        bool Viewable() const
        {
            XWindowAttributes attributes{};
            return XGetWindowAttributes(display_, window_, &attributes) != 0 && attributes.map_state == IsViewable;
        }

        /** The window a key no view took is handed on to, and the one whose mapping the visibility follows.
            @param parent  the host's X window the child sits in */
        void SetParent(::Window parent)
        {
            parent_        = parent;
            iconic_window_ = parent;
            connection_.WatchParent(parent, this);
            UpdateVisibility(); // a window made inside one that is not on screen starts hidden
        }

      protected:
        /** A key no view took handed to the window this one sits in - a host's editor, the Standalone's own window - as
            the server would have handed it had this window not asked for keys: X gives a key to the deepest window
            under the pointer that asks, so the parent's shortcuts, and Escape on the Standalone's dialog, would
            otherwise go dead while the pointer is over the panel. The Mac's child view hands such a key up its
            responder chain the same way. Sent with propagation, so it reaches the nearest ancestor that asks for keys;
            nothing once the surface is let go, which reaches nothing through its connection after.
            @param event  the key press, copied and addressed to the parent */
        void HandOnKey(XEvent &event) override
        {
            if (parent_ == 0 || released_)
            {
                return;
            }
            XEvent handed           = event;
            handed.xkey.window      = parent_;
            handed.xkey.subwindow   = 0;
            handed.xkey.same_screen = True;
            XSendEvent(display_, parent_, True, KeyPressMask, &handed);
            XFlush(display_);
        }

      private:
        ::Window parent_{0}; ///< the host's window the child sits in; 0 until SetParent
    };

    std::unique_ptr<LinuxConnection> connection_; ///< the connection, shared with the popups
    std::unique_ptr<ChildSurface>    surface_;    ///< the child's surface, dropped before the connection
    std::function<void()>            frame_;      ///< the frame callback; empty for none
};

namespace
{
/** `target` handed to the desktop's xdg-open, in a process of its own started from a child that leaves at once, so the
    host waits for nothing and keeps no child behind.
    @param target  a folder's path or a URL */
void OpenWithDesktop(std::string target)
{
    SpawnDesktopOpener("xdg-open", std::move(target)); // LocalFileOpening.h, which OpenLocalFile shares
}
} // namespace

void RevealInFileManager(const std::string &path)
{
    // As JUCE's File::revealToUser on Linux: the folder opened by the desktop's xdg-open.
    OpenWithDesktop(path);
}

void OpenInBrowser(const std::string &url)
{
    if (url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0)
    {
        OpenWithDesktop(url);
    }
}

bool OpenLocalFile(const std::filesystem::path &path)
{
    return OpenLocalFileWithXdgOpen(path);
}

float DisplayScaleOf(void *)
{
    // The desktop's scale, as the X resources carry it (Xft.dpi, which every desktop sets when it scales).
    Display *display = XOpenDisplay(nullptr);
    if (display == nullptr)
    {
        return 1.0f;
    }
    float       scale     = 1.0f;
    const char *resources = XResourceManagerString(display);
    if (resources != nullptr)
    {
        XrmInitialize();
        XrmDatabase database = XrmGetStringDatabase(resources);
        char       *type     = nullptr;
        XrmValue    value{};
        if (database != nullptr && XrmGetResource(database, "Xft.dpi", "Xft.Dpi", &type, &value) && value.addr)
        {
            const double dpi = std::atof(value.addr);
            if (dpi >= 48.0 && dpi <= 960.0)
            {
                scale = static_cast<float>(dpi / 96.0);
            }
        }
        if (database != nullptr)
        {
            XrmDestroyDatabase(database);
        }
    }
    XCloseDisplay(display);
    return scale;
}

std::unique_ptr<ChildWindow> CreateChildWindow(void *parent, view::View &root, int width, int height, float scale,
                                               std::unique_ptr<RunLoop> loop)
{
    const auto parent_window = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(parent));
    if (parent_window == 0 || !loop)
    {
        return nullptr;
    }
    Display *display = XOpenDisplay(nullptr);
    if (display == nullptr)
    {
        return nullptr;
    }
    XWindowAttributes parent_attributes{};
    if (XGetWindowAttributes(display, parent_window, &parent_attributes) == 0 ||
        !TakesBgra(parent_attributes.visual, parent_attributes.depth))
    {
        XCloseDisplay(display);
        return nullptr;
    }
    root.SetBounds({width, height});
    XSetWindowAttributes attributes{};
    attributes.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | EnterWindowMask |
                            LeaveWindowMask | StructureNotifyMask | KeyPressMask | FocusChangeMask |
                            VisibilityChangeMask;
    attributes.background_pixmap = 0; // nothing cleared before an expose: the raster covers every pixel
    attributes.border_pixel      = 0;
    const auto     pixel_width   = static_cast<unsigned>(std::max(1, static_cast<int>(std::lround(width * scale))));
    const auto     pixel_height  = static_cast<unsigned>(std::max(1, static_cast<int>(std::lround(height * scale))));
    const ::Window window =
        XCreateWindow(display, parent_window, 0, 0, pixel_width, pixel_height, 0, CopyFromParent, InputOutput,
                      CopyFromParent, CWEventMask | CWBackPixmap | CWBorderPixel, &attributes);
    if (window == 0)
    {
        XCloseDisplay(display);
        return nullptr;
    }
    XMapWindow(display, window);
    XFlush(display);
    auto connection = std::make_unique<LinuxConnection>(display, std::move(loop));
    auto child = std::make_unique<LinuxChildWindow>(std::move(connection), parent_window, window,
                                                    parent_attributes.visual, parent_attributes.depth, root, scale);
    if (!child->Start())
    {
        return nullptr;
    }
    return child;
}
} // namespace reckless::window
