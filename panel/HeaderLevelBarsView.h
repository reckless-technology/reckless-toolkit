#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <string_view>

#include "Canvas.h"
#include "Color.h"
#include "Geometry.h"
#include "LevelBarsView.h"
#include "LevelMeterView.h"
#include "LookDrawing.h"
#include "LookMeters.h"
#include "LookMetrics.h"
#include "PanelView.h"
#include "View.h"

namespace reckless::panel
{
/**
    The Standalone's IN and OUT level bars in a panel's header: two thin horizontal peak bars, IN over OUT, on one
    small dark screen the height of the gear beside it, right of the title and its version stamp and left of the gear
    (SettingsPlateView). The level bargraph's face in a header's room (LevelBarsView, turned on its side): the same
    scale - LevelMeterView's kMinDb to kMaxDb, read six decibels over the digital level, linear in decibels - the same
    two readings per bar, in the same ballistics (BarReading: the bar takes a peak at once and discharges with no hold,
    a peak line holds it a second and then discharges), cream to the 0 and red over it, the line in its zone's color.

    The view is laid out as a slot - the header's width from the title's start to the gear - and draws only the screen
    the slot has room for: measured on every paint from the header's own text (look::TitleRight: the title, the
    version stamp and the badge), the screen takes what is left of the slot short of the text and the gear by kEdgeGap,
    up to kMaxScreenWidth. So a header too full for the bars - a long title, a version, an UPDATE or DEMO badge on a
    narrow panel - gets shorter bars and nothing else on it moves; the captions IN and OUT are left out when they
    would cost the bars more than kMinBarForCaptions; under kMinScreenWidth nothing is drawn. An instrument has no
    input: with `has_input` false the one bar, OUT, is shown alone.

    Advance() is fed what the audio device's callback held (view::IoLevels) once a display frame. The marks are drawn
    in the series' cream and red on a screen of their own near-black, whatever the plate, so the contrast does not
    depend on the plugin's anodizing.
*/
class HeaderLevelBarsView final : public view::View
{
  public:
    /** The screen's height, in design pixels: the gear's and the plates'. */
    static constexpr int kScreenHeight = look::kPlateHeight;
    /** The widest screen drawn, in design pixels. */
    static constexpr int kMaxScreenWidth = 132;
    /** The narrowest screen drawn, in design pixels; the slot has room for less and nothing is drawn. */
    static constexpr int kMinScreenWidth = 40;
    /** The clear space kept between the screen and the header's text at its left and the gear at its right, in design
        pixels. */
    static constexpr int kEdgeGap = 6;
    /** The screen's padding left and right, in design pixels. */
    static constexpr int kPadding = 5;
    /** A bar's thickness, in design pixels, in a row of kRowHeight. */
    static constexpr int kBarThickness = 6;
    /** A row's height, in design pixels: a bar and the air round it. */
    static constexpr int kRowHeight = 9;
    /** The gap between the two rows, in design pixels. */
    static constexpr int kRowGap = 2;
    /** The captions' column, in design pixels, with the gap after it. */
    static constexpr int kCaptionColumn = 26;
    /** The shortest a bar may be left, in design pixels, for the captions to be drawn at all. */
    static constexpr int kMinBarForCaptions = 40;
    /** The peak line's thickness, in design pixels. */
    static constexpr float kPeakLine = 2.0f;

    /** The screen's color: near-black, the same on every plate. */
    static constexpr gfx::Color kScreen{0xff12100e};

    /** The tooltip the screen carries. */
    static constexpr const char *kTooltip =
        "Level meters: what the audio device brings in (IN) and plays out (OUT), peaks held. Switch them off in the "
        "settings' View menu.";

    /** The bars, framed in `frame`.
        @param frame  the color of the screen's outline: the plugin's ink */
    explicit HeaderLevelBarsView(gfx::Color frame) : frame_(frame)
    {
        tooltip = kTooltip;
    }

    /** What the header says, so the screen can stop short of it: the title and its version stamp and badge, in the
        content area DrawTitle is given. Repaints on a change.
        @param title    the plugin's name
        @param version  the version stamp, empty for none
        @param badge    the badge after the stamp, empty for none
        @param content  the header's content area as DrawHeader gives DrawTitle, in the panel's design pixels */
    void SetHeaderText(std::string_view title, std::string_view version, std::string_view badge, gfx::RectI content)
    {
        if (title != title_ || version != version_ || badge != badge_ || !(content == content_))
        {
            title_   = std::string(title);
            version_ = std::string(version);
            badge_   = std::string(badge);
            content_ = content;
            Repaint();
        }
    }

    /** One display frame, `seconds` long, with the frame's held peaks (linear, 1.0 = 0 dBFS): each bar and line stepped
        in BarReading's ballistics. Repainted, and true, when a bar's end or a line moved half a pixel from where it was
        last painted.
        @param levels   the peaks since the last frame, from the audio device
        @param seconds  the frame's length, in seconds
        @return         true when something moved and the view was repainted */
    bool Advance(const view::IoLevels &levels, double seconds)
    {
        has_input_ = levels.has_input;
        bool moved = false;
        for (int b = 0; b < 2; ++b)
        {
            auto &bar = bars_[static_cast<std::size_t>(b)];
            bar.reading.Step(b == 0 ? levels.input : levels.output, seconds);
            const float level_px = LengthPixels(LevelMeterView::FaceDb(bar.reading.level.level()));
            const float peak_px  = LengthPixels(LevelMeterView::FaceDb(bar.reading.peak.level()));
            if (std::fabs(level_px - bar.painted_level_px) >= 0.5f || std::fabs(peak_px - bar.painted_peak_px) >= 0.5f)
            {
                bar.painted_level_px = level_px;
                bar.painted_peak_px  = peak_px;
                moved                = true;
            }
        }
        if (has_input_ != painted_has_input_)
        {
            painted_has_input_ = has_input_;
            moved              = true;
        }
        if (moved)
        {
            Repaint();
        }
        return moved;
    }

    /** A bar's level in the face's decibels.
        @param bar  0 for IN, 1 for OUT
        @return     the level, in the face's decibels; silence reads under the scale */
    double bar_db(int bar) const noexcept
    {
        return LevelMeterView::FaceDb(bars_[static_cast<std::size_t>(bar)].reading.level.level());
    }

    /** A bar's peak line in the face's decibels.
        @param bar  0 for IN, 1 for OUT
        @return     the line's level, in the face's decibels */
    double peak_db(int bar) const noexcept
    {
        return LevelMeterView::FaceDb(bars_[static_cast<std::size_t>(bar)].reading.peak.level());
    }

    /** The screen's width for a slot that ends `slot_right` and a text that ends `text_right`, in the same pixels: the
        room between them less kEdgeGap at each end, up to kMaxScreenWidth, and 0 when that is under kMinScreenWidth.
        @param text_right  where the header's text ends
        @param slot_right  where the slot ends: the gear's left edge
        @return            the screen's width, in design pixels; 0 for none */
    static int ScreenWidthFor(int text_right, int slot_right) noexcept
    {
        const int room = slot_right - text_right - 2 * kEdgeGap;
        return room < kMinScreenWidth ? 0 : std::min(room, kMaxScreenWidth);
    }

    /** The version stamp the header draws: `version`, or none while a badge shows and the stamp would leave the bars
        less than kMinScreenWidth of the room from the title to the gear - every Standalone shows its levels, so on a
        narrow header the stamp gives way to the badge, and nothing else moves.
        @param c          the canvas that measures the header's text
        @param title      the plugin's name
        @param version    the version stamp
        @param badge      the badge after it, empty for none
        @param content    the header's content area as DrawTitle is given it, in the panel's design pixels
        @param slot_right  where the bars' slot ends - the gear's left edge - in the same pixels
        @return           `version` or an empty view */
    static std::string_view VersionFor(gfx::Canvas &c, std::string_view title, std::string_view version,
                                       std::string_view badge, gfx::RectI content, int slot_right)
    {
        if (badge.empty() || version.empty())
        {
            return version;
        }
        return ScreenWidthFor(look::TitleRight(c, title, content, version, badge), slot_right) == 0 ? std::string_view()
                                                                                                    : version;
    }

    /** Whether a screen of `screen_width` carries the captions IN and OUT: when the bars keep at least
        kMinBarForCaptions after them.
        @param screen_width  the screen's width, in design pixels
        @return              true for captions */
    static bool HasCaptions(int screen_width) noexcept
    {
        return screen_width - 2 * kPadding - kCaptionColumn >= kMinBarForCaptions;
    }

    /** The screen the last paint drew, in the view's local pixels; empty before a paint, and when the slot was too
        small.
        @return  the screen's rectangle */
    gfx::RectI screen() const noexcept
    {
        return screen_;
    }

    /** The track the last paint drew for bar `bar`, in the view's local pixels; empty for none (IN's, when there is no
        input).
        @param bar  0 for IN, 1 for OUT
        @return     the track's rectangle */
    gfx::RectI track(int bar) const noexcept
    {
        return tracks_[static_cast<std::size_t>(bar)];
    }

    /** Whether the last paint drew the captions.
        @return  true when IN and OUT were printed */
    bool has_captions() const noexcept
    {
        return has_captions_;
    }

    /** Only the screen is the view's, so the title's row under the rest of the slot keeps the pointer.
        @param point  the point, in the view's coordinates
        @return       true inside the screen */
    bool HitTest(gfx::PointI point) const override
    {
        return !screen_.IsEmpty() && screen_.Contains(point);
    }

    /** The screen with its bars, peak lines and captions.
        @param c  the canvas, in the view's local pixels */
    void Paint(gfx::Canvas &c) override
    {
        screen_          = gfx::RectI{};
        tracks_          = {};
        has_captions_    = false;
        const auto local = LocalBounds();
        // Measured here, on the canvas that draws the header's text.
        const int text_right =
            look::TitleRight(c, title_, content_, VersionFor(c, title_, version_, badge_, content_, bounds().right()),
                             badge_) -
            bounds().x();
        const int width = ScreenWidthFor(text_right, local.right());
        if (width == 0)
        {
            return;
        }
        const auto screen = gfx::RectI{local.right() - kEdgeGap - width,
                                       local.y() + (local.height() - kScreenHeight) / 2, width, kScreenHeight};
        screen_           = screen;
        c.SetColor(kScreen);
        c.FillRoundedRect(screen.ToFloat(), kCorner);
        c.SetColor(frame_.WithAlpha(0.6f));
        c.DrawRoundedRect(screen.ToFloat().Reduced(0.6f), kCorner, 1.2f);

        const bool captions = HasCaptions(width);
        has_captions_       = captions;
        const int rows      = has_input_ ? 2 : 1;
        const int stack     = rows * kRowHeight + (rows - 1) * kRowGap;
        const int top       = screen.y() + (screen.height() - stack) / 2;
        const int left      = screen.x() + kPadding + (captions ? kCaptionColumn : 0);
        const int right     = screen.right() - kPadding;
        bar_length_         = static_cast<float>(right - left);
        for (int row = 0; row < rows; ++row)
        {
            const int  b     = has_input_ ? row : 1; // the output's bar alone when there is no input
            const int  row_y = top + row * (kRowHeight + kRowGap);
            const auto track = gfx::RectI{left, row_y + (kRowHeight - kBarThickness) / 2, right - left, kBarThickness};
            tracks_[static_cast<std::size_t>(b)] = track;
            DrawBar(c, bars_[static_cast<std::size_t>(b)], track);
            if (captions)
            {
                c.SetColor(look::colors::kInk.WithAlpha(0.8f));
                c.SetFont(gfx::Font(9.0f * look::kTextScale).Bold());
                c.DrawText(b == 0 ? "IN" : "OUT",
                           gfx::RectF{static_cast<float>(screen.x() + kPadding), static_cast<float>(row_y),
                                      static_cast<float>(kCaptionColumn - 4), static_cast<float>(kRowHeight)},
                           gfx::Justify::kCentredLeft);
            }
        }
    }

  private:
    static constexpr float kCorner = 4.0f; ///< the screen's corner radius, in design pixels

    /** One bar: its two readings and where it was last painted, in pixels from the bar's left. */
    struct Bar
    {
        BarReading reading;                 ///< the bar's and the line's levels
        float      painted_level_px{-1.0f}; ///< the bar's length when the view last asked to repaint
        float      painted_peak_px{-1.0f};  ///< the line's position when the view last asked to repaint
    };

    /** A reading's distance along the bar, in pixels, for the bar length last painted.
        @param reading_db  the reading, in the face's decibels, clamped to the scale
        @return            the distance from the bar's left end */
    float LengthPixels(double reading_db) const noexcept
    {
        return static_cast<float>(LevelBarsView::Position(reading_db)) * bar_length_;
    }

    /** `bar` on `track`: the track dark, the bar cream to the 0 and red over it, the peak line in its zone's color.
        @param c      the canvas
        @param bar    the bar's readings
        @param track  the bar's rectangle, from kMinDb at its left to kMaxDb at its right */
    void DrawBar(gfx::Canvas &c, const Bar &bar, gfx::RectI track) const
    {
        const auto  box     = track.ToFloat();
        const float length  = box.width();
        const float red_x   = box.x() + static_cast<float>(LevelBarsView::Position(LevelBarsView::kRedFromDb)) * length;
        const float level_x = box.x() + LengthPixels(LevelMeterView::FaceDb(bar.reading.level.level()));
        c.SetColor(gfx::colors::kBlack.WithAlpha(0.35f));
        c.FillRect(box);
        if (level_x > box.x())
        {
            const float cream_end = std::min(level_x, red_x);
            c.SetColor(look::colors::kInk.WithAlpha(0.92f));
            c.FillRect(gfx::RectF{box.x(), box.y(), cream_end - box.x(), box.height()});
            if (level_x > red_x)
            {
                c.SetColor(look::meter_art::kRed);
                c.FillRect(gfx::RectF{red_x, box.y(), level_x - red_x, box.height()});
            }
        }
        const double peak = LevelMeterView::FaceDb(bar.reading.peak.level());
        if (peak > LevelBarsView::kMinDb)
        {
            const float peak_x = std::min(box.right() - kPeakLine, box.x() + LengthPixels(peak) - kPeakLine / 2.0f);
            c.SetColor(peak >= LevelBarsView::kRedFromDb ? look::meter_art::kRed : look::colors::kInk);
            c.FillRect(gfx::RectF{std::max(box.x(), peak_x), box.y() - 1.0f, kPeakLine, box.height() + 2.0f});
        }
    }

    std::array<Bar, 2>        bars_{};                  ///< IN and OUT
    std::array<gfx::RectI, 2> tracks_{};                ///< the tracks the last paint drew
    gfx::Color                frame_;                   ///< the screen's outline
    std::string               title_;                   ///< the header's title
    std::string               version_;                 ///< the version stamp
    std::string               badge_;                   ///< the badge after it
    gfx::RectI                content_{};               ///< the header's content area, in the panel's pixels
    gfx::RectI                screen_{};                ///< the screen the last paint drew, in local pixels
    float                     bar_length_{44.0f};       ///< the bars' length at the last paint, in pixels
    bool                      has_input_{true};         ///< whether there is an input to show
    bool                      painted_has_input_{true}; ///< has_input_ as last painted
    bool                      has_captions_{false};     ///< whether the last paint printed the captions
};
} // namespace reckless::panel
