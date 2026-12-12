// The accounting of a partial present (window/PartialPresent.h), which needs no window, no GPU and no display and so is
// held on every platform and in the builds with no GUI: for every back buffer age from 1 to the most kept, the part
// copied is exactly the change of this frame and of every frame the back buffer missed, held pixel by pixel; and every
// doubt - an age of 0 or past the most kept, a first frame, a resize, a change not known, too few frames known since
// the accounting started over - presents the whole surface.
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "PartialPresent.h"

using reckless::gfx::PointI;
using reckless::gfx::RectI;
using reckless::window::kMostBackBufferAge;
using reckless::window::PartialPresent;
using reckless::window::PresentPlan;

namespace
{
constexpr int kWidth  = 64; ///< the surface's width in these cases, in pixels.
constexpr int kHeight = 48; ///< its height.

/** The surface's size. */
constexpr PointI kSize{kWidth, kHeight};

/** Which of the surface's pixels `rectangles` cover, one flag a pixel, row after row.
    @param rectangles  the rectangles
    @return            the flags */
std::vector<bool> Covered(const std::vector<RectI> &rectangles)
{
    std::vector<bool> covered(static_cast<std::size_t>(kWidth * kHeight), false);
    for (const RectI &rectangle : rectangles)
    {
        for (int y = rectangle.y(); y < rectangle.bottom(); ++y)
        {
            for (int x = rectangle.x(); x < rectangle.right(); ++x)
            {
                if (x >= 0 && y >= 0 && x < kWidth && y < kHeight)
                {
                    covered[static_cast<std::size_t>(y * kWidth + x)] = true;
                }
            }
        }
    }
    return covered;
}

/** A small change of frame `frame`, apart from every other frame's, so that a frame left out of a union is a gap.
    @param frame  the frame's number, 0 and on
    @return       its change */
std::vector<RectI> ChangeOfFrame(int frame)
{
    return {RectI{(frame * 7) % (kWidth - 6), (frame * 5) % (kHeight - 4), 6, 4}};
}

/** A present of `change` planned, as a presenter plans it.
    @param accounting       the accounting
    @param change           the frame's change
    @param back_buffer_age  the age the platform said
    @return                 the plan */
PresentPlan Planned(PartialPresent &accounting, const std::vector<RectI> &change, int back_buffer_age)
{
    return accounting.Planned(kSize, std::span<const RectI>(change), back_buffer_age);
}
} // namespace

TEST(PartialPresent, ForEveryAgeTheCopyIsExactlyTheChangeOfThisFrameAndOfEveryFrameTheBufferMissed)
{
    for (int age = 1; age <= kMostBackBufferAge; ++age)
    {
        PartialPresent accounting;
        // Enough frames presented, each with a change of its own, for a back buffer of this age to be known.
        const int known = kMostBackBufferAge + 2;
        for (int frame = 0; frame < known; ++frame)
        {
            Planned(accounting, ChangeOfFrame(frame), 1);
        }
        const std::vector<RectI> now  = ChangeOfFrame(known);
        const PresentPlan        plan = Planned(accounting, now, age);
        ASSERT_FALSE(plan.is_whole) << "age " << age;
        EXPECT_EQ(plan.back_buffer_age, age);
        std::vector<RectI> required = now;
        for (int missed = 1; missed < age; ++missed)
        {
            const std::vector<RectI> change = ChangeOfFrame(known - missed);
            required.insert(required.end(), change.begin(), change.end());
        }
        EXPECT_EQ(Covered(plan.copied), Covered(required))
            << "age " << age << ": this frame's change and the " << age - 1 << " frames' before it, and no more";
        EXPECT_EQ(Covered(plan.swap_damage), Covered(now)) << "the swap is told this frame's change alone";
    }
}

TEST(PartialPresent, AnAgeOfZeroOrPastTheMostKeptIsPresentedWhole)
{
    for (const int age : {0, -1, kMostBackBufferAge + 1, 100})
    {
        PartialPresent accounting;
        for (int frame = 0; frame < kMostBackBufferAge + 2; ++frame)
        {
            Planned(accounting, ChangeOfFrame(frame), 1);
        }
        const PresentPlan plan = Planned(accounting, ChangeOfFrame(9), age);
        EXPECT_TRUE(plan.is_whole) << "age " << age;
        EXPECT_TRUE(plan.copied.empty());
        EXPECT_TRUE(plan.swap_damage.empty()) << "a whole present swaps with no damage";
        EXPECT_EQ(plan.back_buffer_age, 0);
    }
}

TEST(PartialPresent, TheFirstFrameIsPresentedWholeWhateverTheAgeSays)
{
    for (int age = 0; age <= kMostBackBufferAge; ++age)
    {
        PartialPresent accounting;
        EXPECT_TRUE(Planned(accounting, ChangeOfFrame(0), age).is_whole) << "age " << age;
    }
}

TEST(PartialPresent, AnAgeOlderThanTheFramesKnownIsPresentedWhole)
{
    // Three frames known: the buffer that showed the third back is known, and one older is not.
    PartialPresent accounting;
    Planned(accounting, ChangeOfFrame(0), 0);
    Planned(accounting, ChangeOfFrame(1), 1);
    Planned(accounting, ChangeOfFrame(2), 1);
    EXPECT_EQ(accounting.FramesKnown(), 3);
    EXPECT_FALSE(Planned(accounting, ChangeOfFrame(3), 3).is_whole) << "the frame it holds is known";
    PartialPresent second;
    Planned(second, ChangeOfFrame(0), 0);
    Planned(second, ChangeOfFrame(1), 1);
    Planned(second, ChangeOfFrame(2), 1);
    EXPECT_TRUE(Planned(second, ChangeOfFrame(3), 4).is_whole) << "the frame it holds came before any known";
}

TEST(PartialPresent, AResizeStartsTheAccountingOver)
{
    PartialPresent accounting;
    for (int frame = 0; frame < kMostBackBufferAge + 1; ++frame)
    {
        Planned(accounting, ChangeOfFrame(frame), 1);
    }
    const std::vector<RectI> change = ChangeOfFrame(7);
    EXPECT_TRUE(accounting.Planned(PointI{kWidth + 1, kHeight}, std::span<const RectI>(change), 1).is_whole)
        << "a surface of another size";
    EXPECT_EQ(accounting.FramesKnown(), 1) << "the frame at the new size is the one known";
    EXPECT_TRUE(accounting.Planned(PointI{kWidth + 1, kHeight}, std::span<const RectI>(change), 2).is_whole)
        << "a buffer from before the resize";
    EXPECT_FALSE(accounting.Planned(PointI{kWidth + 1, kHeight}, std::span<const RectI>(change), 1).is_whole)
        << "one shown since";
}

TEST(PartialPresent, ForgetStartsTheAccountingOverAsALossOrAMissedPresentDoes)
{
    PartialPresent accounting;
    for (int frame = 0; frame < kMostBackBufferAge + 1; ++frame)
    {
        Planned(accounting, ChangeOfFrame(frame), 1);
    }
    accounting.Forget();
    EXPECT_EQ(accounting.FramesKnown(), 0);
    EXPECT_TRUE(Planned(accounting, ChangeOfFrame(8), 1).is_whole) << "the first present after";
    EXPECT_TRUE(Planned(accounting, ChangeOfFrame(9), 2).is_whole) << "a buffer from before";
    EXPECT_FALSE(Planned(accounting, ChangeOfFrame(10), 1).is_whole) << "the buffer shown since";
}

TEST(PartialPresent, AChangeNotKnownIsPresentedWholeAndCountsAsTheWholeSurfaceAfter)
{
    PartialPresent accounting;
    for (int frame = 0; frame < kMostBackBufferAge + 1; ++frame)
    {
        Planned(accounting, ChangeOfFrame(frame), 1);
    }
    EXPECT_TRUE(accounting.Planned(kSize, std::nullopt, 1).is_whole) << "Present() with no change named";
    EXPECT_TRUE(Planned(accounting, ChangeOfFrame(20), 2).is_whole) << "a buffer that missed that frame";
    EXPECT_FALSE(Planned(accounting, ChangeOfFrame(21), 1).is_whole) << "one that showed it";
}

TEST(PartialPresent, AChangeThatCoversTheSurfaceIsPresentedWhole)
{
    PartialPresent accounting;
    Planned(accounting, ChangeOfFrame(0), 0);
    const std::vector<RectI> whole{RectI{-4, -4, kWidth + 8, kHeight + 8}};
    EXPECT_TRUE(Planned(accounting, whole, 1).is_whole);
}

TEST(PartialPresent, TheChangeIsCutToTheSurface)
{
    PartialPresent accounting;
    Planned(accounting, ChangeOfFrame(0), 0);
    const std::vector<RectI> change{RectI{kWidth - 4, kHeight - 2, 10, 10}, RectI{kWidth + 5, 0, 4, 4}};
    const PresentPlan        plan = Planned(accounting, change, 1);
    ASSERT_FALSE(plan.is_whole);
    EXPECT_EQ(plan.copied, std::vector<RectI>({RectI{kWidth - 4, kHeight - 2, 4, 2}}));
    EXPECT_EQ(plan.swap_damage, plan.copied);
}

TEST(PartialPresent, NothingChangedCopiesOnlyWhatTheBufferMissed)
{
    PartialPresent accounting;
    Planned(accounting, ChangeOfFrame(0), 0);
    Planned(accounting, ChangeOfFrame(1), 1);
    const PresentPlan plan = Planned(accounting, {}, 2);
    ASSERT_FALSE(plan.is_whole);
    EXPECT_EQ(Covered(plan.copied), Covered(ChangeOfFrame(1)));
    EXPECT_TRUE(plan.swap_damage.empty());
}

TEST(PartialPresent, TheEnvironmentTurnsItOffWithOffAndNothingElse)
{
    using reckless::window::IsPartialPresentForcedOff;
    EXPECT_TRUE(IsPartialPresentForcedOff(std::optional<std::string>("off")));
    EXPECT_FALSE(IsPartialPresentForcedOff(std::nullopt));
    EXPECT_FALSE(IsPartialPresentForcedOff(std::optional<std::string>("")));
    EXPECT_FALSE(IsPartialPresentForcedOff(std::optional<std::string>("OFF")));
    EXPECT_FALSE(IsPartialPresentForcedOff(std::optional<std::string>("on")));
}

TEST(PartialPresent, ARectangleIsCountedFromTheBottomLeftForTheSwap)
{
    using reckless::window::BottomUp;
    EXPECT_EQ(BottomUp(RectI{3, 0, 10, 4}, 100), (RectI{3, 96, 10, 4})) << "the top rows are the highest";
    EXPECT_EQ(BottomUp(RectI{0, 96, 10, 4}, 100), (RectI{0, 0, 10, 4})) << "the bottom rows are row 0 up";
    EXPECT_EQ(BottomUp(RectI{0, 0, 7, 100}, 100), (RectI{0, 0, 7, 100}));
}

TEST(PartialPresent, ASwapsDamageIsFourNumbersARectangleFromTheBottomLeft)
{
    using reckless::window::BottomUpDamage;
    const std::vector<RectI>  damage{RectI{5, 0, 20, 2}, RectI{0, 140, 10, 10}};
    std::vector<std::int32_t> numbers{99, 99};
    BottomUpDamage(damage, 150, numbers);
    EXPECT_EQ(numbers, (std::vector<std::int32_t>{5, 148, 20, 2, 0, 0, 10, 10}))
        << "a strip at the top is the top rows of GL's buffer, a square at the bottom its first rows";
    BottomUpDamage({}, 150, numbers);
    EXPECT_TRUE(numbers.empty());
}
