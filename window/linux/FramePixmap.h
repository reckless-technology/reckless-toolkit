// A frame of an X window's CPU raster assembled off screen in a pixmap and put on the window by one copy, so that
// nothing that reads the window - a compositor above all - can see part of a frame. Linux only; see
// docs/window/shared-memory.md, "One copy a frame".
#pragma once

#include <optional>
#include <span>
#include <string>
#include <vector>

#include "Geometry.h"
#include "ProcessEnvironment.h"

// Xlib after the headers above, since it defines macros.
#include <X11/Xlib.h>
#include <X11/Xproto.h>
#include <X11/Xutil.h>

namespace reckless::window
{
/** The environment variable that puts each rectangle of a frame straight on the window, as the window did before the
    frame was copied whole: for comparing the two with nothing rebuilt. Set to `off` it has that effect; any other
    value, and none, leaves the window to copy each frame in one request. */
inline constexpr const char *kFrameCopyEnvironmentVariable = "RECKLESS_X_FRAME_COPY";

/** Whether the environment's word turns the one copy a frame off.
    @param word  the value of RECKLESS_X_FRAME_COPY, as core::EnvironmentVariable reads it; empty where it is not set
    @return      true for `off` */
inline bool IsFrameCopyForcedOff(const std::optional<std::string> &word)
{
    return word == std::optional<std::string>("off");
}

/** A pixmap the size of the window's raster, which a frame's rectangles are put into, and one XCopyArea, clipped to
    those rectangles, that puts the frame on the window.

    Why: the X server runs one request at a time, but it may run another client's requests between two of a window's,
    and it does where a frame's puts take it longer than its slice of time; a compositor that composites then shows the
    rectangles already put from this frame and the rest from the last one - a tear, along the edge between two of the
    frame's rectangles, wherever a view that moves as one is drawn as several. One copy is one request: the window
    holds the last frame or this one, never a mixture. The pixmap holds the whole window's last frame too, so a part it
    already has costs nothing to copy again.

    Not thread-safe; one display connection's thread. */
class FramePixmap
{
  public:
    /** No pixmap until Create. */
    FramePixmap() = default;

    /** The pixmap let go of, as Destroy does. */
    ~FramePixmap()
    {
        Destroy();
    }

    FramePixmap(const FramePixmap &)            = delete;
    FramePixmap &operator=(const FramePixmap &) = delete;

    /** The pixmap made for `window` at `width` by `height`, and its copy's graphics context; any made before let go
        first. The server's refusal (BadAlloc, where it has no room for it) is caught and answered false, and the
        window then puts each rectangle on itself as it did before.
        @param display  the connection
        @param window   the window the pixmap is for, whose screen and depth it shares
        @param depth    the window's depth, in bits
        @param width    the raster's width, in pixels, 1 or more
        @param height   the raster's height, in pixels, 1 or more
        @return         true if a frame is now put into the pixmap and copied; false leaves the window as it was */
    bool Create(Display *display, ::Window window, int depth, int width, int height)
    {
        Destroy();
        if (IsFrameCopyForcedOff(core::EnvironmentVariable(kFrameCopyEnvironmentVariable)))
        {
            return false;
        }
        XSync(display, False); // earlier errors go to the handler that was there for them
        is_refused_       = false;
        previous_handler_ = XSetErrorHandler(&CatchCreateError);
        const Pixmap made = XCreatePixmap(display, window, static_cast<unsigned>(width), static_cast<unsigned>(height),
                                          static_cast<unsigned>(depth));
        XGCValues    values{};
        values.graphics_exposures = False; // a copy from a pixmap has nothing to expose: no NoExpose event a frame
        const GC copy             = XCreateGC(display, made, GCGraphicsExposures, &values);
        XSync(display, False);
        if (is_refused_)
        {
            // Whichever of the two the server did make is freed under the same handler: the other's id names nothing.
            XFreeGC(display, copy);
            XFreePixmap(display, made);
            XSync(display, False);
        }
        XSetErrorHandler(previous_handler_);
        previous_handler_ = nullptr;
        if (is_refused_)
        {
            return false;
        }
        display_ = display;
        pixmap_  = made;
        copy_    = copy;
        return true;
    }

    /** The pixmap and its graphics context let go of; nothing if there are none. */
    void Destroy()
    {
        if (display_ == nullptr)
        {
            return;
        }
        if (copy_ != nullptr)
        {
            XFreeGC(display_, copy_);
        }
        if (pixmap_ != 0)
        {
            XFreePixmap(display_, pixmap_);
        }
        copy_    = nullptr;
        pixmap_  = 0;
        display_ = nullptr;
    }

    /** Whether a frame is put into the pixmap and copied.
        @return  true after a Create that answered true, until Destroy */
    bool IsActive() const noexcept
    {
        return pixmap_ != 0;
    }

    /** Where a frame's rectangles are to be put: the pixmap, or the window itself where there is none.
        @param window  the window
        @return        the drawable to put into */
    Drawable Target(::Window window) const noexcept
    {
        return IsActive() ? pixmap_ : window;
    }

    /** The frame's rectangles copied from the pixmap to the window in one request: an XCopyArea of their bounding box,
        clipped to them, so that the window's pixels outside them are not touched and its damage is theirs alone.
        @param window  the window
        @param parts   the rectangles put into the pixmap this frame, in window pixels, cut to the window; none copies
                       nothing */
    void Show(::Window window, std::span<const gfx::RectI> parts)
    {
        if (!IsActive() || parts.empty())
        {
            return;
        }
        clip_.clear();
        gfx::RectI bounds;
        for (const gfx::RectI &part : parts)
        {
            if (part.IsEmpty())
            {
                continue;
            }
            clip_.push_back(XRectangle{static_cast<short>(part.x()), static_cast<short>(part.y()),
                                       static_cast<unsigned short>(part.width()),
                                       static_cast<unsigned short>(part.height())});
            bounds = bounds.Union(part);
        }
        if (clip_.empty())
        {
            return;
        }
        XSetClipRectangles(display_, copy_, 0, 0, clip_.data(), static_cast<int>(clip_.size()), Unsorted);
        XCopyArea(display_, pixmap_, window, copy_, bounds.x(), bounds.y(), static_cast<unsigned>(bounds.width()),
                  static_cast<unsigned>(bounds.height()), bounds.x(), bounds.y());
    }

  private:
    /** The handler in place before the pixmap's, to pass every other error to. */
    static inline XErrorHandler previous_handler_ = nullptr;

    /** The server's refusal of the pixmap, noted by its error handler. */
    static inline bool is_refused_ = false;

    /** The pixmap's error handler: notes a refusal of the pixmap or its graphics context and passes the rest on.
        @param display  the connection
        @param error    the error
        @return         whatever the previous handler answers, or 0 for the pixmap's own */
    static int CatchCreateError(Display *display, XErrorEvent *error)
    {
        if (error->request_code == X_CreatePixmap || error->request_code == X_CreateGC ||
            error->request_code == X_FreePixmap || error->request_code == X_FreeGC)
        {
            is_refused_ = true;
            return 0;
        }
        return previous_handler_ != nullptr ? previous_handler_(display, error) : 0;
    }

    Display                *display_{nullptr}; ///< the connection; null while there is no pixmap
    Pixmap                  pixmap_{0};        ///< the frame off screen, the raster's size; 0 for none
    GC                      copy_{nullptr};    ///< the copy's graphics context, clipped to each frame's rectangles
    std::vector<XRectangle> clip_;             ///< the frame's rectangles as the clip is given them, kept for reuse
};
} // namespace reckless::window
