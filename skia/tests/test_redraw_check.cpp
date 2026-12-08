// A window's own check of the views' promise (window/RedrawCheck.h, docs/window/redraw.md), held with no window: off
// until asked; the first check only keeps a raster; a change nobody asked for is counted, with its bounding box in the
// root's pixels at whole and fractional scales; a change asked for in full is not; the requests are kept between the
// frames it checks at, to a bound past which it starts again; and a paint the window made whole for its own reasons
// starts it again. Every window surface keeps one, so this suite holds it on every platform.
#include <cstddef>
#include <cstdint>

#include "Geometry.h"
#include "Redraw.h"
#include "RedrawCheck.h"
#include "RegionPaint.h"
#include "View.h"

#include <gtest/gtest.h>

namespace
{
using namespace reckless;
using gfx::Color;
using gfx::RectI;
using window::RedrawCheck;
using window::RedrawCounts;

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

/** A root of 240 by 160 with two small views far apart, and what a surface at `scale` would be. */
class Scene
{
  public:
    explicit Scene(float scale_now = 1.0f) : scale(scale_now), root(0xff204060u), a(0xff804020u), b(0xff208040u)
    {
        root.SetBounds({240, 160});
        a.SetBounds({10, 10, 40, 20});
        b.SetBounds({180, 120, 40, 20});
        root.AddChild(a);
        root.AddChild(b);
        const RectI surface = window::DevicePixels({240, 160}, scale);
        width               = surface.width();
        height              = surface.height();
    }

    /** The check run after a painted frame of this scene.
        @return  whether the frame was checked */
    bool AfterPaint(RedrawCheck &check)
    {
        return check.AfterPaint(root, scale, width, height, counts);
    }

    /** A request of the root's, as a window hands it on: in the surface's pixels, with the window's counts. */
    void Asked(RedrawCheck &check, RectI design)
    {
        check.Asked(window::DevicePixels(design, scale), counts);
    }

    float        scale;
    Plate        root;
    Plate        a;
    Plate        b;
    int          width{0};
    int          height{0};
    RedrawCounts counts;
};

TEST(RedrawCheck, IsOffUntilAskedAndChecksNothing)
{
    Scene       scene;
    RedrawCheck check;
    EXPECT_EQ(check.Every(), 0);
    scene.a.SetColorValue(0xffc08040u);
    EXPECT_FALSE(scene.AfterPaint(check));
    EXPECT_FALSE(scene.AfterPaint(check));
    EXPECT_EQ(scene.counts.checked_frames, 0u);
    check.SetEvery(-3);
    EXPECT_EQ(check.Every(), 0) << "less than none is none";
}

TEST(RedrawCheck, TheFirstCheckOnlyKeepsARaster)
{
    Scene       scene;
    RedrawCheck check;
    check.SetEvery(1);
    scene.a.SetColorValue(0xffc08040u);
    EXPECT_TRUE(scene.AfterPaint(check));
    EXPECT_EQ(scene.counts.checked_frames, 1u);
    EXPECT_EQ(scene.counts.unasked_frames, 0u) << "nothing to compare with yet";
}

TEST(RedrawCheck, CountsAChangeNobodyAskedForWithItsBoxInTheRootsPixels)
{
    for (const float scale : {1.0f, 1.5f, 2.0f})
    {
        Scene       scene(scale);
        RedrawCheck check;
        check.SetEvery(1);
        ASSERT_TRUE(scene.AfterPaint(check));
        scene.a.SetColorValue(0xffc08040u);
        scene.Asked(check, {10, 10, 20, 20}); // the left half of the view
        ASSERT_TRUE(scene.AfterPaint(check));
        EXPECT_EQ(scene.counts.checked_frames, 2u) << "at " << scale;
        EXPECT_EQ(scene.counts.unasked_frames, 1u) << "at " << scale;
        EXPECT_EQ(scene.counts.last_unasked, (RectI{30, 10, 20, 20})) << "the half not asked for, at " << scale;
    }
}

TEST(RedrawCheck, CountsNothingForAChangeAskedForInFull)
{
    for (const float scale : {1.0f, 1.25f})
    {
        Scene       scene(scale);
        RedrawCheck check;
        check.SetEvery(1);
        ASSERT_TRUE(scene.AfterPaint(check));
        scene.a.SetColorValue(0xffc08040u);
        scene.b.SetColorValue(0xff40c080u);
        scene.Asked(check, scene.a.bounds());
        scene.Asked(check, scene.b.bounds());
        ASSERT_TRUE(scene.AfterPaint(check));
        EXPECT_EQ(scene.counts.unasked_frames, 0u) << "at " << scale;
        // And a frame later, nothing having changed: the requests were dropped with the check that held them.
        ASSERT_TRUE(scene.AfterPaint(check));
        EXPECT_EQ(scene.counts.unasked_frames, 0u) << "at " << scale;
    }
}

TEST(RedrawCheck, KeepsTheRequestsBetweenTheFramesItChecksAt)
{
    Scene       scene;
    RedrawCheck check;
    check.SetEvery(2);
    EXPECT_FALSE(scene.AfterPaint(check)) << "the first of two frames";
    EXPECT_TRUE(scene.AfterPaint(check)) << "the second: a check, which keeps the raster";
    scene.a.SetColorValue(0xffc08040u);
    scene.Asked(check, scene.a.bounds());
    EXPECT_FALSE(scene.AfterPaint(check)) << "asked for in full, in a frame that is not checked";
    EXPECT_TRUE(scene.AfterPaint(check)) << "the check, a frame later";
    EXPECT_EQ(scene.counts.checked_frames, 2u);
    EXPECT_EQ(scene.counts.unasked_frames, 0u) << "the change was asked for, a frame before the check";
}

TEST(RedrawCheck, AWholePaintForTheWindowsOwnReasonsStartsItAgain)
{
    Scene       scene;
    RedrawCheck check;
    check.SetEvery(2);
    EXPECT_FALSE(scene.AfterPaint(check));
    EXPECT_TRUE(scene.AfterPaint(check));
    scene.a.SetColorValue(0xffc08040u); // as a new scale or a show changes pixels no view asked about
    EXPECT_FALSE(scene.AfterPaint(check));
    check.Restart();
    EXPECT_FALSE(scene.AfterPaint(check)) << "the frames are counted again from none";
    EXPECT_TRUE(scene.AfterPaint(check)) << "a check that only keeps a raster";
    EXPECT_EQ(scene.counts.unasked_frames, 0u) << "the raster from before the whole paint was given up";

    scene.b.SetColorValue(0xff40c080u);
    EXPECT_FALSE(scene.AfterPaint(check));
    EXPECT_TRUE(scene.AfterPaint(check));
    EXPECT_EQ(scene.counts.unasked_frames, 1u) << "and the check goes on from the new raster";
    EXPECT_EQ(scene.counts.last_unasked, scene.b.bounds());
}

TEST(RedrawCheck, HoldsNoMoreRequestsThanItsBoundAndThenStartsAgain)
{
    Scene       scene;
    RedrawCheck check;
    check.SetEvery(1);
    ASSERT_TRUE(scene.AfterPaint(check)) << "the raster the next check compares with";
    scene.a.SetColorValue(0xffc08040u); // a change nobody asks for, while the window does not paint
    for (std::size_t request = 0; request < RedrawCheck::kMostAsked; ++request)
    {
        scene.Asked(check, scene.b.bounds());
    }
    EXPECT_EQ(check.AskedCount(), RedrawCheck::kMostAsked) << "held up to the bound";
    EXPECT_EQ(scene.counts.most_asked, RedrawCheck::kMostAsked);
    EXPECT_EQ(scene.counts.asked_overflows, 0u) << "reaching the bound is not passing it";
    for (std::size_t request = 0; request < 3 * RedrawCheck::kMostAsked; ++request)
    {
        scene.Asked(check, scene.b.bounds());
        ASSERT_LE(check.AskedCount(), RedrawCheck::kMostAsked) << "at request " << request;
    }
    EXPECT_LE(check.AskedCount(), RedrawCheck::kMostAsked);
    EXPECT_EQ(scene.counts.asked, 4 * RedrawCheck::kMostAsked) << "every request counted, kept or not";
    EXPECT_EQ(scene.counts.most_asked, RedrawCheck::kMostAsked) << "never more held than the bound";
    // The first request past a full check drops it, the next kMostAsked fill it again, and so on: three drops in
    // 3 x kMostAsked requests
    EXPECT_EQ(scene.counts.asked_overflows, 3u);
    EXPECT_TRUE(scene.AfterPaint(check));
    EXPECT_EQ(scene.counts.checked_frames, 2u);
    EXPECT_EQ(scene.counts.unasked_frames, 0u) << "the check started again, so it only kept a raster";
    EXPECT_EQ(check.AskedCount(), 0u);

    scene.b.SetColorValue(0xff40c080u);
    EXPECT_TRUE(scene.AfterPaint(check));
    EXPECT_EQ(scene.counts.unasked_frames, 1u) << "and the check goes on from the new raster";
}

TEST(RedrawCheck, KeepsNoRequestsWhileOff)
{
    Scene       scene;
    RedrawCheck check;
    for (std::size_t request = 0; request < 3 * RedrawCheck::kMostAsked; ++request)
    {
        scene.Asked(check, scene.a.bounds());
    }
    EXPECT_EQ(check.AskedCount(), 0u);
    EXPECT_EQ(scene.counts.asked, 0u) << "a check that is off counts nothing";
    EXPECT_EQ(scene.counts.most_asked, 0u);
    EXPECT_EQ(scene.counts.asked_overflows, 0u);
}

TEST(RedrawCheck, CountsEveryRequestAndTheMostHeldForOneCheck)
{
    Scene       scene;
    RedrawCheck check;
    check.SetEvery(1);
    ASSERT_TRUE(scene.AfterPaint(check));
    scene.Asked(check, scene.a.bounds());
    scene.Asked(check, scene.b.bounds());
    scene.Asked(check, scene.a.bounds());
    EXPECT_EQ(scene.counts.asked, 3u);
    EXPECT_EQ(scene.counts.most_asked, 3u);
    ASSERT_TRUE(scene.AfterPaint(check)) << "a check lets its requests go";
    scene.Asked(check, scene.b.bounds());
    EXPECT_EQ(scene.counts.asked, 4u) << "the count runs on across checks";
    EXPECT_EQ(scene.counts.most_asked, 3u) << "the most held for one check, not the last";
    EXPECT_EQ(scene.counts.asked_overflows, 0u);
}

TEST(RedrawCheck, AskingAgainStartsItAgain)
{
    Scene       scene;
    RedrawCheck check;
    check.SetEvery(1);
    ASSERT_TRUE(scene.AfterPaint(check));
    scene.a.SetColorValue(0xffc08040u);
    check.SetEvery(1);
    ASSERT_TRUE(scene.AfterPaint(check));
    EXPECT_EQ(scene.counts.unasked_frames, 0u) << "a window asked again is painted whole, so the check starts again";
}
} // namespace
