// The rule for what a window paints again (window/DirtyRegion.h), held on every platform with no window: one rectangle
// is what a window always kept, a list covers every request, near rectangles join and far ones do not, the limit
// holds by the cheapest pair; and a view's request cut to what shows of it, only where its host says so
// (view::Host::DoesClipInvalidations, in View::Repaint and ZoomView).
#include <gtest/gtest.h>

#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "DirtyRegion.h"
#include "Redraw.h"
#include "View.h"
#include "ZoomView.h"

namespace
{
using reckless::gfx::RectI;
using reckless::window::DirtyRegion;
namespace view = reckless::view;

/** A request anywhere in and round a window of `limit` by `limit`, some of it outside. */
RectI RandomRequest(std::mt19937 &random, int limit)
{
    std::uniform_int_distribution<int> at(-limit / 4, limit + limit / 4);
    std::uniform_int_distribution<int> size(1, limit / 2);
    return RectI{at(random), at(random), size(random), size(random)};
}

// ---- one rectangle -------------------------------------------------------------------------------------------------

TEST(DirtyRegion, OneRectangleIsWhatAWindowAlwaysKept)
{
    std::mt19937 random(1);
    const RectI  bounds{0, 0, 200, 150};
    for (int trial = 0; trial < 500; ++trial)
    {
        DirtyRegion region(1);
        region.SetBounds(bounds);
        RectI     old_way; // the window's own: the union of the requests, cut to the window when it paints
        const int count = 1 + static_cast<int>(random() % 8);
        for (int i = 0; i < count; ++i)
        {
            const RectI request = RandomRequest(random, 200);
            region.Add(request);
            old_way = old_way.Union(request);
        }
        const RectI              expected = old_way.Intersection(bounds);
        const std::vector<RectI> taken    = region.Take();
        if (expected.IsEmpty())
        {
            EXPECT_TRUE(taken.empty());
        }
        else
        {
            ASSERT_EQ(taken.size(), 1u);
            EXPECT_EQ(taken[0], expected) << "trial " << trial;
        }
        EXPECT_TRUE(region.IsEmpty()) << "Take empties the list";
    }
}

// ---- a list covers every request -----------------------------------------------------------------------------------

TEST(DirtyRegion, TheListCoversEveryRequest)
{
    std::mt19937 random(2);
    const RectI  bounds{0, 0, 200, 150};
    for (int limit = 2; limit <= DirtyRegion::kMostRectangles; ++limit)
    {
        for (int trial = 0; trial < 60; ++trial)
        {
            DirtyRegion region(limit);
            region.SetBounds(bounds);
            std::vector<RectI> requests;
            for (int i = 0; i < 40; ++i)
            {
                // Small requests, so that many stay apart and the limit has to hold.
                std::uniform_int_distribution<int> at(-10, 210);
                std::uniform_int_distribution<int> size(1, 12);
                const RectI                        request{at(random), at(random), size(random), size(random)};
                requests.push_back(request);
                region.Add(request);
            }
            const std::vector<RectI> taken = region.Take();
            EXPECT_LE(taken.size(), static_cast<std::size_t>(limit));
            for (const RectI &rectangle : taken)
            {
                EXPECT_FALSE(rectangle.IsEmpty());
                EXPECT_TRUE(bounds.Contains(rectangle)) << "the list is cut to the bounds";
            }
            for (const RectI &request : requests)
            {
                const RectI cut = request.Intersection(bounds);
                for (int y = cut.y(); y < cut.bottom(); ++y)
                {
                    for (int x = cut.x(); x < cut.right(); ++x)
                    {
                        bool is_covered = false;
                        for (const RectI &rectangle : taken)
                        {
                            is_covered = is_covered || rectangle.Contains(reckless::gfx::PointI{x, y});
                        }
                        ASSERT_TRUE(is_covered)
                            << "limit " << limit << " trial " << trial << " pixel " << x << "," << y;
                    }
                }
            }
        }
    }
}

// ---- joining -------------------------------------------------------------------------------------------------------

TEST(DirtyRegion, TheConstantsAreWhatTheRuleSays)
{
    EXPECT_EQ(DirtyRegion::kMostRectangles, 16);
    EXPECT_EQ(DirtyRegion::kJoinSlack, 4096);
}

TEST(DirtyRegion, NearRectanglesJoinAndFarOnesDoNot)
{
    {
        DirtyRegion region(DirtyRegion::kMostRectangles);
        region.SetBounds({0, 0, 1000, 300});
        region.Add({10, 10, 200, 4});
        region.Add({10, 22, 200, 4}); // 8 pixels below: the box wastes 1,600 pixels
        const auto taken = region.Take();
        ASSERT_EQ(taken.size(), 1u) << "two slivers 8 pixels apart become one";
        EXPECT_EQ(taken[0], (RectI{10, 10, 200, 16}));
    }
    {
        DirtyRegion region(DirtyRegion::kMostRectangles);
        region.SetBounds({0, 0, 1000, 300});
        region.Add({0, 0, 4, 300});
        region.Add({996, 0, 4, 300}); // 992 pixels apart, which is under the slack read as a distance
        EXPECT_EQ(region.Take().size(), 2u) << "a strip at the left edge and one at the right stay two";
    }
    {
        DirtyRegion region(DirtyRegion::kMostRectangles);
        region.SetBounds({0, 0, 1000, 300});
        region.Add({100, 100, 50, 50});
        region.Add({110, 110, 10, 10});
        const auto taken = region.Take();
        ASSERT_EQ(taken.size(), 1u) << "a request inside another adds nothing";
        EXPECT_EQ(taken[0], (RectI{100, 100, 50, 50}));
    }
}

TEST(DirtyRegion, TheSlackIsAnAreaAndTheEdgeIsInclusive)
{
    // Two strips 64 wide and 1 high, the second `gap` rows below the first: the box wastes 64 * gap - 64.
    for (const auto &[second_row, joins] : {std::pair{65, true}, std::pair{66, false}})
    {
        DirtyRegion region(DirtyRegion::kMostRectangles);
        region.SetBounds({0, 0, 1000, 1000});
        region.Add({0, 0, 64, 1});
        region.Add({0, second_row, 64, 1});
        EXPECT_EQ(region.Take().size(), joins ? 1u : 2u) << "second row " << second_row;
    }
}

TEST(DirtyRegion, ARequestContainingOthersTakesTheirPlace)
{
    DirtyRegion region(DirtyRegion::kMostRectangles);
    region.SetBounds({0, 0, 3000, 3000});
    region.Add({0, 0, 10, 10});
    region.Add({2000, 2000, 10, 10});
    region.Add({0, 0, 2500, 2500});
    const auto taken = region.Take();
    ASSERT_EQ(taken.size(), 1u) << "it holds both, so both leave the list";
    EXPECT_EQ(taken[0], (RectI{0, 0, 2500, 2500}));
}

// ---- the limit ------------------------------------------------------------------------------------------------------

TEST(DirtyRegion, TheLimitHoldsByTheCheapestPair)
{
    DirtyRegion region(DirtyRegion::kMostRectangles);
    region.SetBounds({0, 0, 8000, 8000});
    // Seventeen squares along a diagonal, 400 apart, none within the slack of another; the ninth moved to 150 from the
    // eighth, which makes those two the nearest pair by far.
    for (int i = 0; i < 17; ++i)
    {
        const int at = (i == 8) ? 7 * 400 + 150 : i * 400;
        region.Add({at, at, 10, 10});
    }
    const auto taken = region.Take();
    ASSERT_EQ(taken.size(), 16u);
    EXPECT_EQ(taken[7], (RectI{2800, 2800, 160, 160})) << "the nearest pair is the one joined";
    int others = 0;
    for (const RectI &rectangle : taken)
    {
        others += (rectangle.width() == 10) ? 1 : 0;
    }
    EXPECT_EQ(others, 15);
}

TEST(DirtyRegion, AShorterLimitJoinsTheListDownAtOnce)
{
    DirtyRegion region(DirtyRegion::kMostRectangles);
    region.SetBounds({0, 0, 8000, 8000});
    for (int i = 0; i < 6; ++i)
    {
        region.Add({i * 1000, i * 1000, 10, 10});
    }
    EXPECT_FALSE(region.IsEmpty());
    EXPECT_EQ(region.Area(), 600);
    region.SetMostRectangles(3);
    EXPECT_EQ(region.Take().size(), 3u);
    region.SetMostRectangles(1);
    region.Add({0, 0, 10, 10});
    region.Add({1000, 1000, 10, 10});
    EXPECT_EQ(region.Bounds(), (RectI{0, 0, 1010, 1010}));
    EXPECT_EQ(region.Take().size(), 1u);
    region.AddWhole();
    EXPECT_EQ(region.Take().front(), (RectI{0, 0, 8000, 8000}));
}

// ---- what the environment says of a request
// ---------------------------------------------------------------------------

TEST(RedrawRequestChosen, AnAppThatAsksForNothingGetsNothingWhateverTheEnvironmentSaysOfTheCheck)
{
    using reckless::window::ChosenRedraw;
    using reckless::window::Redraw;
    using reckless::window::RedrawRequest;
    const auto none = std::optional<std::string>();
    const auto five = std::optional<std::string>("5");
    EXPECT_EQ(ChosenRedraw({}, none, none).redraw, Redraw::kBoundingRectangle);
    EXPECT_EQ(ChosenRedraw({}, none, five).check_every, 0) << "the check word is for a request for rectangles";
    EXPECT_EQ(ChosenRedraw({Redraw::kRectangles, 0}, none, none).redraw, Redraw::kRectangles);
    EXPECT_EQ(ChosenRedraw({Redraw::kRectangles, 0}, none, five).check_every, 5);
    EXPECT_EQ(ChosenRedraw({Redraw::kRectangles, 3}, none, five).check_every, 3) << "a request that gave one keeps it";
    for (const char *word : {"0", "-2", "x", "3x", ""})
    {
        EXPECT_EQ(ChosenRedraw({Redraw::kRectangles, 0}, none, std::optional<std::string>(word)).check_every, 0)
            << "'" << word << "' is no number of frames";
    }
}

TEST(RedrawRequestChosen, TheWordBoundingKeepsOneRectangleAndNothingElseDoes)
{
    using reckless::window::ChosenRedraw;
    using reckless::window::Redraw;
    const auto none = std::optional<std::string>();
    EXPECT_EQ(ChosenRedraw({Redraw::kRectangles, 0}, std::optional<std::string>("bounding"), none).redraw,
              Redraw::kBoundingRectangle);
    EXPECT_EQ(ChosenRedraw({Redraw::kRectangles, 0}, std::optional<std::string>("rectangles"), none).redraw,
              Redraw::kRectangles)
        << "any other word leaves it to the request";
}

// ---- a request cut to what shows ------------------------------------------------------------------------------------

/** A host that records the requests and answers as the test says. */
class CutHost final : public view::Host
{
  public:
    explicit CutHost(bool does_clip) : does_clip_(does_clip)
    {
    }

    void Invalidate(RectI area) override
    {
        asked.push_back(area);
    }

    bool DoesClipInvalidations() const override
    {
        return does_clip_;
    }

    std::vector<RectI> asked;

  private:
    bool does_clip_;
};

/** A root of 300 by 300 holding a parent at (20, 20), 100 by 100, which holds a child. */
struct Scrolled
{
    explicit Scrolled(bool does_clip, RectI child_bounds) : host(does_clip)
    {
        root.SetBounds({300, 300});
        root.SetHost(&host);
        parent.SetBounds({20, 20, 100, 100});
        child.SetBounds(child_bounds);
        root.AddChild(parent);
        parent.AddChild(child);
        host.asked.clear(); // laying the tree out asked for what it asked for
    }

    CutHost    host;
    view::View root;
    view::View parent;
    view::View child;
};

TEST(RequestCut, AChildHalfOutOfItsParentAsksForTheHalfThatShows)
{
    Scrolled clips(true, {60, 10, 100, 50}); // shows 40 of its 100 columns
    clips.child.Repaint();
    ASSERT_EQ(clips.host.asked.size(), 1u);
    EXPECT_EQ(clips.host.asked[0], (RectI{80, 30, 40, 50}));

    Scrolled does_not(false, {60, 10, 100, 50});
    does_not.child.Repaint();
    ASSERT_EQ(does_not.host.asked.size(), 1u);
    EXPECT_EQ(does_not.host.asked[0], (RectI{80, 30, 100, 50})) << "a host that does not clip is asked for all of it";
}

TEST(RequestCut, AChildWhollyOutAsksForNothing)
{
    Scrolled clips(true, {150, 10, 100, 50});
    clips.child.Repaint();
    EXPECT_TRUE(clips.host.asked.empty());

    Scrolled does_not(false, {150, 10, 100, 50});
    does_not.child.Repaint();
    EXPECT_EQ(does_not.host.asked.size(), 1u);
}

TEST(RequestCut, TheCutIsNotToTheViewsOwnBounds)
{
    Scrolled clips(true, {60, 10, 100, 50});
    clips.child.Repaint({-5, 0, 10, 10}); // pixels round the child that its parent draws
    ASSERT_EQ(clips.host.asked.size(), 1u);
    EXPECT_EQ(clips.host.asked[0], (RectI{75, 30, 10, 10}));
}

TEST(RequestCut, TheRootsOwnBoundsCutToo)
{
    Scrolled clips(true, {0, 0, 100, 100});
    clips.parent.SetBounds({250, 250, 100, 100}); // half out of the root
    clips.host.asked.clear();
    clips.child.Repaint();
    ASSERT_EQ(clips.host.asked.size(), 1u);
    EXPECT_EQ(clips.host.asked[0], (RectI{250, 250, 50, 50}));
}

TEST(RequestCut, AZoomedTreeIsCutInsideAndThenThroughTheZoomsParents)
{
    for (const bool does_clip : {true, false})
    {
        CutHost    host(does_clip);
        view::View root;
        root.SetBounds({500, 300});
        root.SetHost(&host);
        view::View content;
        content.SetBounds({200, 100});
        view::View probe;
        probe.SetBounds({190, 50, 20, 20}); // 10 of its 20 columns past the content's edge
        content.AddChild(probe);
        view::ZoomView zoom{content, 2.0f};
        zoom.SetBounds({10, 10, 400, 200});
        root.AddChild(zoom);
        host.asked.clear();
        probe.Repaint();
        ASSERT_EQ(host.asked.size(), 1u);
        // Scaled by 2 and a pixel more each way, then moved to the zoom's place: the whole probe is 40 wide, the part
        // inside the content 20.
        EXPECT_EQ(host.asked[0], does_clip ? (RectI{389, 109, 22, 42}) : (RectI{389, 109, 42, 42}));
    }
}

} // namespace
