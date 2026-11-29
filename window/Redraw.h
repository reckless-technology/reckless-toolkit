#pragma once

#include <cstdint>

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
};

/** What a window has painted since it was made: for an app's own log, its tests and its measurements. */
struct RedrawCounts
{
    std::uint64_t frames{0};         ///< paints that drew anything
    std::uint64_t rectangles{0};     ///< rectangles painted, over all those frames
    std::uint64_t pixels{0};         ///< window pixels painted, over all those frames
    std::uint64_t checked_frames{0}; ///< frames at which the views' requests were checked
    std::uint64_t unasked_frames{0}; ///< of those, the frames in which a pixel had changed that nobody asked for
    gfx::RectI    last_unasked;      ///< the bounding box of such pixels, the last time there were any
};
} // namespace reckless::window
