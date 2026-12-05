#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

#include "FramePacing.h"
#include "Geometry.h"
#include "GpuDrawing.h"
#include "ProcessEnvironment.h"
#include "RawKey.h"
#include "Redraw.h"
#include "View.h"
#include "VisibilityGate.h"

namespace reckless::window
{
/**
    The event loop a child window runs on where it has none of its own. A Linux plug-in's window may not run a loop
    in the host's process: the host watches the window's connection to the display and calls back when it has events,
    and runs its timers (a VST3 host through its Linux::IRunLoop). On macOS and Windows the window's own toolkit
    delivers both, and no RunLoop is needed. Every callback runs on the host's UI thread.
*/
class RunLoop
{
  public:
    virtual ~RunLoop() = default;

    /** Calls `ready` whenever `fd` has something to read, until the loop is destroyed; false when the host refuses.
        @param fd     the descriptor to watch, owned by the caller
        @param ready  the callback, run on the host's UI thread
        @return       true when the host took the watch */
    virtual bool WatchFd(int fd, std::function<void()> ready) = 0;

    /** Calls `tick` every `milliseconds`, until the loop is destroyed; false when the host refuses.
        @param milliseconds  the period, in milliseconds
        @param tick          the callback, run on the host's UI thread
        @return              true when the host started the timer */
    virtual bool StartTimer(int milliseconds, std::function<void()> tick) = 0;

    /** `text` (UTF-8) held on the clipboard for the windows on this loop, by a loop that keeps it for them: an app's,
        whose connection to the display outlives every window it shows, so a copy made in a dialog stays on the
        clipboard after the dialog has gone. X11 keeps no clipboard of its own - the copying window's connection holds
        the text and answers each paste - so a loop that keeps none (a plug-in's host's, the default) leaves the copy
        to the window, which holds it while it lives.
        @param text  the text, UTF-8
        @return      true when the loop took it; false where the window is to hold it itself */
    virtual bool SetClipboardText(const std::string &text)
    {
        (void)text;
        return false;
    }
};

/**
    A panel shown in a window of the platform's own, written against no toolkit: a child window inside the window a
    host hands a plug-in's editor (an NSView on macOS, an HWND on Windows, an X11 window on Linux), the size of the
    panel's design times the scale it is shown at, drawing the root view's tree through Skia at the display's own
    pixel density whenever part of it was invalidated, and handing it the mouse through a view::MouseRouter. The
    window is the root's view::Host while it lives, and what it does for the tree comes only while it lives: a call a
    view deferred (Host::CallSoon) or a file dialog's answer (Host::ChooseFile) that would come after the window has
    gone never runs, and a dialog still up goes with the window. So does every popup opened over it, and theirs
    (Host::OpenPopup): each closes there and then, its handle left inert for its owner to drop whenever it likes - its
    destruction reaching nothing of the window - and its `closed_by_window` runs once the window is let go, on which
    a menu ends dismissed. So the views and the panel those callbacks hold, and the menus their popups show, may go
    with the window or after it, in any order. A frame callback, if set, runs on the window's thread for whatever
    moves on its own (a lamp, a meter), on the platform's own window timer - whose rate is the platform's and is not
    the display's, nor even steady on Windows (FramePacing.h, docs/window/frame-pacing.md). A product that needs
    uniform motion asks for the display's own clock instead (SetFramePacing).

    Sizes are the platform's: points on macOS, where the backing scale sets the pixels, and physical pixels on
    Windows and Linux, where the host tells the editor the display's scale and the window is the design size times
    it.
*/
class ChildWindow
{
  public:
    virtual ~ChildWindow() = default;

    /** The root drawn at `scale` window units per design pixel, the window resized to fit the root's bounds: what a
        window does when its root (a shell) takes a new size, at the same scale.
        @param scale  window units per design pixel: 1 is the design size, 0.5 to 2 for a shell's range */
    virtual void SetScale(float scale) = 0;

    /** Told by the app whenever its window enters or leaves full screen (RunApp does, from the window's own state), so
        a window that presents on the GPU can swap in step with the display while nothing composes it, and without
        waiting while the compositor does (docs/window/gpu-drawing.md, "Pacing, and the swap interval"). Nothing on a
        window with no GPU presenter to tell, which is the default; Windows' WGL presenter is the only one that acts on
        it so far.
        @param is_full_screen  whether the app's window is full screen */
    virtual void SetFullScreen(bool is_full_screen)
    {
        static_cast<void>(is_full_screen);
    }

    /** Runs `frame` once a frame until replaced or the window goes, on whatever the window is paced by
        (SetFramePacing): the platform's own window timer unless a product has asked for the display's clock. The
        platform timer's rate is not the display's and is not promised - it is about sixty a second on macOS and
        Linux and about thirty-seven a second on Windows, measured (docs/window/frame-pacing.md) - so a callback that
        has to move something at a steady rate reads the seconds since the last frame (view::FrameSteps) rather than
        counting frames.
        @param frame  the callback, run on the window's thread; empty for none */
    virtual void SetFrameCallback(std::function<void()> frame) = 0;

    /** The frame callback paced as `request` asks: a frame on every `refresh_divisor`th refresh of the display the
        window is on, so that each frame drawn is shown for exactly that many refresh periods, where the platform has
        a display clock to pace on - and the platform's own window timer, which is what every window here did before
        this existed, where it has not. The answer says which it is on and, where it fell back, why
        (FramePacing.h, docs/window/frame-pacing.md).

        **Nothing until it is asked.** A window whose owner has not called this reads no display clock, starts no
        thread and is paced exactly as it always was; `FrameRequest{}` asks for that, so a product may hand its
        request on unconditionally. Called again, the new request replaces the old, and calling it with
        `FrameRequest{}` puts the window back on the platform's timer. The order against SetFrameCallback does not
        matter: a window with no callback paces nothing and starts its clock once it is given one.

        Where the window is paced on the display's clock, the frame callback still runs on the window's own thread -
        the waiting is a thread of the window's own, which hands each frame to the window's loop - so nothing a
        callback touches moves to another thread, and a callback that outruns the display loses frames rather than
        letting them pile up. It also waits its turn behind the paints and timers already waiting on the window's
       thread, so a thread with more windows than a refresh has room for shares itself among them
        (docs/window/frame-pacing.md, "Several windows on one thread").

        The divisor is re-derived whenever the display changes under the window: a mode change, and the window being
        moved to a monitor with another rate. Where the new display has no rate to divide the window falls back and
        FramePacingNow says so.
        @param request  what the product asks for; `FrameRequest{}` for the platform's timer, which is the default
        @return         what the window is pacing on, and why where it fell back */
    virtual FramePacingState SetFramePacing(const FrameRequest &request)
    {
        return ChosenPacing(request, DisplayClockReading{}); // no clock here: the platform's timer, and the reason
    }

    /** What the window is pacing its frame callback on now: the answer SetFramePacing gave, unless the display has
        since stopped being one to divide - a panel whose refresh period will not hold still, or a move to a monitor
        whose rate nothing agrees on - in which case the window has gone back to the platform's timer and this says
        so. A product that reports or logs its pacing reads this rather than keeping SetFramePacing's answer.
        @return  the pacing in force */
    virtual FramePacingState FramePacingNow() const
    {
        return {};
    }

    /** The refresh rate of the mode of the display the window is on now, in hertz (ModeHertzOf): what a product that
        works its divisor out from the panel's rate reads, before it asks for anything and with nothing started. Windows
        gives a mode in whole hertz, so 59.94 Hz reads 59 or 60 and 143.98 Hz reads 143 or 144, as the driver names it,
        and macOS as its mode says. It is not the rate FramePacingState::display_hertz reports, which is the one being
        divided and moves as the compositor's readings do (docs/window/frame-pacing.md, "Choosing a divisor"). Asks the
        system each time, so read it as often as the display might have moved, about once a second, and not every frame.
        @return  the rate, in hertz; 0 where nothing can say, as on a platform with no display clock, or under Xvfb,
       whose one mode names no timing
     */
    virtual double DisplayModeHertz() const
    {
        return 0.0;
    }

    /** The window drawn as `request` asks: on the GPU - Skia's Ganesh on the platform's GPU API (GL on Windows, Metal
       on macOS), each frame presented - where the platform has a GPU path, the request names a back end
       (GpuDrawingRequest, which needs reckless_window_gpu linked) and a context can be made, and with the CPU raster it
       has always drawn with where not. The answer says which it is drawing with and, where it fell back, why
       (GpuDrawing.h, docs/window/gpu-drawing.md).

        **Nothing until it is asked.** A window whose owner has not called this makes no context, loads no GL and draws
        exactly as it always did; `DrawingRequest{}` asks for that, and calling it with `DrawingRequest{}` after the GPU
        puts the window back on the CPU raster. It may be called at any time, before the first frame or after: the
        window's whole picture is drawn again on whichever it ends up with.

        On the GPU the views draw into a canvas whose pixels are on the GPU, so a view that writes them by hand
        (`SkCanvas::accessTopLayerPixels`) is answered null there and draws another way; the frame callback, its pacing
        (SetFramePacing) and the views' paints are otherwise as they were. The window rebuilds its GPU surface as
        its size or scale changes - a resize, full screen, a move to a monitor of another DPI - and makes its context
        again if the GPU is lost (DrawingState::contexts_lost), going back to the CPU raster where it cannot.
        @param request  what the product asks for; `DrawingRequest{}` for the CPU raster, which is the default
        @return         what the window is drawing with, and why where it fell back */
    virtual DrawingState SetDrawing(const DrawingRequest &request)
    {
        // No GPU path here: the CPU raster, and the reason.
        return ChosenDrawing(request, IsGpuDrawingForcedOff(core::EnvironmentVariable(kGpuDrawingEnvironmentVariable)),
                             false);
    }

    /** What the window is drawing with now: the answer SetDrawing gave, unless the GPU has since been lost and could
        not be made again, in which case the window has gone back to the CPU raster and this says so. A product that
        reports or logs its drawing reads this rather than keeping SetDrawing's answer.
        @return  the drawing in force */
    virtual DrawingState DrawingNow() const
    {
        return {};
    }

    /** How the window keeps what its views ask to paint again (docs/window/redraw.md): one bounding rectangle, as it
        always did, or a short list of rectangles with each request cut to what shows of its view
        (RedrawRequest). **Nothing until it is asked**: a window whose owner never calls this paints as it always did,
        and `RedrawRequest{}` puts a window back. It may be called at any time; the window is painted whole once on a
        change. RECKLESS_REDRAW=bounding in the environment keeps the one rectangle whatever is asked, and
        RECKLESS_REDRAW_CHECK set to a number of frames gives `check_every` to a request for rectangles that gave none.

        **Where a window has no list yet** - on a platform whose surface has not taken it - the request is accepted, the
        window goes on painting one bounding rectangle, and the answer says so.
        @param request  what the owner asks for; `RedrawRequest{}` for the default
        @return         what the window now does */
    virtual Redraw SetRedraw(const RedrawRequest &request)
    {
        (void)request;
        return Redraw::kBoundingRectangle;
    }

    /** What the window has painted since it was made, kept in both modes so an owner measures before and after with
        the same numbers. All zero where the window does not count yet (a platform whose surface has not taken the list).
        @return  the counts */
    virtual RedrawCounts RedrawCountsNow() const
    {
        return {};
    }

    /** Whether the panel is on a screen a person can see: in a window that is shown and not minimized. What a panel
        tells its core once a frame (core::PanelWatch), so what runs only for someone looking stops when nobody is.
        @return  true when the window shows; the default, for a window with no way to know, is true */
    virtual bool Showing() const
    {
        return true;
    }

    /** Whether a person can see the window now, as the platform last said - tracked from its own signals, never asked
        of the system a frame: the window is not minimized, ordered in, mapped and not fully covered. **While it is not,
        the window draws nothing and asks for no frames** (docs/window/hidden-windows.md): its invalidations are
        remembered and drawn once, at once, as it shows again. A product reads this to skip work that only a person
        looking needs, such as meter ballistics; its input, audio and own timers are never affected.
        @return  true when the window is on a screen a person can see; the default, for a window with no way to know,
                 is what Showing() says */
    virtual bool IsVisibleOnScreen() const
    {
        return Showing();
    }

    /** How often the frame callback runs while the window is not visible. **By default never**: a callback that
       animates has nothing to animate for, and it is not run again until the window shows (the first frame after is at
       once). A product whose callback also carries work it cannot move may ask for a slow one, and what the callback
        invalidates meanwhile is remembered, not drawn. Nothing is drawn while hidden whatever is asked.
        @param milliseconds  0 for no frame callback while hidden (the default), else its period, held to at least
                             VisibilityGate::kHiddenWatchMilliseconds */
    virtual void SetHiddenFrameInterval(int milliseconds)
    {
        static_cast<void>(milliseconds);
    }

    /** Whether the window keeps drawing and being given frames while it is not visible, for a launch check or a capture
        that has to draw with nothing on a screen (a machine whose display is asleep or whose session is not lit shows
        nothing, and a window nobody can see is otherwise given no frames). **Default off.** While on, the visibility
        gate is bypassed for drawing and the frame callback on every platform; IsVisibleOnScreen still tells the truth.
        An app's launch check should set it (the app shell does for `--smoke`). Turning it on draws the whole window
        again. A window made while the environment variable `RECKLESS_DRAW_WHILE_HIDDEN` is `1` starts with it on
        (VisibilityGate::kDrawWhileHiddenEnvironmentVariable, read once, at creation): a separate host process cannot
        call into a plugin's own static copy of the toolkit, so a test host sets the variable for the plugin it
        loads. A call made after creation still wins.
        @param does_draw  true to keep drawing and having frames while hidden */
    virtual void SetDrawsWhileHidden(bool does_draw)
    {
        static_cast<void>(does_draw);
    }

    /** Files a desktop drags over `top_level` - the window this one sits in, which its owner hands this one the drops
        of: a Standalone's own window, never a host's - taken here as though dragged over this window. On Linux a drag
        source asks the top-level window under the pointer whether it takes files and never the windows inside it
        (XDND), so the top-level is marked as taking them with this window as its proxy; on macOS and Windows a drag
        reaches the view or the window under it, and nothing is done.
        @param top_level  the platform's native handle of the top-level window: an X11 window id on Linux, unused
                          elsewhere; owned by the caller */
    virtual void TakeDropsFor(void *top_level)
    {
        (void)top_level;
    }

    /** Keys no view takes handed on to `top_level`, the window this one sits in - a Standalone's own window, whose
        shortcuts they may be (AppPlatform::SetMenuBar). On Windows a key goes to the window with the focus alone, and
        this one holds the focus while a view has the keyboard, so each key down and character no view takes is sent
        to `top_level` (window/win/HandedKeys.h); on macOS a key no view takes goes up the responder chain to the
        window, and on Linux this window sends it to its parent, whatever is asked, and nothing is done. Nothing is
        handed on until this is called.
        @param top_level  the platform's native handle of the window this one sits in: an HWND on Windows, unused
                          elsewhere; owned by the caller; null to hand on none */
    virtual void HandOnKeysTo(void *top_level)
    {
        (void)top_level;
    }

    /** Every raw key edge the window receives told to `raw_key` - the key going down and the key let go as two
        events, auto-repeat marked as such, and the platform's own code for the key beside the toolkit's name for it
        (RawKey.h) - which the views' KeyPressed path carries none of. Nothing until this is called, and nothing
        after it is called with an empty callback: a window no one has asked takes the same events from the platform
        and delivers them the same way as one that was never asked, and the views see exactly what they always saw -
        `raw_key` is told of an edge, and cannot keep it from the views or change what they are given.

        Raw keys arrive while the window holds the platform's keyboard, which it does while a view of its tree holds
        the router's focus (view::Host::RequestKeyboardFocus): a tree whose root asks for the focus as it is shown
        receives them from then on. The edges of one key alternate, and a key still held as the window loses the
        keyboard is let go, so a set of held keys a consumer keeps from these events cannot be left holding a key
        down. Called again, the new callback replaces the old; the window holds it until it is replaced or the window
        goes, and never calls it afterwards.
        @param raw_key  told of each edge, on the window's thread; empty to ask for no more */
    virtual void SetRawKeyCallback(RawKeyCallback raw_key)
    {
        (void)raw_key;
    }
};

/** The scale of the display the window `parent` is on, where the platform sizes a plug-in's window in pixels: on
    Windows its DPI over 96 (1 where the host is not DPI aware, and Windows scales its whole window itself), on Linux
    the X resources' Xft.dpi over 96 (1 where none is set); 1 on macOS, which sizes windows in points.
    @param parent  the platform's native handle of the parent window: an NSView, an HWND or an X11 window id; owned by
                   the caller
    @return        the display's scale, 1 at 96 dpi and on macOS */
float DisplayScaleOf(void *parent);

/** A folder, `path` (UTF-8), shown in the platform's file manager as JUCE's File::revealToUser shows one: selected in a
    window of the folder it is in on macOS and on Windows, and opened itself with xdg-open on Linux.
    @param path  the folder's path, in UTF-8 */
void RevealInFileManager(const std::string &path);

/** A web page, `url` (UTF-8, http or https), opened in the person's default browser: through NSWorkspace on macOS, the
    shell's ShellExecute on Windows and xdg-open on Linux, in a process of its own that the caller never waits for. A
   URL of any other scheme is refused, so nothing a page hands over opens a file or a program (a file is
    OpenLocalFile's).
    @param url  the page's URL */
void OpenInBrowser(const std::string &url);

/** An installed file - a user guide, a license, a page of the product's own - opened in whatever the system opens it
    with: `xdg-open` on Linux (the same detached spawn as OpenInBrowser), the shell's ShellExecute on Windows and
    NSWorkspace on macOS. `path` is a filesystem path and nothing else: never parsed as a URL, never handed to a shell
   or split as a command line, so spaces and non-ASCII characters reach the handler intact, and a relative path is made
   absolute first. A path that does not exist, or is not a regular file (a folder, a device, a pipe), is refused before
   anything is spawned or asked of the shell, and so is one holding a NUL. OpenInBrowser is unchanged and still opens a
   web page only.

    **Security: pass only a path the product built itself.** The handler runs what the file's type says - an
    executable or a script is started, not shown - so the path must never come from a document, a message, the command
    line or free text the person typed. The refusal of a missing file guards a mistake, not an attacker.
    @param path  the file's path
    @return      true when the handler was started on the file (what it then does is its own); false for a refused
                 path, or where nothing could be started */
bool OpenLocalFile(const std::filesystem::path &path);

/** A child window of `parent` (the platform's native handle: an NSView, an HWND, an X11 window id) showing `root`,
    `width` x `height` design pixels at `scale`; null when the platform has none or the parent is unusable. `root`
    outlives the window. `loop` is the host's event loop on Linux, where it is required, and unused elsewhere; the
    window owns it and destroys it first, so no callback reaches a window that has gone.
    @param parent  the platform's native handle of the parent window: an NSView, an HWND or an X11 window id; owned by
                   the caller, who keeps it alive for the window's life
    @param root    the view tree the window shows; must outlive the window
    @param width   the content's width, in design pixels
    @param height  the content's height, in design pixels
    @param scale   the scale from design pixels to the window's pixels
    @param loop    the host's event loop, required on Linux and unused elsewhere; the window takes ownership
    @return        the window, or nullptr when the platform has none or the parent is unusable */
std::unique_ptr<ChildWindow> CreateChildWindow(void *parent, view::View &root, int width, int height, float scale,
                                               std::unique_ptr<RunLoop> loop = nullptr);
} // namespace reckless::window
