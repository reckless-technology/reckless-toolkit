# Painting only what changed: a list of rectangles

A window keeps every repaint request of a frame as **one bounding rectangle**, and a request is not cut to what shows
of its view. An app whose small, far-apart views change every frame (a clock at the top, a moving line in the middle,
meters along the bottom) then repaints most of its window though only a small part changed. And a view that asks for
its rectangle whether or not any of it is visible, scrolled out of sight, dirties the views that are showing.

This is the rule, the shared paint and the checks that fix both. **No window changes with this piece**: a window that
never asks behaves exactly as today (one bounding rectangle, no request cut, the same pixels and the same calls), and
the window surfaces take the list in later pieces. Here are the parts a surface is built from, each with no platform in
it, and the tests that hold them.

| Part | Where | What it is |
|---|---|---|
| `window::DirtyRegion` | `window/DirtyRegion.h` | the list: one bounding rectangle, or at most 16 |
| `window::PaintRectangles` | `window/RegionPaint.h` | the root painted once for each rectangle of the list |
| `window::Redraw`, `RedrawRequest`, `RedrawCounts` | `window/Redraw.h` | what an app will ask of a window, and what the window counts |
| `window::RetainedPicture` | `window/RetainedPicture.h` | a window with no window, for suites |
| `view::Host::DoesClipInvalidations` | `view/View.h` | whether `View::Repaint` cuts a request to what shows |

`Redraw.h` only declares the request and the counts; `ChildWindow::SetRedraw` arrives with the surfaces.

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
the bounding box of the last such pixels. The counts are meant to be kept in both modes, so an app measures before and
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

## What is held where

| Claim | Test |
|---|---|
| One rectangle is what a window always kept | `tests/test_dirty_region.cpp` |
| The list covers every request; near rectangles join and far ones do not; the limit holds by the cheapest pair | `tests/test_dirty_region.cpp` |
| A request is cut to what shows, only where the host says so; a zoom answers as its host | `tests/test_dirty_region.cpp` |
| The list paints its rectangles and nothing else, at four scales | `skia/tests/test_retained_picture.cpp` |
| The check finds a view that asks for too little | `skia/tests/test_retained_picture.cpp` |

The first three are in the view suite, which builds with no window on every platform; the last two are Skia's.
