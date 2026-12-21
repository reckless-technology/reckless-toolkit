# Painting only what changed: a list of rectangles

A window keeps every repaint request of a frame as **one bounding rectangle**, and a request is not cut to what shows
of its view. An app whose small, far-apart views change every frame (a clock at the top, a moving line in the middle,
meters along the bottom) then repaints most of its window though only a small part changed. And a view that asks for
its rectangle whether or not any of it is visible, scrolled out of sight, dirties the views that are showing.

This is the rule, the shared paint and the checks that fix both. **A window that never asks behaves exactly as
before** (one bounding rectangle, no request cut, the same pixels and the same calls). The window surfaces take the list
one platform at a time: **Linux, Windows and macOS have it** (below). The parts a surface is built from have no
platform in them, and the tests that hold them run on every platform.

| Part | Where | What it is |
|---|---|---|
| `window::DirtyRegion` | `window/DirtyRegion.h` | the list: one bounding rectangle, or at most 16 |
| `window::PaintRectangles` | `window/RegionPaint.h` | the root painted once for each rectangle of the list |
| `window::Redraw`, `RedrawRequest`, `RedrawCounts` | `window/Redraw.h` | what an app will ask of a window, and what the window counts |
| `window::RetainedPicture` | `window/RetainedPicture.h` | a window with no window, for suites |
| `window::RedrawCheck` | `window/RedrawCheck.h` | a window's own check of the views' requests, every few painted frames |
| `view::Host::DoesClipInvalidations` | `view/View.h` | whether `View::Repaint` cuts a request to what shows |
| `view::View::MovePixels`, `view::Host::MovePixels` | `view/View.h` | a view's word that what it drew has moved, and the host's half ([below](#moving-kept-pixels)) |
| `window::PixelMove`, `PendingPixelMove` | `window/PixelMove.h` | that move in a surface's pixels, the pixels moved in place, and what is painted after |

`Redraw.h` declares the request and the counts for every platform; `ChildWindow::SetRedraw` and `RedrawCountsNow` are in
`window/Window.h`.

## The list

`window::DirtyRegion` holds either one bounding rectangle (a limit of 1, exactly what a window has always kept) or a
list of at most `kMostRectangles` (16). It is made as `VisibilityGate` is: no platform, clock or handle in it. Its
units are those of the surface that keeps it, and its bounds, the window's area, are set before anything is added.

- **With one rectangle**, `Add` is a union, uncut, and `Take` cuts the rectangle to the bounds.
- **With a list**, `Add(area)` cuts the area to the bounds and ends if nothing is left; ends if a rectangle already
  contains it; removes every rectangle it contains and appends it; **joins** any two rectangles whose bounding box
  covers at most `kJoinSlack` (4096) pixels more than the two do, the first such pair in list order, until none is
  left; and **holds the limit** by joining the pair whose box wastes the fewest pixels, then joining again.
  `Take` returns the list cut to the bounds and empties it.

The slack is an **area**, not a distance: two slivers eight pixels apart join, and a strip at each edge of a wide
window do not, however few pixels the gap is. Both constants are named, tested and not an app's to set. Two rectangles
that cross without either rule holding stay two, and the part they share is painted twice, which is safe.

## Painting the list

`PaintRectangles(surface, root, scale, rectangles, clears_first)` paints the root once for each rectangle, clipped to
it and at the surface's scale. The rectangle's pixels are `DevicePixels(rectangle, scale)`: the rectangle scaled and
**rounded out**, so a pixel the rectangle touches at all is painted. The clip is on whole device pixels, so it has no
antialiased edge to blend with what was there. A root whose corners show through (a popup's) asks for `clears_first`,
and each rectangle is cleared to transparent before it is painted.

Painting a rectangle twice, or two that overlap, is safe: a paint clipped to a rectangle draws, inside it, what a paint
of the whole tree draws there, starting from the root's own ground, and blends nothing onto what the last frame left.

## A request cut to what shows

`View::Repaint(area)` moves the area into the root's coordinates and calls its host's `Invalidate`. Where the host
answers true to `DoesClipInvalidations()` (false for every host unless a window is asked for a list), the area is
instead moved up through each parent's coordinates and cut to that parent's local bounds, and **nothing is asked if
nothing is left**. The tree clips every child to its bounds as it paints, so nothing of a view is on the screen outside
a parent's bounds. The area is **not cut to the view's own bounds**: a view may ask for pixels round itself that its
parent draws. Where the host answers false, `Repaint` is what it was, to the pixel. `view::ZoomView` answers what its
own host answers, so the tree inside a zoom is cut, and its scaled request is cut again through the zoom's parents.

## The request and the counts

`RedrawRequest` asks for `Redraw::kBoundingRectangle` (the default, what every window did) or `Redraw::kRectangles`,
and for a check every `check_every` painted frames (0 for never). `RedrawCounts` is what a window has painted: frames,
rectangles, pixels, the frames checked and, of those, the frames in which a pixel changed that nobody asked for, with
the bounding box of the last such pixels. While the check is on it also counts the requests handed to it (`asked`), the
most it held for one check (`most_asked`) and the times it dropped them at its bound (`asked_overflows`), which is
what the bound below is measured from. The counts are meant to be kept in both modes, so an app measures before and
after with the same numbers.

## The two promises, and the check of each

**A view asks for every pixel whose look it changes.** A view that does not leaves something stale, and one rectangle
round every request has been hiding it, since most frames repainted most of the window anyway. It is checked exactly
without looking at a window's raster: paint the whole tree into an image, later paint it whole again, and every pixel
that differs must lie inside a rectangle some view asked for in between. Both are whole paints under the same clip, so
any difference is a real change of look. `RetainedPicture::UnaskedChanges()` is that check.

**The window paints every pixel of every rectangle of its list and no pixel outside them.** It is checked with a
sentinel: a raster filled with a color no view draws, the list painted, no sentinel left inside a rectangle (at scales
of 1, 1.25, 1.5 and 2, where a clip is most likely to leave a seam) and nothing but sentinel outside.

`RetainedPicture` is a window with no window: an image of a root at a scale, painted only where it is asked
(`Invalidate`, `Paint`, which returns that paint's counts). A suite's host forwards `Invalidate` to it and answers
`DoesClipInvalidations` true; after each step of a scene the suite calls `UnaskedChanges()` and expects it empty. Every
request since the last call is kept exactly until it is called, so call it after each step.

### What is not promised

That the window's raster equals a whole paint byte for byte. A CPU raster does not draw an antialiased shape to the
same bytes under a clip that cuts the shape as it does whole, by a few levels of 255. That is already true of the one
bounding rectangle today, and a pixel is always drawn afresh from the root's ground, so nothing accumulates. What is
held is that a tree of plain rectangles on whole pixels is the same bytes either way.

## Asking for it

`ChildWindow::SetRedraw(request)` is made as `SetFramePacing` and `SetDrawing` are: a request whose default asks for what
a window has always done, and an answer that says what is now in force.

- **Nothing until it is asked.** A window whose owner never calls it keeps one bounding rectangle and cuts no request.
  `SetRedraw({})` puts a window back. It may be called at any time; the window is painted whole once on a change.
- **`RedrawCountsNow()`** is what the window has painted since it was made: frames, rectangles and pixels, and the
  check's counts. They are kept in both modes, so an app measures before and after with the same numbers.
- **`RECKLESS_REDRAW=bounding`** in the environment keeps every window on one rectangle whatever it asks, as
  `RECKLESS_GPU_DRAWING=off` turns the GPU off: for a person whose window misdraws, and for comparing the two with
  nothing rebuilt. **`RECKLESS_REDRAW_CHECK=<n>`** gives `check_every` to a window that asked for rectangles and gave
  none. Both are read by `window::ChosenRedraw` (`window/Redraw.h`), apart from any window.
- **Popups keep one rectangle.** They are small, short-lived and their own surfaces.
- **Where a platform has no list yet** the request is accepted, the answer is
  `kBoundingRectangle` and the counts are zero.

## Linux

`LinuxSurface` keeps a `DirtyRegion` of window pixels where it kept one rectangle. A request is
`region_.Add(ToPixels(area))`; the paint takes the list, turns each rectangle into the design pixels that cover it,
paints them with `PaintRectangles`, and puts each on the screen with one `XPutImage`, then one `XFlush`. An `Expose` is
added to the list as a rectangle, as it was added to the one rectangle. Wherever the surface painted the whole window
(a resize, a new scale, a move to or from GPU drawing, a show after hiding, a lost GPU) the list is set whole. A hidden
window is unchanged: requests are remembered, and the window is drawn whole as it shows. On the GPU the same list is
painted into the kept surface and handed to the presenter as the frame's change, which copies only what its back
buffer lacks where EGL says the buffer's age and the whole surface where it does not
([gpu-drawing.md](gpu-drawing.md#presenting-only-what-changed)). While the window keeps a list its host
answers true to `DoesClipInvalidations()`, so requests are cut to what shows.

A window that has not asked paints the same pixels as it did at whole-pixel scales, and the same rectangle. At a
fractional scale, where the old clip rounded a design rectangle to the nearest device pixel, the rectangle is now
rounded out, so an edge pixel the window put on the screen is now one it painted.

### One paint a frame

A Linux window paints **at most once a frame**, however many batches of X events arrive in it. The frame is the
window's own pacing: the display clock's frame where the window is on it, and the loop's 16 ms tick where it is not.
The connection counts the frames (`LinuxConnection::BeginFrame`) and each surface remembers the frame it last painted
in (`LinuxSurface::PaintOnceIn`); a request made after a surface's paint in a frame stays in its list and is painted at
the next frame, together with the frame's own change.

**Why.** The connection paints after every batch of events it reads, and at the frame. Before this, each of those was a
paint: a change made between frames - a product's own timer stepping its views - was painted by the next batch (a
blank's report from the display's clock, the server's word that it has read a shared-memory put, a GPU swap's notice)
or, on the display's clock, by the loop's tick, and the frame's own change was painted again at the frame. A consumer
measured 116 to 122 paints a second on a 60 Hz display, on the CPU raster and the GPU alike (issue 206). The batches
alone never doubled a paint: one that changes nothing finds nothing to paint.

**What it keeps.**

- **A window with nothing to paint in a frame paints at once.** The first paint a frame takes is whichever batch
  first finds something to paint, so an expose, a map, a resize or a press on a window that is not changing every
  frame is painted at the batch that brings it, as before, and never waits for a frame that may not come.
- **A change held for a frame is never lost.** It stays in the list and the next frame paints it. Off the display's
  clock the loop's tick always comes; on it, a clock that has fallen silent for `window::kDisplayLinkSilentSeconds`
  hands the frames back to the tick (`window::DoesLoopTickBeginAFrame`).
- **Both presenters, and every surface.** The limit is on the paint, before the CPU raster's put or the GPU's present,
  and each surface - the child window and each popup - keeps its own.

**What it costs.** A press, a key or an expose that arrives after a window has painted in the frame waits for the next
frame: on the order of a frame's wait while the window is changing every frame, and nothing while it is not. At 60
frames a second the wait for the paint is up to 16.7 ms, half that on average. Whether the person sees it later
depends on the lead (`FrameRequest::lead_microseconds`): a frame led far enough to be finished before its blank is
shown at that blank, as an immediate paint would have been; a frame woken at the blank, as with no lead, is shown one
refresh after it, so a press held for it shows a refresh later than an immediate paint would. The suite measures the
wait in frames (`RedrawWindow.AnExposeOrAPressAfterAFramesPaintIsPaintedAtTheNextFrameAndNotLost`, against
`RedrawWindow.AnIdleWindowPaintsAnExposeAndAPressAtTheBatchThatBringsThem`), and the paints a frame
(`RedrawWindow.AWindowChangingEveryFramePaintsOnceAFrameWhateverBatchesOfEventsArriveBetween`: two a frame before this,
one after). Under Xvfb the display's clock names no rate, so those run on the loop's tick; the rule for the clock is the
same counter, and `OnePaintAFrame` in `tests/test_frame_pacing.cpp` holds which tick begins a frame.

## Windows

The Windows surface keeps a `DirtyRegion` of window pixels beside the update region Windows keeps. A request is
`region_.Add(pixels)` and `InvalidateRect`, as before. In `WM_PAINT` the list is taken, with `rcPaint`, the bounding box
of the update region, added to it first wherever the list's bounds do not hold it: damage from the system, or a part
someone else invalidated, is painted with the list and never lost. Each rectangle is turned into the design pixels that
cover it and painted with `PaintRectangles`, and the raster is handed to `SetDIBitsToDevice` as before, whose clip, the
paint's own, holds it to the update region. Wherever the surface invalidated the whole window (a new scale or size, a
move to or from GPU drawing, a lost GPU, a show after hiding, `SetDrawsWhileHidden` turned on, a change of `SetRedraw`)
the list is set whole. A hidden window is unchanged: a request is kept in the list and nothing is invalidated, and the
window is drawn whole as it shows. On the GPU the list is painted into the kept surface and the whole surface is
presented, as before. While the window keeps a list its host answers true to `DoesClipInvalidations()`.

**A window that has not asked consults no list**: it paints `rcPaint` and invalidates what it always did. As on Linux,
the rectangle is now painted by the shared `PaintRectangles`, which rounds it out: the same pixels at whole-pixel
scales, and at a fractional scale an edge pixel of `rcPaint` that the old clip, rounding to the nearest device pixel,
left holding the last frame is now painted. The counts are kept either way: a frame is a `WM_PAINT` that painted
anything, and its pixels those of the rectangles painted, cut to the window.

## Moving kept pixels

A view that scrolls - a timeline's lanes gliding under a playhead that stands still - changes every pixel it covers
each frame, and a list of rectangles does not help it: the lanes are one rectangle, painted whole. Yet most of what it
draws in a frame is what it drew in the last, a few pixels along. **`View::MovePixels(area, offset)`** says so: what
the view drew in `area` (its own coordinates) has moved by `offset` (its own pixels), and the window moves the pixels it
kept instead of painting them, and paints only what came in.

```cpp
if (lanes.MovePixels(lanes.LocalBounds(), {-step, 0.0f}))
{
    lanes.Repaint(playhead_column);                       // what stands still inside the view: where it stands
    lanes.Repaint(playhead_column.Translated(-step, 0));  // and where its last pixels went
}
else
{
    lanes.Repaint(); // declined: paint as before
}
```

**It declines by default, and a decline does nothing.** `View::MovePixels` asks its host (`view::Host::MovePixels`),
whose default answers false; the caller then paints the area, as it would have. A window takes it only where its
product asked it to keep a list (`SetRedraw({Redraw::kRectangles})`) and it draws on the CPU raster where it can be
seen. **Linux's CPU raster is the one surface that moves pixels.** A window not asked, a popup, a window drawing on the
GPU (whose kept surface is not moved), a hidden one, macOS and Windows all decline, and the views paint exactly as they
did: the same pixels, the same calls to the X server.

**What the view's half does.** The area is cut to the view's own bounds (which clip all it draws), then up through each
parent's, as a request is ([above](#a-request-cut-to-what-shows)); nothing that shows, and it declines. Where the host
takes it, every view painted after the caller - its later siblings, and each parent's later siblings - that crosses
the area is asked for where it stands and for where its pixels went (its rectangle moved by the offset, cut to the
area): it does not move, and the window moved its last frame's pixels with the rest. A `view::ZoomView` hands its
content's move on scaled to its own pixels, unrounded, as its own move, so an interface zoom between the window and
the mover is crossed as a request is. What the caller must do itself:

- **What stands still inside it** (a playhead, a name pinned to its left edge, a hover tag): ask for it where it stands
  and where its last pixels went, after the call, as above. The toolkit cannot know what a view draws still.
- **What a parent draws over its children** (`PaintOverChildren`) across the area: the same.
- **What lies under it moves with it**: the window moves pixels, not a view's drawing, so a view that does not cover its
  area moves its parent's ground too.

**What the window does**, in its own pixels (`window::PixelMoveOf`):

- **The offset must be a whole number of the window's pixels**, to within a sixty-fourth (`kWholePixelSlack`: two
  thirds of a design pixel at 1.5 is a pixel only to a float's rounding), or it declines. A view at an interface zoom
  of 150 moves by two of its pixels to move three of the window's.
- **The area is cut inward to whole pixels** (`PixelMove::area`). At a fractional scale a view's edge falls inside a
  pixel it shares with what is round it, a blend of the two: that pixel is not moved, which would carry the blend into
  the view, but painted. What is painted after the move is every pixel the area touches (`PixelMove::touched`, rounded
  out) that the move does not fill (`PixelsToPaintAfter`): the strip that came in and those edge pixels.
- **One area a frame** (`PendingPixelMove`): a second call for the same area before the window paints adds its offset;
  a call for another area declines.
- **What was already owed inside the area is owed again where it went** (`DirtyRegion::Move`): each rectangle of the
  list is kept where it is and its part inside the area is added again moved by the offset, cut to the area. A request
  made before the move and one made after it are both covered.
- **The move is recorded at the call and made in the paint.** The pixels are moved in the raster after the wait for the
  X server to have read the last frame - the shared raster may not be written before
  ([shared-memory.md](shared-memory.md)) - and before the list is painted over them; the moved area is put on the
  screen with the frame's rectangles, through the frame pixmap, in the one copy (`FramePixmap.h`). A row at a time,
  each a `memmove`, the rows taken in the order that reads each before it is written over.
- **A paint the window makes whole for its own reasons** (a resize, a new scale, a show, a change of drawing or of
  `SetRedraw`) lets an owed move go: every pixel it would have moved is painted.
- **The counts**: `moves` (frames whose pixels were moved) and `moved_pixels` (the pixels the moves filled). A moved
  frame's `pixels` are those painted, not those moved.

### The guard: the window's own check

A moved frame is held to a whole paint by the window's own check ([below](#the-windows-own-check)), which an app turns
on while it is driven by hand or under Xvfb (`check_every`, or `RECKLESS_REDRAW_CHECK`). The move is handed to it as a
request for every pixel it touched (`RedrawCheck::Moved`), so the change of look it carries is not reported as
unasked; and at each check the window's raster, after its frame, is compared in every area moved since the last check
with the whole paint the check makes, channel by channel. A pixel further off than `RedrawRequest::moved_levels_allowed`
(0 by default: byte for byte) is counted (`moved_unlike_frames`, `last_moved_unlike` in design pixels) and said on
standard error once a second at most; the most any pixel was off, allowed or not, is kept (`moved_most_levels`), which
is what an app measures its allowance from. A caller that forgets something standing still, or a sibling the rule
missed, shows there as a smear of tens of levels. `RetainedPicture` moves its image as a window does (forward
`view::Host::MovePixels` to `RetainedPicture::MovePixels`) and paints a whole picture to compare with
(`WholePaint`), so a suite holds the same thing with no window.

### What is the same bytes, and what is not

**A moved frame of plain rectangles is a whole paint's bytes**, at whole and fractional scales and interface zooms,
the rectangles' edges on whole pixels or inside them: the suites hold every moved frame to a whole paint byte for byte,
left and right, with views standing over the area and inside it, with requests pending at the move, two moves in one
frame and a resize after.

**Skia does not draw an antialiased curve to the same bytes at two places a whole pixel apart**, so no move of one can
be: the pixels moved are exactly the last frame's, and a whole paint of the moved state draws the curve another way.
Two whole paints of the suite's lanes with a round mark of 5 design pixels on each clip, the second scrolled a whole
number of window pixels, compared shifted (measured 2026-12-20 on Linux, Skia's prebuilt raster): no pixel off at a
scale of 1; up to 6 levels at 1.25, 3 at 1.5 and 5 at 2, on 3 to 14 pixels; and **up to 96 levels on 75 to 384
pixels** under an interface zoom of 1.5, anywhere in the area, not only at its edges. An app that moves curves sets
its allowance from what its own content measures, and paints the view whole when it comes to rest.

**A paint under a clip one pixel from a view's edge that falls inside a pixel**, where an edge drawn inside the view
(a playhead) crosses that pixel row, draws the pixel where they cross a level off a whole paint's ([What is not
promised](#what-is-not-promised)). It is not the move's: a plain request for a one-pixel band there does the same, with
no move (measured at 1.5, and at 1.25 under a zoom of 1.5, 2026-12-20). The move paints such a band at each edge of its
area that falls inside a pixel, every moved frame, so where a view's top or bottom falls inside a pixel and something
standing crosses it, that pixel stays a level off while the view moves.

## The window's own check

Where `check_every` is not 0, on the CPU raster only, every that many painted frames the surface paints the whole tree
into a second raster, compares it with the one it made at the last check, and holds every changed pixel to the
rectangles asked for in between. A frame painted whole for the window's own reasons starts again: the first check after
it only keeps a raster. A pixel nobody asked for is counted (`unasked_frames`, `last_unasked`, in design pixels) and said
on standard error with its rectangle, once a second at most. It costs a whole paint each time and is off unless asked: for
running a real program by hand or under Xvfb while it is driven. It is `window::RedrawCheck` (`window/RedrawCheck.h`),
one for every surface: the surface hands it each request and a call after each frame it paints on the CPU raster, and
starts it again wherever it sets its list whole.

The requests it keeps are bounded (`RedrawCheck::kMostAsked`, 4,096): a window that is asked but does not paint, hidden
or minimized, would otherwise grow the list for as long as its views ask, about 60 a second for each changing view. A
request past the bound drops them all and starts the check again, as a whole paint does, so the next check only keeps a
raster and no pixel is reported unasked across the gap. The number is a placeholder, still to be measured from a busy
playing view, as requests per second times the longest gap worth checking across: with the check on, the window's
counts give the requests (`asked`), the most held between two checks (`most_asked`) and the drops at the bound
(`asked_overflows`), and an app that logs them once a second gives the rate.

## macOS

`MacSurface` keeps a `DirtyRegion` in the root's coordinates, in design pixels: the view is in points, which are design
pixels times the window's scale, and the raster is in backing pixels, so the list is converted to raster pixels only by
`PaintRectangles`, which rounds each rectangle out. A request is `region_.Add(area)` and `setNeedsDisplayInRect:`, as the
request alone was. A window that has not asked keeps no list: nothing is added, and `drawRect:` paints the rectangle it is
handed exactly as it did, with the counts kept.

**`drawRect:` takes the list only where the list is all that was asked for.** The surface takes the list (cut to the
root) and paints it with `PaintRectangles` if, and only if, all three hold: the raster is not one made just now (a new
raster holds nothing), the list is not empty, and the rectangle AppKit handed over, rounded out to design pixels, lies
inside the bounding box of the list grown by one pixel. Otherwise that rectangle is painted whole, as it always was. So
damage from the system (a window uncovered, a resize, a rectangle another part of the program marked) is painted in full,
and a rectangle larger than the list's reach is never left with what the last frame held. The image is then drawn into
the context clipped to the rectangle AppKit handed over, as before: the raster outside the list still holds the last
frame, which is current, because no view asked for anything there. Wherever the surface asked AppKit to draw the whole view
for its own reasons (a new scale, a show after hiding, `SetDrawsWhileHidden` turned on, a return from the GPU, a change
of `SetRedraw`) the list is set whole, and the check's baseline is given up. A hidden window keeps what is asked in the
list and is drawn whole as it shows.

**The Metal surface** keeps the same list in place of its one dirty rectangle, paints it into the kept GPU surface with
`PaintRectangles`, and presents the whole surface, as it did. While a window has not asked, the GPU path is the code it
was: one rectangle, clipped as before. The counts are the rectangles painted into the surface, not the presents.

**The counts** are kept in both modes, in raster pixels (design pixels times the window's scale times the backing
scale): a frame is a paint of anything; its rectangles are those painted (one, the rectangle AppKit handed over, when
the window has not asked), and its pixels the rectangles cut to the raster.

**The window's own check** is the shared `window::RedrawCheck` (`window/RedrawCheck.h`), one for the macOS surface: it is
handed each request, in raster pixels at the backing scale the window has when it is asked, and a call after each frame
painted on the CPU raster; it is started again wherever the surface sets its list whole, and on a new raster. It keeps
the requests since the last check under the bound every surface shares (`RedrawCheck::kMostAsked`, above), so a hidden
window with the check on collects them until it shows or the bound starts the check again.

### The copy to the view, and what is not done about it

The paint into the raster is cut to the list, but the copy of the raster into the view's backing store is AppKit's and
CoreGraphics', and it covers all of the rectangle AppKit handed `drawRect:`. The issue's first step was to measure
whether that copy is a large part of the main thread's time, and whether `getRectsBeingDrawn:count:` gives rectangles
smaller than the one `drawRect:` is handed.

A probe made before this was built, a standalone AppKit program that is not toolkit code (a 1280 by 800 point window on
a 2x display of an M1 Pro laptop, macOS 27.2, 2026-11-29, a layer-backed view), found that AppKit hands `drawRect:` one
rectangle, the bounding union of the rectangles marked, and that `getRectsBeingDrawn:count:` returns that same one, so
clipping the copy to it gains nothing; and that the main thread's time per frame was about 1.1 ms whether 1 percent or
all of the view was drawn, because the accelerated context queues the image and Core Animation copies it on its own
queue. So the clip is built, and **left off**: `kDoesClipToRectsBeingDrawn` in `window/mac/WindowMac.mm`, set by the
compile definition `RECKLESS_MAC_CLIPS_TO_RECTS_BEING_DRAWN=1`, for a window that asked for rectangles only, which clips
the context to `getRectsBeingDrawn:count:`'s rectangles in place of the one it is handed. A measurement of a toolkit
window decides whether it stays.

**Measured** (`RedrawWindowMacMeasure.TheMainThreadsTimePerFrameForTwoFarApartViews`, run by hand with
`RECKLESS_MEASURE_REDRAW_SHARE=1`): a 1280 by 800 point window on a 2x display, two 40 by 20 views at opposite corners
changed every frame on the display's clock (120 Hz), ten seconds a run, the main thread's CPU time (`thread_info`) per
frame, with each build of `kDoesClipToRectsBeingDrawn` run twice in alternation. On an M1 Pro laptop, macOS 27.2,
2026-12-06 (the machine's load average was 18 to 28 throughout, from other work):

| The window | Clip off | Clip on |
|---|---|---|
| asking for rectangles (6,400 pixels painted a frame) | 585 and 591 µs a frame: **7.0 %** of the main thread | 585 and 588 µs: **7.0 %** |
| not asking (the whole raster, 3,931,200 pixels, a frame) | 2,476 and 2,473 µs: 29.7 % | 2,462 and 2,477 µs: 29.5 to 29.7 % |

So the clip changes nothing measurable, as the probe found: it stays **off**. Asking for rectangles cuts the main thread's
time a frame by more than four times, from about 2.5 ms to 0.59 ms, and what is left is no longer the copy of a
whole raster. No default changes, and nothing here is a finding for [gpu-drawing.md](gpu-drawing.md).

## What is held where

| Claim | Test |
|---|---|
| One rectangle is what a window always kept | `tests/test_dirty_region.cpp` |
| The list covers every request; near rectangles join and far ones do not; the limit holds by the cheapest pair | `tests/test_dirty_region.cpp` |
| A request is cut to what shows, only where the host says so; a zoom answers as its host | `tests/test_dirty_region.cpp` |
| The list paints its rectangles and nothing else, at four scales | `skia/tests/test_retained_picture.cpp` |
| The check finds a view that asks for too little | `skia/tests/test_retained_picture.cpp` |
| The window's own check counts a change nobody asked for, in design pixels at whole and fractional scales; keeps requests between its checks; a whole paint starts it again; counts every request, the most held for one check and the drops at the bound | `skia/tests/test_redraw_check.cpp` |
| The list moved with the pixels: a request inside the area owed again where it went, one outside untouched, one across the edge kept and its inner part moved | `tests/test_move_pixels.cpp` |
| A move cut to what shows, declined by default and by a host that declines, by a hidden view or one in no tree; the views painted after the mover asked for where they stand and where their pixels went; through a zoom, scaled and unrounded | `tests/test_move_pixels.cpp` |
| A move in a surface's pixels: declined for a fraction of a pixel or an area that covers none whole, cut inward at a fractional scale with its half pixels painted, moved in place every way, one area a frame | `skia/tests/test_pixel_move.cpp` |
| A moved picture is a whole paint's bytes, left and right, at four scales and two interface zooms, with a view over it, a playhead in it, requests pending and two moves in a frame; the strip that came in is painted; each decline changes nothing | `skia/tests/test_pixel_move.cpp` |
| The check counts a move as asked for, holds the moved areas to a whole paint within the levels allowed, keeps them between checks and lets them go with a whole paint | `skia/tests/test_redraw_check.cpp` |
| Linux: a moved frame read back off the server is a whole paint's bytes, left and right, at whole and fractional scales and zooms, with requests pending and across a resize; a window not asked declines; the own check holds each moved frame and counts one that smears | `skia/tests/test_redraw_window.cpp` |
| Linux: a window on the GPU declines a move, and one on the CPU raster takes it | `skia/tests/test_gpu_window.cpp` (on llvmpipe) |
| A window not asked paints one bounding rectangle, and what a whole paint draws | `skia/tests/test_redraw_window.cpp` |
| A window asked paints the two views; `SetRedraw({})` and the environment's `bounding` put it back | `skia/tests/test_redraw_window.cpp` |
| An `Expose` paints that strip; a show paints the whole window once | `skia/tests/test_redraw_window.cpp` |
| The window's own check counts a view that asks for too little, and keeps requests between its checks | `skia/tests/test_redraw_window.cpp` |
| Windows: a window not asked paints one bounding rectangle; one asked paints the two views, and `SetRedraw({})` and `bounding` put it back; a part invalidated from outside the list is painted, that strip and no more; a window minimized, changed and restored is painted whole; the window's own check counts and keeps requests | `skia/tests/test_redraw_window_win.cpp` |
| macOS: the same rows (a window not asked; one asked paints two rectangles; the environment's `bounding`; a strip of damage; a rectangle beyond the list painted whole; hidden, changed and shown painted whole once; the own check counts and keeps requests), on a view with no window, `drawRect:` called as AppKit calls it, and again in a window on the display | `skia/tests/test_redraw_window_mac.mm` |
| What the environment says of a request | `tests/test_dirty_region.cpp` |

The `DirtyRegion`, cut and environment rows are in the view suite, which builds with no window on every platform;
`RetainedPicture`'s and `RedrawCheck`'s are Skia's, with no window; the window's are Linux's, under Xvfb, Windows', on a
window of the suite's own (where nothing is painted at all, a window station that shows nothing, they skip), and macOS's,
whose `RedrawWindowMacOffscreen` suite opens no window and runs with the suites that open none, while its
`RedrawWindowMacOnScreen` suite is the same rows in a window on the display and runs with the window suites.
