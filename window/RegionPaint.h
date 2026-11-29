#pragma once

#include <span>

#include "include/core/SkCanvas.h"
#include "include/core/SkRect.h"
#include "include/core/SkSurface.h"

#include "Geometry.h"
#include "SkiaCanvas.h"
#include "View.h"

namespace reckless::window
{
/** The pixels of a surface that a rectangle of the root covers: the rectangle scaled and rounded out, so that a pixel
    the rectangle touches at all is inside it. This is what PaintRectangles paints, and so what a request is owed.
    @param design  the rectangle, in the root's coordinates, in pixels
    @param scale   surface pixels to a pixel of the root
    @return        the rectangle, in the surface's pixels */
inline gfx::RectI DevicePixels(gfx::RectI design, float scale)
{
    return gfx::RectF{static_cast<float>(design.x()) * scale, static_cast<float>(design.y()) * scale,
                      static_cast<float>(design.width()) * scale, static_cast<float>(design.height()) * scale}
        .SmallestIntegerContainer();
}

/**
    `root` painted into `surface` once for each of `rectangles`, clipped to it (not antialiased) and at `scale`. It is
    the block each window surface carries, in one place. A rectangle is painted whole: every pixel of DevicePixels() of
    it, and none outside.

    **Painting a rectangle twice, or two that overlap, is safe**: a paint clipped to a rectangle draws inside it what a
    paint of the whole tree draws there, from the root's own ground, and blends nothing onto what was there.
    @param surface         the surface to paint into
    @param root            the root of the views
    @param scale           surface pixels to a pixel of the root
    @param rectangles      what to paint, in the root's coordinates, in pixels
    @param clears_first    true for a root whose corners show through (a popup's): each rectangle is cleared to
                           transparent before it is painted */
inline void PaintRectangles(SkSurface &surface, view::View &root, float scale, std::span<const gfx::RectI> rectangles,
                            bool clears_first)
{
    SkCanvas *const  sk = surface.getCanvas();
    const gfx::RectI surface_area{surface.width(), surface.height()};
    for (const gfx::RectI &rectangle : rectangles)
    {
        const gfx::RectI device = DevicePixels(rectangle, scale).Intersection(surface_area);
        if (device.IsEmpty())
        {
            continue;
        }
        sk->save();
        sk->resetMatrix();
        sk->clipIRect(SkIRect::MakeXYWH(device.x(), device.y(), device.width(), device.height()));
        if (clears_first)
        {
            sk->clear(SK_ColorTRANSPARENT);
        }
        sk->scale(scale, scale);
        {
            gfx::SkiaCanvas canvas(*sk, 1.0f);
            view::PaintTree(root, canvas);
        }
        sk->restore();
    }
}
} // namespace reckless::window
