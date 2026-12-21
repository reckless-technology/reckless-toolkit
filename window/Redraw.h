#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>

#include "Geometry.h"

namespace reckless::window
{
/** How a window keeps what it has been asked to paint again (docs/window/redraw.md). */
enum class Redraw
{
    kBoundingRectangle, ///< one rectangle round every request of a frame: what every window did before this existed
    kRectangles,        ///< a short list of rectangles (DirtyRegion), each request cut to what shows of its view
};

/** What an app asks of a window's redraw. The default asks for what a window has always done. */
struct RedrawRequest
{
    Redraw redraw{Redraw::kBoundingRectangle}; ///< how the window keeps what is to be painted again
    /** Every how many painted frames the views' requests are checked against two whole paints; 0 for never. */
    int check_every{0};
    /** At those checks, how far a pixel the window moved (View::MovePixels) may lie from a whole paint's, in levels of
        255 on any channel, and not be counted (RedrawCounts::moved_unlike_frames): 0 holds a moved frame to the whole
        paint byte for byte. An antialiased edge painted under a clip that cuts it is a few levels off (redraw.md,
        "What is not promised"): the app that moves pixels says what it allows. */
    int moved_levels_allowed{0};
};

/** What a window has painted since it was made: for an app's own log, its tests and its measurements. */
struct RedrawCounts
{
    std::uint64_t frames{0};         ///< paints that drew anything
    std::uint64_t rectangles{0};     ///< rectangles painted, over all those frames
    std::uint64_t pixels{0};         ///< window pixels painted, over all those frames
    std::uint64_t checked_frames{0}; ///< frames at which the views' requests were checked
    std::uint64_t unasked_frames{0}; ///< of those, the frames in which a pixel had changed that nobody asked for
    gfx::RectI    last_unasked; ///< the bounding box of such pixels, in the root's pixels, the last time there were any
    std::uint64_t asked{0};     ///< requests to paint again handed to the window's check while it was on
    std::uint64_t most_asked{0};       ///< the most requests the check has held for one check (RedrawCheck::kMostAsked)
    std::uint64_t asked_overflows{0};  ///< times the check dropped its requests because it held kMostAsked
    std::uint64_t whole_presents{0};   ///< GPU presents that copied the whole surface, where the window tells its
                                       ///< presenter what changed (Linux today; window/PartialPresent.h)
    std::uint64_t partial_presents{0}; ///< GPU presents that copied only what changed since the back buffer was shown
    int largest_back_buffer_age{0};    ///< the oldest back buffer a partial present was drawn on, in presents ago
    std::uint64_t shared_memory_frames{0}; ///< frames put on screen from shared memory (Linux; zero elsewhere)
    std::uint64_t completion_waits{0};     ///< frames that had to wait for the X server to read the last (Linux)
    std::uint64_t one_copy_frames{0};      ///< frames put on the window in one copy from the frame's pixmap (Linux)
    std::uint64_t moves{0};        ///< frames whose kept pixels were moved rather than painted (View::MovePixels)
    std::uint64_t moved_pixels{0}; ///< the surface's pixels moved, over all those frames
    std::uint64_t moved_checked_frames{0}; ///< checks at which pixels moved since the last were held to a whole paint
    std::uint64_t moved_unlike_frames{0};  ///< of those, the checks at which a moved pixel was unlike the whole paint's
                                           ///< by more than RedrawRequest::moved_levels_allowed
    int           moved_most_levels{0};    ///< the most a moved pixel has been unlike a whole paint's, in levels of 255
    gfx::RectI    last_moved_unlike; ///< the bounding box of the pixels unlike, in the root's pixels, the last time
};

/** The environment variable that keeps every window on one bounding rectangle whatever its owner asks, as
    RECKLESS_GPU_DRAWING=off turns the GPU off: for a person whose window misdraws, and for comparing the two with
    nothing rebuilt. Set to `bounding` it has that effect; any other value, and none, leaves it to the request. */
inline constexpr const char *kRedrawEnvironmentVariable = "RECKLESS_REDRAW";

/** The environment variable that sets `check_every` for a window that asked for rectangles and gave none: a number of
    painted frames, 1 or more. Anything else, and none, leaves the request as it is. */
inline constexpr const char *kRedrawCheckEnvironmentVariable = "RECKLESS_REDRAW_CHECK";

/** What a window does with `request` once the environment has had its say.
    @param request      what the owner asked for
    @param redraw_word  the value of RECKLESS_REDRAW, as core::EnvironmentVariable reads it; empty where it is not set
    @param check_word   the value of RECKLESS_REDRAW_CHECK, likewise
    @return             `request`, with the list turned off where the first says `bounding`, and `check_every` taken
   from the second where the request asks for rectangles and gives none */
inline RedrawRequest ChosenRedraw(RedrawRequest request, const std::optional<std::string> &redraw_word,
                                  const std::optional<std::string> &check_word)
{
    if (redraw_word == std::optional<std::string>("bounding"))
    {
        request.redraw = Redraw::kBoundingRectangle;
    }
    if (request.redraw == Redraw::kRectangles && request.check_every <= 0 && check_word.has_value())
    {
        int         every = 0;
        const char *end   = check_word->data() + check_word->size();
        const auto  done  = std::from_chars(check_word->data(), end, every);
        if (done.ec == std::errc{} && done.ptr == end && every >= 1)
        {
            request.check_every = every;
        }
    }
    request.check_every          = request.check_every < 0 ? 0 : request.check_every;
    request.moved_levels_allowed = request.moved_levels_allowed < 0 ? 0 : request.moved_levels_allowed;
    return request;
}
} // namespace reckless::window
