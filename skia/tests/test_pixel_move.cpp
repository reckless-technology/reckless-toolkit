// A view's move of its kept pixels (View::MovePixels, window/PixelMove.h, docs/window/redraw.md, "Moving kept pixels"),
// held with no window: the move worked out in a surface's pixels (cut inward at a fractional scale, declined for a
// fraction of a pixel), the pixels moved in place, what is painted after; and a RetainedPicture - which moves its
// image as a window does - scrolling a timeline left and right at whole and fractional scales and interface zooms,
// every moved frame the same bytes as a whole paint of the same state: with a view standing over the timeline, a
// playhead standing inside it, requests pending when it moves, two moves in one frame, and each decline.
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

#include "include/core/SkBitmap.h"
#include "include/core/SkPixmap.h"

#include "Geometry.h"
#include "PixelMove.h"
#include "Redraw.h"
#include "RegionPaint.h"
#include "RetainedPicture.h"
#include "View.h"
#include "ZoomView.h"

#include <gtest/gtest.h>

namespace
{
using namespace reckless;
using gfx::Color;
using gfx::PointF;
using gfx::PointI;
using gfx::RectF;
using gfx::RectI;
using window::PixelMove;
using window::RetainedPicture;

constexpr std::uint32_t kGround = 0xff204060u;

/** A view that fills itself with one color, which a test changes. */
class Plate final : public view::View
{
  public:
    explicit Plate(std::uint32_t color) : color_(color)
    {
    }

    void SetColorValue(std::uint32_t color)
    {
        color_ = color;
    }

    void Paint(gfx::Canvas &c) override
    {
        c.SetColor(Color(color_));
        c.FillRect(LocalBounds());
    }

  private:
    std::uint32_t color_;
};

/** A timeline's lanes: clips at whole pixels of the lanes, a round mark on each, scrolled by whole pixels; and a
    playhead standing still at one column, which the lanes ask for after a move, as the caller must. */
class Lanes final : public view::View
{
  public:
    int  scroll{0};          ///< how far the clips have scrolled left, in the lanes' pixels
    int  playhead{57};       ///< the playhead's column, in the lanes' pixels; it does not scroll
    bool has_playhead{true}; ///< whether the playhead is drawn
    bool has_marks{
        false};  ///< whether each clip has a round mark: an antialiased curve (see AMovedPictureIsThePictureMoved)
    int lit{-1}; ///< the clip drawn lit; none where negative

    void Paint(gfx::Canvas &c) override
    {
        c.SetColor(Color(0xff303438u));
        c.FillRect(LocalBounds());
        static constexpr std::uint32_t kClips[] = {0xffc08040u, 0xff40c080u, 0xff4080c0u, 0xffc0c040u, 0xff8040c0u};
        for (int clip = 0; clip < 60; ++clip)
        {
            const RectI place = ClipPlace(clip);
            c.SetColor(Color(clip == lit ? 0xffffffffu : kClips[clip % 5]));
            c.FillRect(place);
            if (has_marks)
            {
                c.SetColor(Color(0xff101010u));
                c.FillEllipse(
                    RectF{static_cast<float>(place.x()) + 1.5f, static_cast<float>(place.y()) + 2.0f, 5.0f, 5.0f});
            }
        }
        if (has_playhead)
        {
            c.SetColor(Color(0xffff4040u));
            c.FillRect(RectI{playhead, 0, 2, height()});
        }
    }

    /** @param clip  a clip's number
        @return      where it is drawn now, in the lanes' pixels: the third lane's clips run to the lanes' bottom, so
                     the last row a move fills is not one color across */
    RectI ClipPlace(int clip) const
    {
        const int lane = clip % 3;
        const int top  = 4 + lane * 21;
        return RectI{clip * 13 - scroll, top, 9, lane == 2 ? height() - top : 17};
    }

    /** The clips scrolled `step` pixels left (right where negative): the pixels moved where the window takes it, and
        the playhead asked for where it stands and where its pixels went; all of the lanes painted again where it does
        not.
        @param step  how far, in the lanes' pixels
        @return      true where the pixels were moved */
    bool Scroll(int step)
    {
        const bool is_moved = MovePixels(LocalBounds(), PointF{static_cast<float>(-step), 0.0f});
        scroll += step;
        if (!is_moved)
        {
            Repaint();
            return false;
        }
        if (has_playhead)
        {
            Repaint({playhead, 0, 2, height()});
            Repaint({playhead - step, 0, 2, height()});
        }
        return true;
    }
};

/** A host that hands every request and every move to a picture, as a window that keeps a list does. */
class PictureHost final : public view::Host
{
  public:
    RetainedPicture *picture{nullptr};

    void Invalidate(RectI area) override
    {
        if (picture != nullptr)
        {
            picture->Invalidate(area);
        }
    }

    bool DoesClipInvalidations() const override
    {
        return true;
    }

    bool MovePixels(RectF root_area, PointF root_offset) override
    {
        return picture != nullptr && picture->MovePixels(root_area, root_offset);
    }
};

/** A window of 200 by 120 at `scale` showing, through an interface zoom of `zoom`, a content holding the lanes and a
    toast over them; part of the zoomed content lies past the window's edge. */
struct Timeline
{
    Timeline(float scale, float zoom, int most_rectangles = window::DirtyRegion::kMostRectangles)
        : root(kGround), content(0xff181818u), toast(0xffe0e0e0u), far(0xff606060u), zoom_view(content, zoom),
          picture(MakeRoot(root), scale, most_rectangles)
    {
        content.SetBounds({150, 90});
        lanes.SetBounds({7, 5, 131, 70});
        toast.SetBounds({90, 50, 30, 12});
        content.AddChild(lanes);
        content.AddChild(toast);
        zoom_view.SetBounds(gfx::RectF{3.0f, 4.0f, 150.0f * zoom, 90.0f * zoom}.SmallestIntegerContainer());
        far.SetBounds({180, 100, 12, 12});
        root.AddChild(zoom_view);
        root.AddChild(far);
        host.picture = &picture;
        root.SetHost(&host);
        picture.Invalidate({200, 120});
        picture.Paint();
    }

    /** The root sized before the picture reads its size. */
    static view::View &MakeRoot(Plate &root)
    {
        root.SetBounds({200, 120});
        return root;
    }

    ~Timeline()
    {
        host.picture = nullptr; // the views leaving the tree ask the host for what they covered
    }

    PictureHost     host;
    Plate           root;
    Plate           content;
    Lanes           lanes;
    Plate           toast;
    Plate           far;
    view::ZoomView  zoom_view;
    RetainedPicture picture;
};

/** Whether two images hold the same bytes, and where they first differ. */
::testing::AssertionResult SameBytes(const SkBitmap &got, const SkBitmap &want)
{
    if (got.width() != want.width() || got.height() != want.height())
    {
        return ::testing::AssertionFailure() << "the sizes differ";
    }
    for (int y = 0; y < got.height(); ++y)
    {
        for (int x = 0; x < got.width(); ++x)
        {
            if (*got.getAddr32(x, y) != *want.getAddr32(x, y))
            {
                return ::testing::AssertionFailure()
                       << "pixel " << x << "," << y << " is " << std::hex << *got.getAddr32(x, y)
                       << ", a whole paint's " << *want.getAddr32(x, y);
            }
        }
    }
    return ::testing::AssertionSuccess();
}

/** A copy of an image's pixels. */
SkBitmap Copy(const SkBitmap &image)
{
    SkBitmap copy;
    copy.allocPixels(image.info());
    std::memcpy(copy.getPixels(), image.getPixels(), image.computeByteSize());
    return copy;
}

/** Whole and fractional scales, with and without a fractional interface zoom, each with a step that is a whole number
    of pixels at both. */
struct Case
{
    float scale;
    float zoom;
    int   step; ///< in the lanes' pixels
};

const Case kCases[] = {{1.0f, 1.0f, 3}, {1.25f, 1.0f, 4}, {1.5f, 1.0f, 2}, {2.0f, 1.0f, 1},
                       {1.0f, 1.5f, 2}, {1.25f, 1.5f, 8}, {1.5f, 1.5f, 4}, {2.0f, 1.5f, 1}};

std::string Named(const Case &c)
{
    return "scale " + std::to_string(c.scale) + ", zoom " + std::to_string(c.zoom) + ", step " + std::to_string(c.step);
}

// ---- the move in a surface's pixels --------------------------------------------------------------------------------

TEST(PixelMove, DeclinesAFractionOfADevicePixel)
{
    EXPECT_FALSE(window::PixelMoveOf({0, 0, 100, 50}, PointF{0.5f, 0.0f}, 1.0f, {200, 100}).has_value());
    EXPECT_FALSE(window::PixelMoveOf({0, 0, 100, 50}, PointF{1.0f, 0.0f}, 1.5f, {200, 100}).has_value())
        << "one design pixel at 1.5 is a pixel and a half";
    EXPECT_FALSE(window::PixelMoveOf({0, 0, 100, 50}, PointF{0.0f, 0.1f}, 1.0f, {200, 100}).has_value());
    const std::optional<PixelMove> two_thirds =
        window::PixelMoveOf({0, 0, 100, 50}, PointF{-2.0f / 3.0f, 0.0f}, 1.5f, {200, 100});
    ASSERT_TRUE(two_thirds.has_value()) << "two thirds of a design pixel at 1.5 is one pixel, to a float's rounding";
    EXPECT_EQ(two_thirds->offset, (PointI{-1, 0}));
}

TEST(PixelMove, TheAreaIsCutInwardToDevicePixels)
{
    // At 1.5 the design columns 1 to 11 are pixels 1.5 to 16.5: the pixels 2 to 16 are covered whole and moved, and
    // the two half pixels at its edges, which it shares with what is round it, are painted.
    const std::optional<PixelMove> move = window::PixelMoveOf({1, 0, 10, 4}, PointF{-2.0f, 0.0f}, 1.5f, {300, 300});
    ASSERT_TRUE(move.has_value());
    EXPECT_EQ(move->area, (RectI{2, 0, 14, 6}));
    EXPECT_EQ(move->touched, (RectI{1, 0, 16, 6}));
    EXPECT_EQ(move->offset, (PointI{-3, 0}));
    EXPECT_EQ(window::MovedPixels(*move), (RectI{2, 0, 11, 6}));
    // What is painted: the half pixel at the left, and from the strip that came in to the half pixel at the right.
    const std::vector<RectI> painted = window::PixelsToPaintAfter(*move);
    ASSERT_EQ(painted.size(), 2u);
    EXPECT_EQ(painted[0], (RectI{1, 0, 1, 6}));
    EXPECT_EQ(painted[1], (RectI{13, 0, 4, 6}));
}

TEST(PixelMove, AnAreaThatCoversNoPixelWholeIsDeclined)
{
    EXPECT_FALSE(window::PixelMoveOf({0.2f, 0, 0.6f, 10}, PointF{1.0f, 0.0f}, 1.0f, {200, 100}).has_value());
    EXPECT_FALSE(window::PixelMoveOf({300, 0, 10, 10}, PointF{1.0f, 0.0f}, 1.0f, {200, 100}).has_value())
        << "outside the surface";
}

TEST(PixelMove, AStepAsWideAsTheAreaPaintsItAll)
{
    const std::optional<PixelMove> move = window::PixelMoveOf({0, 0, 10, 10}, PointF{12.0f, 0.0f}, 1.0f, {200, 100});
    ASSERT_TRUE(move.has_value());
    EXPECT_TRUE(window::MovedPixels(*move).IsEmpty());
    const std::vector<RectI> painted = window::PixelsToPaintAfter(*move);
    ASSERT_EQ(painted.size(), 1u);
    EXPECT_EQ(painted[0], (RectI{0, 0, 10, 10}));
}

TEST(PixelMove, TheKeptPixelsMoveInPlaceEveryWayAndNothingOutsideTheAreaChanges)
{
    for (const PointI offset : {PointI{-3, 0}, PointI{3, 0}, PointI{0, -2}, PointI{0, 2}, PointI{2, -1}})
    {
        SkBitmap image;
        image.allocN32Pixels(20, 12);
        for (int y = 0; y < 12; ++y)
        {
            for (int x = 0; x < 20; ++x)
            {
                *image.getAddr32(x, y) = static_cast<std::uint32_t>(0xff000000u | (y << 8) | x);
            }
        }
        const SkBitmap before = Copy(image);
        PixelMove      move;
        move.area    = {4, 3, 10, 6};
        move.touched = move.area;
        move.offset  = offset;
        SkPixmap pixels;
        ASSERT_TRUE(image.peekPixels(&pixels));
        window::MoveKeptPixels(pixels, move);
        const RectI filled = window::MovedPixels(move);
        for (int y = 0; y < 12; ++y)
        {
            for (int x = 0; x < 20; ++x)
            {
                const std::uint32_t want = filled.Contains(PointI{x, y}) ? *before.getAddr32(x - offset.x, y - offset.y)
                                                                         : *before.getAddr32(x, y);
                ASSERT_EQ(*image.getAddr32(x, y), want)
                    << "pixel " << x << "," << y << ", offset " << offset.x << "," << offset.y;
            }
        }
    }
}

TEST(PixelMove, ASecondMoveOfTheSameAreaAddsItsOffsetAndAnotherAreaIsDeclined)
{
    window::PendingPixelMove pending;
    PixelMove                first{{0, 0, 100, 50}, {0, 0, 100, 50}, {-3, 0}};
    EXPECT_TRUE(pending.Add(first));
    EXPECT_TRUE(pending.Add(first));
    PixelMove other{{0, 60, 100, 20}, {0, 60, 100, 20}, {-3, 0}};
    EXPECT_FALSE(pending.Add(other));
    const std::optional<PixelMove> taken = pending.Take();
    ASSERT_TRUE(taken.has_value());
    EXPECT_EQ(taken->offset, (PointI{-6, 0}));
    EXPECT_EQ(taken->area, first.area);
    EXPECT_FALSE(pending.IsPending());
    EXPECT_TRUE(pending.Add(other)) << "the paint took the first: another area may move in the next frame";
}

TEST(PixelMove, TheDifferenceCountsPixelsBeyondTheLevelsAllowed)
{
    SkBitmap a;
    a.allocN32Pixels(10, 10);
    a.eraseColor(0xff808080u);
    SkBitmap b = Copy(a);
    *b.getAddr32(3, 4) += 2;          // two levels off on one channel
    *b.getAddr32(6, 7) += 0x00140000; // twenty
    SkPixmap kept;
    SkPixmap whole;
    ASSERT_TRUE(a.peekPixels(&kept));
    ASSERT_TRUE(b.peekPixels(&whole));
    const window::PixelDifference exact = window::DifferenceOf(kept, whole, {10, 10}, 0);
    EXPECT_EQ(exact.pixels, 2u);
    EXPECT_EQ(exact.most_levels, 20);
    EXPECT_EQ(exact.box, (RectI{3, 4, 4, 4}));
    const window::PixelDifference allowed = window::DifferenceOf(kept, whole, {10, 10}, 3);
    EXPECT_EQ(allowed.pixels, 1u);
    EXPECT_EQ(allowed.box, (RectI{6, 7, 1, 1}));
    EXPECT_EQ(window::DifferenceOf(kept, whole, {0, 0, 3, 10}, 0).pixels, 0u) << "only the area is compared";
}

// ---- a picture that moves its pixels -------------------------------------------------------------------------------

TEST(RetainedPicture, AMovedFrameIsAWholePaintLeftAndRightAtEveryScaleAndZoom)
{
    for (const Case &c : kCases)
    {
        Timeline t(c.scale, c.zoom);
        ASSERT_TRUE(SameBytes(t.picture.image(), t.picture.WholePaint())) << Named(c);
        const long long whole_pixels =
            static_cast<long long>(t.picture.image().width()) * static_cast<long long>(t.picture.image().height());
        for (int frame = 0; frame < 12; ++frame)
        {
            const int step = frame < 6 ? c.step : -c.step; // left, then right
            ASSERT_TRUE(t.lanes.Scroll(step)) << Named(c) << ", frame " << frame;
            const window::RedrawCounts counts = t.picture.Paint();
            EXPECT_EQ(counts.moves, 1u) << Named(c) << ", frame " << frame;
            EXPECT_GT(counts.moved_pixels, 0u) << Named(c) << ", frame " << frame;
            EXPECT_LT(static_cast<long long>(counts.pixels), whole_pixels / 2)
                << "a strip, the playhead and the toast painted, not the lanes: " << Named(c);
            ASSERT_TRUE(SameBytes(t.picture.image(), t.picture.WholePaint())) << Named(c) << ", frame " << frame;
        }
        EXPECT_TRUE(t.picture.UnaskedChanges().empty()) << Named(c);
    }
}

TEST(RetainedPicture, AMovedPictureIsThePictureMoved)
{
    // Nothing standing over the lanes or in them: every pixel the move filled holds the pixel `offset` before it, which
    // a move by the wrong sign, or one that leaves a row behind, does not.
    for (const Case &c : kCases)
    {
        Timeline t(c.scale, c.zoom);
        t.lanes.has_playhead = false;
        t.toast.SetVisible(false);
        t.far.SetVisible(false);
        t.picture.Invalidate({200, 120});
        t.picture.Paint();
        for (const int step : {c.step, -c.step})
        {
            const SkBitmap before = Copy(t.picture.image());
            ASSERT_TRUE(t.lanes.Scroll(step)) << Named(c);
            const RectF lanes_in_root{3.0f + 7.0f * c.zoom, 4.0f + 5.0f * c.zoom, 131.0f * c.zoom, 70.0f * c.zoom};
            const std::optional<PixelMove> expected =
                window::PixelMoveOf(lanes_in_root, PointF{static_cast<float>(-step) * c.zoom, 0.0f}, c.scale,
                                    {t.picture.image().width(), t.picture.image().height()});
            ASSERT_TRUE(expected.has_value()) << Named(c);
            t.picture.Paint();
            const RectI filled = window::MovedPixels(*expected);
            ASSERT_FALSE(filled.IsEmpty());
            for (int y = filled.y(); y < filled.bottom(); ++y)
            {
                for (int x = filled.x(); x < filled.right(); ++x)
                {
                    ASSERT_EQ(*t.picture.image().getAddr32(x, y),
                              *before.getAddr32(x - expected->offset.x, y - expected->offset.y))
                        << "pixel " << x << "," << y << ", " << Named(c) << ", step " << step;
                }
            }
        }
    }
}

TEST(RetainedPicture, WhatCameInIsPainted)
{
    for (const Case &c : kCases)
    {
        Timeline t(c.scale, c.zoom);
        for (const int step : {c.step, -c.step})
        {
            ASSERT_TRUE(t.lanes.Scroll(step * 5)) << Named(c);
            const SkBitmap stale = Copy(t.picture.image());
            t.picture.Paint();
            const SkBitmap whole = t.picture.WholePaint();
            // The strip that came in: the lanes' columns at the edge the clips came from, as wide as the step.
            const RectF lanes_in_root{3.0f + 7.0f * c.zoom, 4.0f + 5.0f * c.zoom, 131.0f * c.zoom, 70.0f * c.zoom};
            const std::optional<PixelMove> move =
                window::PixelMoveOf(lanes_in_root, PointF{static_cast<float>(-step * 5) * c.zoom, 0.0f}, c.scale,
                                    {whole.width(), whole.height()});
            ASSERT_TRUE(move.has_value());
            const RectI filled = window::MovedPixels(*move);
            const RectI strip =
                step > 0 ? RectI::LeftTopRightBottom(filled.right(), filled.y(), move->area.right(), filled.bottom())
                         : RectI::LeftTopRightBottom(move->area.x(), filled.y(), filled.x(), filled.bottom());
            ASSERT_FALSE(strip.IsEmpty()) << Named(c);
            bool did_change = false;
            for (int y = strip.y(); y < strip.bottom(); ++y)
            {
                for (int x = strip.x(); x < strip.right(); ++x)
                {
                    did_change = did_change || *stale.getAddr32(x, y) != *whole.getAddr32(x, y);
                    ASSERT_EQ(*t.picture.image().getAddr32(x, y), *whole.getAddr32(x, y))
                        << "pixel " << x << "," << y << " of the strip that came in, " << Named(c);
                }
            }
            EXPECT_TRUE(did_change) << "the strip's last frame was unlike what came in, so painting it is seen: "
                                    << Named(c) << ", step " << step;
        }
    }
}

TEST(RetainedPicture, AMoveWithRequestsPendingCarriesThemAndIsAWholePaint)
{
    for (const Case &c : kCases)
    {
        Timeline t(c.scale, c.zoom);
        // A clip lit, and the far view changed, before the lanes move in the same frame: the clip's request is in the
        // moved area and is owed again where its pixels went; the far view's is outside it and owed where it is.
        t.lanes.lit = 4;
        t.lanes.Repaint(t.lanes.ClipPlace(4));
        t.far.SetColorValue(0xffa0a020u);
        t.far.Repaint();
        ASSERT_TRUE(t.lanes.Scroll(c.step)) << Named(c);
        t.picture.Paint();
        ASSERT_TRUE(SameBytes(t.picture.image(), t.picture.WholePaint())) << Named(c);
        // And a request made after the move, in the frame it is painted in, is where it is asked for.
        ASSERT_TRUE(t.lanes.Scroll(-c.step)) << Named(c);
        t.lanes.lit = 7;
        t.lanes.Repaint(t.lanes.ClipPlace(4));
        t.lanes.Repaint(t.lanes.ClipPlace(7));
        t.picture.Paint();
        ASSERT_TRUE(SameBytes(t.picture.image(), t.picture.WholePaint())) << Named(c);
        EXPECT_TRUE(t.picture.UnaskedChanges().empty()) << Named(c);
    }
}

TEST(RetainedPicture, TwoMovesInOneFrameAddUp)
{
    for (const Case &c : kCases)
    {
        Timeline t(c.scale, c.zoom);
        ASSERT_TRUE(t.lanes.Scroll(c.step));
        ASSERT_TRUE(t.lanes.Scroll(2 * c.step)) << "the same area again";
        const window::RedrawCounts counts = t.picture.Paint();
        EXPECT_EQ(counts.moves, 1u);
        ASSERT_TRUE(SameBytes(t.picture.image(), t.picture.WholePaint())) << Named(c);
        ASSERT_TRUE(t.lanes.Scroll(-c.step));
        ASSERT_TRUE(t.lanes.Scroll(c.step)) << "and back, to nothing";
        t.picture.Paint();
        ASSERT_TRUE(SameBytes(t.picture.image(), t.picture.WholePaint())) << Named(c);
    }
}

TEST(RetainedPicture, ALaterSiblingOverTheAreaIsRepainted)
{
    // The toast stands over the lanes. Moved with them, its pixels smear across the lanes unless the tree asks for it
    // where it stands and where its pixels went.
    for (const Case &c : kCases)
    {
        Timeline t(c.scale, c.zoom);
        t.lanes.has_playhead = false;
        t.picture.Invalidate({200, 120});
        t.picture.Paint();
        for (int frame = 0; frame < 4; ++frame)
        {
            ASSERT_TRUE(t.lanes.Scroll(c.step * 2));
            t.picture.Paint();
            ASSERT_TRUE(SameBytes(t.picture.image(), t.picture.WholePaint())) << Named(c) << ", frame " << frame;
        }
    }
}

TEST(RetainedPicture, DeclinesWithoutTheList)
{
    Timeline t(1.0f, 1.0f, 1);
    EXPECT_FALSE(t.picture.MovePixels({10, 10, 50, 50}, PointF{-2.0f, 0.0f}));
    EXPECT_FALSE(t.lanes.Scroll(3)) << "a picture on one rectangle is a window that was not asked";
    const window::RedrawCounts counts = t.picture.Paint();
    EXPECT_EQ(counts.moves, 0u);
    EXPECT_TRUE(SameBytes(t.picture.image(), t.picture.WholePaint())) << "the caller painted instead";
}

TEST(RetainedPicture, DeclinesAFractionOfADevicePixelAndChangesNothing)
{
    Timeline t(1.0f, 1.5f);
    EXPECT_FALSE(t.picture.MovePixels({10, 10, 50, 50}, PointF{-1.5f, 0.0f}));
    EXPECT_EQ(t.picture.Paint().frames, 0u) << "a decline asks for nothing";
    EXPECT_FALSE(t.lanes.Scroll(1)) << "a pixel and a half";
    const window::RedrawCounts counts = t.picture.Paint();
    EXPECT_EQ(counts.moves, 0u);
    EXPECT_TRUE(SameBytes(t.picture.image(), t.picture.WholePaint()));
}

TEST(RetainedPicture, DeclinesASecondArea)
{
    Timeline t(1.0f, 1.0f);
    ASSERT_TRUE(t.lanes.Scroll(3));
    EXPECT_FALSE(t.picture.MovePixels({0, 100, 100, 10}, PointF{-2.0f, 0.0f})) << "one area a frame";
    t.picture.Paint();
    EXPECT_TRUE(SameBytes(t.picture.image(), t.picture.WholePaint()));
    EXPECT_TRUE(t.picture.MovePixels({0, 100, 100, 10}, PointF{0.0f, 0.0f})) << "the next frame may move another";
}

} // namespace
