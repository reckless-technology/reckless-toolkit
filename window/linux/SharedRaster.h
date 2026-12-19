// The CPU raster of an X window kept in a MIT-SHM segment, which the X server reads in place when the window puts it
// on screen (XShmPutImage), where the other way (XPutImage) copies every put down the connection. Linux only; see
// docs/window/shared-memory.md.
#pragma once

#include <sys/ipc.h>
#include <sys/shm.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "ProcessEnvironment.h"

// Xlib before its extensions, which need its types; and after the headers above, since it defines macros.
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>

namespace reckless::window
{
/** The environment variable that keeps every window on XPutImage, for comparing the two with nothing rebuilt and for a
    person whose server misdraws the shared one. Set to `off` it has that effect; any other value, and none, leaves the
    window to use shared memory wherever the server can read it. */
inline constexpr const char *kSharedMemoryEnvironmentVariable = "RECKLESS_X_SHM";

/** Whether the environment's word turns shared memory off.
    @param word  the value of RECKLESS_X_SHM, as core::EnvironmentVariable reads it; empty where it is not set
    @return      true for `off` */
inline bool IsSharedMemoryForcedOff(const std::optional<std::string> &word)
{
    return word == std::optional<std::string>("off");
}

/** Whether an X display name is one of this machine's own (a Unix socket: ":0", "unix:0", or an abstract socket's
    "/..."), which is the one kind of display that can read a segment of this machine's memory. A named host, even this
    one's, is left to XPutImage: a server somewhere else would attach whatever segment has the same number.
    @param name  the display's name, DisplayString's; may be null
    @return      true if the server is on this machine's own socket */
inline bool IsLocalDisplayName(const char *name)
{
    if (name == nullptr)
    {
        return false;
    }
    const std::string text(name);
    return text.rfind(':', 0) == 0 || text.rfind("unix:", 0) == 0 || text.rfind('/', 0) == 0;
}

/** A raster's pixels in a segment of shared memory the X server has attached, and the XImage that puts them.

    The segment is the window's one raster, so nothing else in the window changes: Skia draws into Pixels(). The server
    reads the segment when it reaches a put in its queue, not when the put is sent, so the window **waits for the
    completion event of the last put before it draws into the segment again** (WaitForCompletion): one segment, not two,
    because the window draws only what changed into a raster that still holds the last frame, and a second segment would
    be a copy of it to keep up. The wait is a no-op in the ordinary case, since the event has been read long before the
    next frame.

    Not thread-safe; one display connection's thread. */
class SharedRaster
{
  public:
    /** A raster with no segment: Create makes one. */
    SharedRaster() = default;

    /** Not copyable: the segment is one connection's. */
    SharedRaster(const SharedRaster &) = delete;

    /** Not copyable: the segment is one connection's.
        @return  nothing */
    SharedRaster &operator=(const SharedRaster &) = delete;

    /** The segment let go of (Destroy). */
    ~SharedRaster()
    {
        Destroy();
    }

    /** A segment of `width` by `height` 32-bit pixels made, attached to the server and wrapped in an XImage; everything
        a failure made is undone and nothing is said. The attach is made with the X error caught, since a server that
        cannot read the segment (another machine, another user) answers it with an error and not with a refusal.
        @param display  the connection the window is on
        @param visual   the window's visual
        @param depth    the window's depth, in bits
        @param width    the raster's width, in pixels, 1 or more
        @param height   the raster's height, in pixels, 1 or more
        @param does_hide_from_server  true, for a test alone, to give the server a segment number that is not the
                                      segment's, as a server that cannot read it is refused the real one
        @return         true if the pixels are now in a segment the server reads in place; false leaves the window to
                        XPutImage */
    bool Create(Display *display, Visual *visual, int depth, int width, int height, bool does_hide_from_server = false)
    {
        Destroy();
        if (IsSharedMemoryForcedOff(core::EnvironmentVariable(kSharedMemoryEnvironmentVariable)) ||
            !IsLocalDisplayName(DisplayString(display)))
        {
            return false;
        }
        int  major = 0, minor = 0, opcode = 0, first_event = 0, first_error = 0;
        Bool has_pixmaps = False;
        if (!XQueryExtension(display, "MIT-SHM", &opcode, &first_event, &first_error) ||
            !XShmQueryVersion(display, &major, &minor, &has_pixmaps))
        {
            return false;
        }
        const std::size_t row_bytes = static_cast<std::size_t>(width) * 4u;
        const std::size_t bytes     = row_bytes * static_cast<std::size_t>(height);
        info_.shmid                 = shmget(IPC_PRIVATE, bytes, IPC_CREAT | 0600);
        if (info_.shmid < 0)
        {
            return false;
        }
        void *address = shmat(info_.shmid, nullptr, 0);
        if (address == reinterpret_cast<void *>(-1))
        {
            shmctl(info_.shmid, IPC_RMID, nullptr);
            info_.shmid = -1;
            return false;
        }
        info_.shmaddr  = static_cast<char *>(address);
        info_.readOnly = True;
        display_       = display;
        completion_    = first_event + ShmCompletion;
        // The segment is zeroed when it is made, as the vector it replaces was.
        if (!Attach(does_hide_from_server))
        {
            shmdt(info_.shmaddr);
            shmctl(info_.shmid, IPC_RMID, nullptr);
            info_    = XShmSegmentInfo{};
            display_ = nullptr;
            return false;
        }
        // Both ends have it: the segment goes when the last of them does, so a crash leaves nothing behind.
        shmctl(info_.shmid, IPC_RMID, nullptr);
        image_ = XShmCreateImage(display, visual, static_cast<unsigned>(depth), ZPixmap, info_.shmaddr, &info_,
                                 static_cast<unsigned>(width), static_cast<unsigned>(height));
        if (image_ == nullptr)
        {
            Destroy();
            return false;
        }
        image_->byte_order = LSBFirst; // the raster's bytes as they lie, whatever the server's order
        row_bytes_         = static_cast<std::size_t>(image_->bytes_per_line);
        return true;
    }

    /** The segment let go of: the server's attachment waited for and ended, then ours; nothing if there is none. Waits
        for the last put first, so the server never reads memory that is gone. */
    void Destroy()
    {
        if (display_ == nullptr)
        {
            return;
        }
        WaitForCompletion();
        if (image_ != nullptr)
        {
            image_->data = nullptr; // the segment is not Xlib's to free
            XDestroyImage(image_);
            image_ = nullptr;
        }
        XShmDetach(display_, &info_);
        XSync(display_, False); // the server has let go before the segment is detached here
        shmdt(info_.shmaddr);
        info_           = XShmSegmentInfo{};
        display_        = nullptr;
        is_put_pending_ = false;
    }

    /** Whether the raster is in a segment.
        @return  true after a Create that answered true, until Destroy */
    bool IsActive() const noexcept
    {
        return image_ != nullptr;
    }

    /** The segment's pixels, B, G, R, A in memory, a row after a row.
        @return  the first pixel; null where there is no segment */
    std::uint32_t *Pixels() const noexcept
    {
        return info_.shmaddr == nullptr ? nullptr : reinterpret_cast<std::uint32_t *>(info_.shmaddr);
    }

    /** The distance from one row to the next, in bytes.
        @return  bytes a row */
    std::size_t RowBytes() const noexcept
    {
        return row_bytes_;
    }

    /** A part of the raster put in `target` at the same place, by the server reading the segment. Asks for the
        completion event only on the last put of a frame: the server takes requests in order, so the last one's event
        says it has read them all.
        @param target       the drawable to put in: the window's frame pixmap (FramePixmap.h), or the window itself
        @param context      a graphics context of the window's screen and depth
        @param area_x       the part's left, in pixels
        @param area_y       the part's top, in pixels
        @param area_width   the part's width, in pixels
        @param area_height  the part's height, in pixels
        @param is_last      true for the last put of the frame, which is sent with the event */
    void Put(Drawable target, GC context, int area_x, int area_y, int area_width, int area_height, bool is_last)
    {
        XShmPutImage(display_, target, context, image_, area_x, area_y, area_x, area_y,
                     static_cast<unsigned>(area_width), static_cast<unsigned>(area_height), is_last ? True : False);
        if (is_last)
        {
            is_put_pending_ = true;
        }
    }

    /** Whether the server has yet to say it has read the last put.
        @return  true between the last put of a frame and its completion event */
    bool IsPutPending() const noexcept
    {
        return is_put_pending_;
    }

    /** Whether `event` is the completion of a put of this segment.
        @param event  an event read from the connection
        @return       true if it is; Completed() is then to be called */
    bool IsCompletion(const XEvent &event) const noexcept
    {
        return display_ != nullptr && event.type == completion_ &&
               reinterpret_cast<const XShmCompletionEvent &>(event).shmseg == info_.shmseg;
    }

    /** The server's word that it has read the last put, heard in the event loop. */
    void Completed() noexcept
    {
        is_put_pending_ = false;
    }

    /** Waits, reading the connection, until the server has read the last put; returns at once if it already has. The
        events of every other kind stay queued for the loop.
        @return  true if it had to wait: the completion had not yet been read */
    bool WaitForCompletion()
    {
        if (!is_put_pending_ || display_ == nullptr)
        {
            return false;
        }
        XEvent event;
        XIfEvent(display_, &event, &MatchesCompletion, reinterpret_cast<XPointer>(this));
        is_put_pending_ = false;
        return true;
    }

  private:
    /** XIfEvent's test: the completion of this raster's segment.
        @param event      an event in the queue
        @param argument   the SharedRaster
        @return           True for its completion */
    static Bool MatchesCompletion(Display *, XEvent *event, XPointer argument)
    {
        return reinterpret_cast<const SharedRaster *>(argument)->IsCompletion(*event) ? True : False;
    }

    /** The error handler's record of a refusal of the attach. */
    static inline bool is_attach_refused_ = false;

    /** The handler in place before the attach's, to pass every other error to. */
    static inline XErrorHandler previous_handler_ = nullptr;

    /** The attach's error handler: notes an error and passes the rest on.
        @param display  the connection
        @param error    the error
        @return         whatever the previous handler answers, or 0 for the attach's own */
    static int CatchAttachError(Display *display, XErrorEvent *error)
    {
        if (error->request_code == attach_opcode_)
        {
            is_attach_refused_ = true;
            return 0;
        }
        return previous_handler_ != nullptr ? previous_handler_(display, error) : 0;
    }

    static inline int attach_opcode_ = -1; ///< MIT-SHM's major opcode, which the attach's error carries

    /** The server asked to attach the segment, with the error it may answer caught and the handler put back.
        @param does_hide  true to name a segment that does not exist, for a test of the refusal
        @return           true if the server attached it */
    bool Attach(bool does_hide)
    {
        int first_event = 0, first_error = 0, opcode = 0;
        XQueryExtension(display_, "MIT-SHM", &opcode, &first_event, &first_error);
        XSync(display_, False); // earlier errors go to the handler that was there for them
        attach_opcode_     = opcode;
        is_attach_refused_ = false;
        previous_handler_  = XSetErrorHandler(&CatchAttachError);
        const int real_id  = info_.shmid;
        if (does_hide)
        {
            info_.shmid = real_id ^ 0x3fffffff; // no segment of this machine's has this number
        }
        const Status attached = XShmAttach(display_, &info_);
        info_.shmid           = real_id;
        XSync(display_, False);
        XSetErrorHandler(previous_handler_);
        previous_handler_ = nullptr;
        return attached != 0 && !is_attach_refused_;
    }

    Display        *display_{nullptr};      ///< the connection; null while there is no segment
    XShmSegmentInfo info_{};                ///< the segment's id and address, and the server's id for it
    XImage         *image_{nullptr};        ///< the XImage on the segment, which XShmPutImage reads
    std::size_t     row_bytes_{0};          ///< bytes a row
    int             completion_{0};         ///< the event type of a completion
    bool            is_put_pending_{false}; ///< a put was sent with the event, and its completion is not yet read
};
} // namespace reckless::window
