// The two promises of a window that paints a list of rectangles (docs/window/redraw.md), held with no window: the
// window paints every pixel of every rectangle of its list and no pixel outside them (window/RegionPaint.h, checked
// against a sentinel at four scales), and a view asks for every pixel whose look it changes (window/RetainedPicture.h,
// UnaskedChanges, checked with a view that asks for too little).
#include <cmath>
#include <cstdint>
#include <memory>
#include <random>
#include <vector>

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkSurface.h"

#include "DirtyRegion.h"
#include "RegionPaint.h"
#include "RetainedPicture.h"
#include "View.h"

#include <gtest/gtest.h>

namespace
{
using namespace reckless;
using gfx::Color;
using gfx::RectI;
using window::DirtyRegion;
using window::RetainedPicture;

constexpr std::uint32_t kSentinel = 0xffff00ffu; // magenta: no view here draws it, nor a blend with it
constexpr std::uint32_t kGround   = 0xff204060u;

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

/** A host that hands every request to a picture, and cuts as a window with a list does. */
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
};

/** The pixels a design rectangle covers at a scale, worked out apart from the code under test, in doubles. */
RectI PixelsOf(RectI design, double scale)
{
    return RectI::LeftTopRightBottom(
        static_cast<int>(std::floor(design.x() * scale)), static_cast<int>(std::floor(design.y() * scale)),
        static_cast<int>(std::ceil(design.right() * scale)), static_cast<int>(std::ceil(design.bottom() * scale)));
}

/** A pixel as Skia's ARGB color: the surface's own byte order (RGBA on one platform, BGRA on another) is not the
 * test's. */
std::uint32_t PixelAt(const SkBitmap &bitmap, int x, int y)
{
    return static_cast<std::uint32_t>(bitmap.getColor(x, y));
}

/** A root 200 by 160 whose size is a whole number of pixels at each scale the tests use. */
RectI RootSize()
{
    return RectI{200, 160};
}

RectI RandomRectangle(std::mt19937 &random)
{
    std::uniform_int_distribution<int> x(-5, 195);
    std::uniform_int_distribution<int> y(-5, 155);
    std::uniform_int_distribution<int> w(1, 60);
    std::uniform_int_distribution<int> h(1, 50);
    return RectI{x(random), y(random), w(random), h(random)};
}

const double kScales[] = {1.0, 1.25, 1.5, 2.0};

// ---- the window's promise
// ---------------------------------------------------------------------------------------------

TEST(RegionPaint, PaintsEveryPixelOfEveryRectangleAndNothingElse)
{
    std::mt19937 random(7);
    for (const double scale : kScales)
    {
        Plate ground(kGround);
        ground.SetBounds(RootSize());
        const RectI pixels = PixelsOf(RootSize(), scale);
        for (int trial = 0; trial < 40; ++trial)
        {
            SkBitmap bitmap;
            bitmap.allocPixels(SkImageInfo::MakeN32Premul(pixels.width(), pixels.height()));
            bitmap.eraseColor(kSentinel);
            sk_sp<SkSurface>   surface = SkSurfaces::WrapPixels(bitmap.info(), bitmap.getPixels(), bitmap.rowBytes());
            std::vector<RectI> list;
            const int          count = 1 + static_cast<int>(random() % 6); // overlapping ones among them
            for (int i = 0; i < count; ++i)
            {
                list.push_back(RandomRectangle(random).Intersection(RootSize()));
            }
            window::PaintRectangles(*surface, ground, static_cast<float>(scale), list, false);
            for (int y = 0; y < pixels.height(); ++y)
            {
                for (int x = 0; x < pixels.width(); ++x)
                {
                    bool is_inside = false;
                    for (const RectI &rectangle : list)
                    {
                        if (!rectangle.IsEmpty())
                        {
                            is_inside = is_inside || PixelsOf(rectangle, scale).Contains(gfx::PointI{x, y});
                        }
                    }
                    ASSERT_EQ(PixelAt(bitmap, x, y), is_inside ? kGround : kSentinel)
                        << "scale " << scale << " trial " << trial << " pixel " << x << "," << y;
                }
            }
        }
    }
}

TEST(RegionPaint, AClearingPaintLeavesTheCornersOfARootTransparent)
{
    Plate ground(kGround);
    ground.SetBounds({20, 20});
    SkBitmap bitmap;
    bitmap.allocPixels(SkImageInfo::MakeN32Premul(20, 20));
    bitmap.eraseColor(kSentinel);
    sk_sp<SkSurface> surface = SkSurfaces::WrapPixels(bitmap.info(), bitmap.getPixels(), bitmap.rowBytes());
    const RectI      one[]   = {{0, 0, 10, 10}};
    window::PaintRectangles(*surface, ground, 1.0f, one, true);
    EXPECT_EQ(PixelAt(bitmap, 5, 5), kGround);
    EXPECT_EQ(PixelAt(bitmap, 15, 15), kSentinel) << "outside the rectangle nothing is touched";

    // A root that draws nothing shows what clearing did.
    view::View blank;
    blank.SetBounds({20, 20});
    window::PaintRectangles(*surface, blank, 1.0f, one, true);
    EXPECT_EQ(PixelAt(bitmap, 5, 5), 0u);
    EXPECT_EQ(PixelAt(bitmap, 15, 15), kSentinel);
}

TEST(RetainedPicture, PaintsTheListItIsGivenAndCountsIt)
{
    std::mt19937 random(11);
    for (const double scale : kScales)
    {
        for (int trial = 0; trial < 20; ++trial)
        {
            Plate ground(kGround);
            ground.SetBounds(RootSize());
            RetainedPicture picture(ground, static_cast<float>(scale));
            picture.Fill(kSentinel);
            DirtyRegion expected(DirtyRegion::kMostRectangles);
            expected.SetBounds(RootSize());
            const int count = 1 + static_cast<int>(random() % 8);
            for (int i = 0; i < count; ++i)
            {
                const RectI request = RandomRectangle(random);
                picture.Invalidate(request);
                expected.Add(request);
            }
            const std::vector<RectI> list   = expected.Take();
            const auto               counts = picture.Paint();
            if (list.empty())
            {
                EXPECT_EQ(counts.frames, 0u);
                continue;
            }
            EXPECT_EQ(counts.frames, 1u);
            EXPECT_EQ(counts.rectangles, list.size());
            std::uint64_t   inside = 0;
            const SkBitmap &image  = picture.image();
            for (int y = 0; y < image.height(); ++y)
            {
                for (int x = 0; x < image.width(); ++x)
                {
                    bool is_inside = false;
                    for (const RectI &rectangle : list)
                    {
                        is_inside = is_inside || PixelsOf(rectangle, scale).Contains(gfx::PointI{x, y});
                    }
                    ASSERT_EQ(PixelAt(image, x, y), is_inside ? kGround : kSentinel)
                        << "scale " << scale << " trial " << trial << " pixel " << x << "," << y;
                    inside += is_inside ? 1 : 0;
                }
            }
            EXPECT_LE(inside, counts.pixels) << "overlapping rectangles are painted, and counted, twice";
            std::uint64_t sum = 0;
            for (const RectI &rectangle : list)
            {
                const RectI p = PixelsOf(rectangle, scale);
                sum += static_cast<std::uint64_t>(p.width()) * static_cast<std::uint64_t>(p.height());
            }
            EXPECT_EQ(counts.pixels, sum);
        }
    }
}

TEST(RetainedPicture, ATreeOfPlainRectanglesOnWholePixelsIsTheBytesOfAWholePaint)
{
    for (const double scale : {1.0, 2.0})
    {
        Plate root(kGround);
        Plate a(0xffc08040u);
        Plate b(0xff40c080u);
        Plate c(0xff8040c0u);
        root.SetBounds(RootSize());
        a.SetBounds({10, 10, 50, 30});
        b.SetBounds({40, 20, 70, 60});
        c.SetBounds({150, 100, 45, 55});
        root.AddChild(a);
        root.AddChild(b);
        root.AddChild(c);

        RetainedPicture whole(root, static_cast<float>(scale));
        whole.Invalidate(RootSize());
        whole.Paint();

        RetainedPicture pieces(root, static_cast<float>(scale));
        pieces.Fill(kSentinel);
        // The root cut into overlapping tiles, each painted by itself.
        for (int y = 0; y < 160; y += 35)
        {
            for (int x = 0; x < 200; x += 45)
            {
                pieces.Invalidate({x, y, 55, 45});
            }
        }
        pieces.Paint();
        for (int y = 0; y < whole.image().height(); ++y)
        {
            for (int x = 0; x < whole.image().width(); ++x)
            {
                ASSERT_EQ(PixelAt(pieces.image(), x, y), PixelAt(whole.image(), x, y))
                    << "scale " << scale << " pixel " << x << "," << y;
            }
        }
    }
}

// ---- the views' promise
// -----------------------------------------------------------------------------------------------

/** A root with a ground and a plate at (20, 20), 100 by 60, whose requests reach a picture. */
struct Scene
{
    Scene() : ground(kGround), plate(0xff804020u)
    {
        ground.SetBounds(RootSize());
        picture_holder = std::make_unique<RetainedPicture>(ground);
        picture        = picture_holder.get();
        plate.SetBounds({20, 20, 100, 60});
        ground.AddChild(plate);
        host.picture = picture_holder.get();
        ground.SetHost(&host);
        picture->Invalidate(RootSize());
        picture->Paint();
    }

    // The members go in reverse: the picture and the host first, then the plate, which leaves the ground and repaints
    // through the ground's host. Detached here, that repaint reaches no host that is already gone.
    ~Scene()
    {
        ground.SetHost(nullptr);
    }

    Scene(const Scene &)            = delete;
    Scene &operator=(const Scene &) = delete;

    Plate                            ground;
    Plate                            plate;
    PictureHost                      host;
    std::unique_ptr<RetainedPicture> picture_holder; ///< made once the root has its size
    RetainedPicture                 *picture{nullptr};
};

TEST(RetainedPicture, TheCheckFindsAViewThatAsksForTooLittle)
{
    Scene scene;
    EXPECT_TRUE(scene.picture->UnaskedChanges().empty()) << "the first call only keeps a whole paint";
    scene.plate.SetColorValue(0xff20a040u);
    scene.plate.Repaint({0, 0, 50, 60}); // the left half of the plate
    const auto unasked = scene.picture->UnaskedChanges();
    ASSERT_EQ(unasked.size(), 1u);
    EXPECT_EQ(unasked[0], (RectI{70, 20, 50, 60})) << "the other half";
    EXPECT_TRUE(scene.picture->UnaskedChanges().empty()) << "each call holds the changes since the last";
}

TEST(RetainedPicture, AViewThatAsksForAllOfItselfIsFound)
{
    Scene scene;
    (void)scene.picture->UnaskedChanges();
    scene.plate.SetColorValue(0xff20a040u);
    scene.plate.Repaint();
    EXPECT_TRUE(scene.picture->UnaskedChanges().empty());
}

TEST(RetainedPicture, AViewThatDidNotChangeNamesNothingWhateverIsAskedOrNot)
{
    Scene scene;
    (void)scene.picture->UnaskedChanges();
    EXPECT_TRUE(scene.picture->UnaskedChanges().empty()) << "nothing changed and nothing asked";
    scene.plate.Repaint({0, 0, 10, 10});
    EXPECT_TRUE(scene.picture->UnaskedChanges().empty()) << "nothing changed, something asked";
}

TEST(RetainedPicture, ARequestForWhatIsNotShownDoesNotCoverAChange)
{
    Scene scene;
    (void)scene.picture->UnaskedChanges();
    scene.plate.SetColorValue(0xff20a040u);
    scene.plate.Repaint({500, 500, 10, 10}); // wholly outside, so the host's cut asks for nothing
    EXPECT_EQ(scene.picture->UnaskedChanges().size(), 1u);
}

} // namespace
