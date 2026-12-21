// A view's move of its kept pixels (View::MovePixels, docs/window/redraw.md, "Moving kept pixels"), the parts held on
// every platform with no window: the list's half (DirtyRegion::Move), which owes again where it went what was owed
// inside the moved area; and the view's half, which cuts the area to what shows, asks its host, declines where the host
// does (the default, so every platform and window that does not move), and asks for every view painted over the area
// where it stands and where its pixels went, through a zoom as well.
#include <gtest/gtest.h>

#include <algorithm>
#include <tuple>
#include <vector>

#include "DirtyRegion.h"
#include "View.h"
#include "ZoomView.h"

namespace
{
using reckless::gfx::PointF;
using reckless::gfx::PointI;
using reckless::gfx::RectF;
using reckless::gfx::RectI;
using reckless::window::DirtyRegion;
namespace view = reckless::view;

/** The rectangles in an order of their own, to compare two lists as sets. */
std::vector<RectI> Sorted(std::vector<RectI> rectangles)
{
    std::sort(rectangles.begin(), rectangles.end(), [](const RectI &a, const RectI &b) {
        return std::tuple(a.x(), a.y(), a.width(), a.height()) < std::tuple(b.x(), b.y(), b.width(), b.height());
    });
    return rectangles;
}

// ---- the list's half -----------------------------------------------------------------------------------------------

TEST(DirtyRegion, MoveCarriesPendingRequests)
{
    // Rectangles far enough apart that none joins another (the slack is 4,096 pixels of waste), so the list after the
    // move is exactly what the rule says.
    DirtyRegion region(DirtyRegion::kMostRectangles);
    region.SetBounds({4000, 4000});
    const RectI inside{1500, 100, 20, 20};
    const RectI outside{200, 2000, 20, 20};
    const RectI across{990, 3000, 20, 20};     // ten columns left of the area's edge and ten in it
    const RectI moved_out{2900, 1000, 20, 20}; // moved past the area's right edge, so it is owed nowhere new
    for (const RectI &request : {inside, outside, across, moved_out})
    {
        region.Add(request);
    }
    region.Move({1000, 0, 2000, 4000}, PointI{300, 0});
    const std::vector<RectI> expected = {
        inside, outside, across, moved_out, RectI{1800, 100, 20, 20}, RectI{1300, 3000, 10, 20}};
    EXPECT_EQ(Sorted(region.Take()), Sorted(expected))
        << "each request kept, the part inside the area owed again where it went, and nothing outside the area";
}

TEST(DirtyRegion, MoveCarriesPendingRequestsUpAndLeft)
{
    DirtyRegion region(DirtyRegion::kMostRectangles);
    region.SetBounds({4000, 4000});
    const RectI inside{1500, 1500, 20, 20};
    region.Add(inside);
    region.Move({1000, 1000, 2000, 2000}, PointI{-300, -400});
    EXPECT_EQ(Sorted(region.Take()), Sorted({inside, RectI{1200, 1100, 20, 20}}));
}

TEST(DirtyRegion, MoveOfOneRectangleJoinsTheMovedPart)
{
    DirtyRegion region(1);
    region.SetBounds({400, 300});
    region.Add({100, 100, 10, 10});
    region.Move({0, 0, 400, 300}, PointI{50, 0});
    const std::vector<RectI> taken = region.Take();
    ASSERT_EQ(taken.size(), 1u);
    EXPECT_EQ(taken[0], (RectI{100, 100, 60, 10}));
}

TEST(DirtyRegion, MoveOfAnEmptyListOwesNothing)
{
    DirtyRegion region(DirtyRegion::kMostRectangles);
    region.SetBounds({400, 300});
    region.Move({0, 0, 400, 300}, PointI{5, 0});
    EXPECT_TRUE(region.IsEmpty());
}

// ---- the view's half -----------------------------------------------------------------------------------------------

/** A host that records requests and moves, and takes a move or declines it as the test says. */
class MoveHost final : public view::Host
{
  public:
    void Invalidate(RectI area) override
    {
        asked.push_back(area);
    }

    bool DoesClipInvalidations() const override
    {
        return true;
    }

    bool MovePixels(RectF root_area, PointF root_offset) override
    {
        moves.push_back({root_area, root_offset});
        return does_take;
    }

    struct Move
    {
        RectF  area;
        PointF offset;
    };

    bool               does_take{true}; ///< whether a move is taken
    std::vector<RectI> asked;
    std::vector<Move>  moves;
};

/** A host that keeps no list: the default Host::MovePixels, which every host but Linux's list-keeping window has. */
class PlainHost final : public view::Host
{
  public:
    void Invalidate(RectI area) override
    {
        asked.push_back(area);
    }

    bool DoesClipInvalidations() const override
    {
        return true;
    }

    std::vector<RectI> asked;
};

/** A root of 300 by 300 holding a parent at (20, 20), 100 by 100, which holds the mover and three views beside it: one
    painted before it and two after, one of those over it and one not; and the parent's later sibling over all. */
template <class Host> struct Tree
{
    explicit Tree(RectI mover_bounds = {0, 0, 100, 100})
    {
        root.SetBounds({300, 300});
        root.SetHost(&host);
        parent.SetBounds({20, 20, 100, 100});
        before.SetBounds({0, 0, 50, 50});
        mover.SetBounds(mover_bounds);
        over.SetBounds({60, 10, 20, 20});
        beside.SetBounds({0, 0, 1, 1});
        uncle.SetBounds({100, 100, 30, 30}); // in the root: over the parent's corner, (80, 80) to (100, 100) in it
        root.AddChild(parent);
        parent.AddChild(before);
        parent.AddChild(mover);
        parent.AddChild(over);
        parent.AddChild(beside);
        root.AddChild(uncle);
        beside.SetVisible(false);
        host.asked.clear(); // laying the tree out asked for what it asked for
    }

    Host       host;
    view::View root;
    view::View parent;
    view::View before;
    view::View mover;
    view::View over;
    view::View beside;
    view::View uncle;
};

TEST(MovePixels, TheDefaultHostDeclinesAndNothingIsAsked)
{
    Tree<PlainHost> tree;
    EXPECT_FALSE(tree.mover.MovePixels(tree.mover.LocalBounds(), PointF{-4.0f, 0.0f}));
    EXPECT_TRUE(tree.host.asked.empty()) << "a decline asks for nothing: the caller repaints";
}

TEST(MovePixels, AHostThatDeclinesAsksForNothing)
{
    Tree<MoveHost> tree;
    tree.host.does_take = false;
    EXPECT_FALSE(tree.mover.MovePixels(tree.mover.LocalBounds(), PointF{-4.0f, 0.0f}));
    EXPECT_EQ(tree.host.moves.size(), 1u);
    EXPECT_TRUE(tree.host.asked.empty()) << "the views over the area are not asked for: nothing moved";
}

TEST(MovePixels, TheAreaGoesUpCutToTheViewAndWhatShows)
{
    Tree<MoveHost> tree(RectI{60, 40, 100, 50}); // 40 of its 100 columns show in the parent
    EXPECT_TRUE(tree.mover.MovePixels({-10, 0, 200, 50}, PointF{-3.0f, 0.0f}));
    ASSERT_EQ(tree.host.moves.size(), 1u);
    EXPECT_EQ(tree.host.moves[0].area, (RectF{80.0f, 60.0f, 40.0f, 50.0f}))
        << "cut to the mover's own bounds, which clip what it draws, then to the parent's, in the root's coordinates";
    EXPECT_EQ(tree.host.moves[0].offset, (PointF{-3.0f, 0.0f}));
}

TEST(MovePixels, AnAreaThatDoesNotShowIsDeclined)
{
    Tree<MoveHost> tree(RectI{150, 0, 100, 100}); // wholly outside the parent
    EXPECT_FALSE(tree.mover.MovePixels(tree.mover.LocalBounds(), PointF{1.0f, 0.0f}));
    EXPECT_TRUE(tree.host.moves.empty());
}

TEST(MovePixels, AHiddenViewOrParentDeclines)
{
    Tree<MoveHost> tree;
    tree.mover.SetVisible(false);
    EXPECT_FALSE(tree.mover.MovePixels(tree.mover.LocalBounds(), PointF{1.0f, 0.0f}));
    tree.mover.SetVisible(true);
    tree.parent.SetVisible(false);
    EXPECT_FALSE(tree.mover.MovePixels(tree.mover.LocalBounds(), PointF{1.0f, 0.0f}));
    EXPECT_TRUE(tree.host.moves.empty());
    view::View alone;
    alone.SetBounds({10, 10});
    EXPECT_FALSE(alone.MovePixels(alone.LocalBounds(), PointF{1.0f, 0.0f})) << "in no host's tree";
}

TEST(MovePixels, ALaterSiblingOverTheAreaIsRepaintedWhereItStandsAndWhereItsPixelsWent)
{
    Tree<MoveHost> tree;
    ASSERT_TRUE(tree.mover.MovePixels(tree.mover.LocalBounds(), PointF{-5.0f, 0.0f}));
    // `over` stands at (60, 10) 20 by 20 in the parent, (80, 30) in the root; its last frame's pixels went 5 left. The
    // uncle covers the parent's corner from (80, 80), (100, 100) in the root, and its pixels went 5 left too. The view
    // painted before the mover, and the hidden one after it, are not asked for.
    const std::vector<RectI> expected = {RectI{80, 30, 20, 20}, RectI{75, 30, 20, 20}, RectI{100, 100, 20, 20},
                                         RectI{95, 100, 20, 20}};
    EXPECT_EQ(Sorted(tree.host.asked), Sorted(expected));
}

TEST(MovePixels, TheStandingViewsPixelsAreCutToTheArea)
{
    Tree<MoveHost> tree;
    ASSERT_TRUE(tree.mover.MovePixels({0, 0, 70, 100}, PointF{30.0f, 0.0f}));
    // `over` crosses the area from 60 to 70 in the parent; its pixels went to 90 to 100, outside the area, so they were
    // not moved and nothing is owed there.
    EXPECT_EQ(Sorted(tree.host.asked), Sorted({RectI{80, 30, 10, 20}}));
}

TEST(MovePixels, AZoomScalesTheAreaAndTheOffsetAndRoundsNeither)
{
    MoveHost   host;
    view::View root;
    root.SetBounds({500, 300});
    root.SetHost(&host);
    view::View content;
    content.SetBounds({200, 100});
    view::View lanes;
    lanes.SetBounds({11, 0, 150, 100});
    content.AddChild(lanes);
    view::ZoomView zoom{content, 1.5f};
    zoom.SetBounds({10, 10, 300, 150});
    root.AddChild(zoom);
    view::View toast;
    toast.SetBounds({100, 100, 40, 20}); // over the zoom, in the root
    root.AddChild(toast);
    host.asked.clear();
    ASSERT_TRUE(lanes.MovePixels(lanes.LocalBounds(), PointF{-2.0f, 0.0f}));
    ASSERT_EQ(host.moves.size(), 1u);
    EXPECT_EQ(host.moves[0].area, (RectF{26.5f, 10.0f, 225.0f, 150.0f})) << "11 to 161 at 1.5, from the zoom's 10";
    EXPECT_EQ(host.moves[0].offset, (PointF{-3.0f, 0.0f}));
    // The toast over the zoom stands, at (100, 100) 40 by 20, and its pixels went 3 left.
    EXPECT_EQ(Sorted(host.asked), Sorted({RectI{100, 100, 40, 20}, RectI{97, 100, 40, 20}}));
}

TEST(MovePixels, AZoomOfAHostThatDeclinesDeclines)
{
    PlainHost  host;
    view::View root;
    root.SetBounds({500, 300});
    root.SetHost(&host);
    view::View content;
    content.SetBounds({200, 100});
    view::ZoomView zoom{content, 2.0f};
    zoom.SetBounds({0, 0, 400, 200});
    root.AddChild(zoom);
    host.asked.clear();
    EXPECT_FALSE(content.MovePixels(content.LocalBounds(), PointF{1.0f, 0.0f}));
    EXPECT_TRUE(host.asked.empty());
}

} // namespace
