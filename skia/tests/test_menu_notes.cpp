// A menu note (view::MenuItem::is_note) painted on Skia: its text is in the ordinary ink, readable on the menu's fill
// at the 4.5:1 text needs, while a disabled entry beside it stays in the dim ink. The contrast is measured from the
// pixels the menu painted, as WCAG 2 defines it (the relative luminance of the brightest and the darkest of them),
// not read from the style's colors.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "include/core/SkBitmap.h"
#include "include/core/SkCanvas.h"
#include "include/core/SkSurface.h"

#include "Menu.h"
#include "SkiaCanvas.h"
#include "View.h"

#include <gtest/gtest.h>

namespace
{
using namespace reckless;

std::vector<std::uint8_t> ReadFile(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

/** The faces the menu's text is drawn in, loaded once. */
void LoadFaces()
{
    static const bool loaded = [] {
        gfx::SetSerifFaces(ReadFile(RECKLESS_ASSETS_DIR "/fonts/NotoSerif-Regular.ttf"),
                           ReadFile(RECKLESS_ASSETS_DIR "/fonts/NotoSerif-Bold.ttf"));
        return true;
    }();
    (void)loaded;
}

/** A host with popups that only keeps the content: it measures text as Skia draws it. */
class PopupHost final : public view::Host
{
  public:
    class Handle final : public view::Popup
    {
      public:
        bool Contains(gfx::PointI) const override
        {
            return false;
        }
    };

    void Invalidate(gfx::RectI) override
    {
    }

    float TextWidth(const gfx::Font &font, std::string_view text) const override
    {
        return gfx::MeasureText(font, text);
    }

    void CallSoon(std::function<void()> call) override
    {
        call();
    }

    std::unique_ptr<view::Popup> OpenPopup(view::View &content, gfx::PointI, std::function<void(gfx::PointI)>,
                                           bool) override
    {
        content.SetHost(this);
        return std::make_unique<Handle>();
    }
};

/** WCAG 2's relative luminance of an sRGB color.
    @param color  the color
    @return       0 for black to 1 for white */
double RelativeLuminance(SkColor color)
{
    const auto linear = [](unsigned channel) {
        const double c = static_cast<double>(channel) / 255.0;
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(SkColorGetR(color)) + 0.7152 * linear(SkColorGetG(color)) +
           0.0722 * linear(SkColorGetB(color));
}

/** WCAG 2's contrast ratio of two colors.
    @param a  a color
    @param b  another
    @return   from 1 (the same luminance) to 21 */
double Contrast(SkColor a, SkColor b)
{
    const double la = RelativeLuminance(a);
    const double lb = RelativeLuminance(b);
    return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

/** A rendered menu: its rows painted on a surface the size of the menu, a pixel reader beside it. */
struct RenderedMenu
{
    PopupHost                          host;
    view::Host                        *anchor_host{&host};
    view::View                         anchor;
    std::unique_ptr<view::MenuSession> session;
    sk_sp<SkSurface>                   surface;
    SkBitmap                           bitmap;

    explicit RenderedMenu(std::vector<view::MenuItem> items, int hovered_y = -1)
    {
        anchor.SetBounds({300, 200});
        anchor.SetHost(&host);
        session = view::MenuSession::Open(anchor, std::move(items), view::MenuStyle{}, {0, 0}, [](int) {});
        EXPECT_NE(session, nullptr);
        view::Menu &menu = session->menu();
        if (hovered_y >= 0)
        {
            view::MouseEvent move;
            move.position = {10.0f, static_cast<float>(hovered_y)};
            menu.MouseMove(move);
        }
        surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(menu.width(), menu.height()));
        gfx::SkiaCanvas canvas(*surface->getCanvas());
        view::PaintTree(menu, canvas);
        bitmap.allocPixels(SkImageInfo::MakeN32Premul(menu.width(), menu.height()));
        surface->readPixels(bitmap, 0, 0);
    }

    ~RenderedMenu()
    {
        session.reset();
        anchor.SetHost(nullptr);
    }

    /** The pixel furthest in luminance from `background` within `row`: the text's ink where its stems are whole.
        @param row         the row's bounds in the menu's coordinates
        @param background  the fill the text is on
        @return            that pixel's color */
    SkColor InkIn(gfx::RectI row, SkColor background) const
    {
        SkColor best          = background;
        double  best_contrast = 1.0;
        for (int y = row.y(); y < row.bottom(); ++y)
        {
            for (int x = row.x(); x < row.right(); ++x)
            {
                const SkColor pixel    = bitmap.getColor(x, y);
                const double  contrast = Contrast(pixel, background);
                if (contrast > best_contrast)
                {
                    best_contrast = contrast;
                    best          = pixel;
                }
            }
        }
        return best;
    }
};

SkColor Sk(gfx::Color c)
{
    return SkColorSetARGB(c.alpha(), c.red(), c.green(), c.blue());
}

view::MenuItem Entry(std::string text, int id, bool enabled)
{
    view::MenuItem item;
    item.text    = std::move(text);
    item.id      = id;
    item.enabled = enabled;
    return item;
}

view::MenuItem Note(std::string text)
{
    view::MenuItem item;
    item.text    = std::move(text);
    item.is_note = true;
    return item;
}
} // namespace

TEST(MenuNotesOnSkia, ANotesPaintedTextContrastsWithTheFillAtFourAndAHalfToOneAndADisabledEntryStaysDim)
{
    LoadFaces();
    const view::MenuStyle style;
    RenderedMenu  m({Entry("Command", 1, true), Note("Drawn by the processor"), Entry("Unavailable", 2, false)});
    const SkColor fill = Sk(style.background);
    // The row's right margin, past every face's text, is the fill: the ground the ink is measured against.
    const gfx::RectI first_row = m.session->menu().RowBounds(0);
    ASSERT_EQ(m.bitmap.getColor(first_row.right() - 3, first_row.y() + 2), fill) << "the fill where none is inked";

    const SkColor note_ink     = m.InkIn(m.session->menu().RowBounds(1), fill);
    const SkColor disabled_ink = m.InkIn(m.session->menu().RowBounds(2), fill);
    const double  note_ratio   = Contrast(note_ink, fill);
    const double  dim_ratio    = Contrast(disabled_ink, fill);
    RecordProperty("note_painted_contrast", std::to_string(note_ratio));
    RecordProperty("disabled_painted_contrast", std::to_string(dim_ratio));
    std::printf("measured: note %.2f:1, disabled entry %.2f:1 (the style's own: text %.2f:1, disabled_text %.2f:1)\n",
                note_ratio, dim_ratio, Contrast(Sk(style.text), fill), Contrast(Sk(style.disabled_text), fill));
    EXPECT_GE(note_ratio, 4.5) << "a note is read, so its ink clears the text floor on the painted fill";
    EXPECT_LT(dim_ratio, 4.5) << "a disabled entry is dim by design";
    EXPECT_GT(note_ratio, dim_ratio);
    EXPECT_TRUE(SkColorGetR(disabled_ink) <= SkColorGetR(Sk(style.disabled_text)) + 2 &&
                SkColorGetR(disabled_ink) + 40 >= SkColorGetR(Sk(style.disabled_text)))
        << "the disabled entry's text is painted in disabled_text";
}

TEST(MenuNotesOnSkia, TheRowUnderThePointerIsLitButANoteIsNot)
{
    LoadFaces();
    const view::MenuStyle style;
    const SkColor         fill = Sk(style.background);
    // The pointer on the note's row (row 1: the border and one 22 px row down, into the second).
    RenderedMenu     m({Entry("Command", 1, true), Note("Drawn by the processor")},
                       style.border_width + style.row_height + 5);
    const gfx::RectI note_row = m.session->menu().RowBounds(1);
    EXPECT_EQ(m.session->menu().hovered_row(), -1);
    EXPECT_EQ(m.bitmap.getColor(note_row.right() - 3, note_row.y() + 2), fill) << "the note's row has no highlight";
    EXPECT_GE(Contrast(m.InkIn(note_row, fill), fill), 4.5);

    RenderedMenu     lit({Entry("Command", 1, true), Note("Drawn by the processor")}, style.border_width + 5);
    const gfx::RectI command_row = lit.session->menu().RowBounds(0);
    EXPECT_EQ(lit.session->menu().hovered_row(), 0);
    EXPECT_EQ(lit.bitmap.getColor(command_row.right() - 3, command_row.y() + 2), Sk(style.highlight))
        << "a command under the pointer is lit, so the check above could have failed";
}
