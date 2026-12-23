#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <string>
#include <string_view>

#include "Canvas.h"
#include "Color.h"
#include "Geometry.h"
#include "LevelBarGraph.h"
#include "LookDrawing.h"
#include "LookMeters.h"
#include "LookMetrics.h"
#include "PanelView.h"
#include "View.h"

namespace reckless::panel
{
/**
    The Standalone's IN and OUT level bars in a panel's header: the series' level bargraph (LevelBarGraph, the one
    component LevelBarsView draws vertically) drawn horizontally on one small dark screen the gear's neighbor, right of
    the title and its version stamp and left of the gear (SettingsPlateView): IN over OUT, a scale between them. The
    scale, the law, the detector, the attack and release, the peak line's hold, the zone colors and the clip indication
    are the panel bars' own code, only turned on their side: kMinDb -30 to kMaxDb +6 left to right, read six decibels
    over the digital level (kZeroDbfs), so a -6 dBFS peak stands on the 0 where the red begins and full scale at the
    right end; ticks every 2 dB and at the figures, printed -30, -20, -10, 0 and +6 in the cream, the ticks red from the
   0 up. A bar takes a peak at once and discharges with no hold (an RC of 250 ms), a peak line holds it a second and
   then discharges the same way; a level over full scale clamps both at the right end, the line in the red.

    The view is laid out as a slot - the header's width from the title's start to the gear - and draws only the screen
    the slot has room for: measured on every paint from the header's own text (look::TitleRight: the title, the
    version stamp and the badge), the screen takes what is left of the slot short of the text and the gear by kEdgeGap,
    up to kMaxScreenWidth. So a header too full for the bars - a long title, a version, an UPDATE or DEMO badge on a
    narrow panel - gets shorter bars and nothing else on it moves, the version stamp giving way when it would leave
    the bars under kMinTrackWithStamp; the legends IN and OUT are left out when they
    would cost the bars more than kMinBarForCaptions, the figures when the bars are shorter than kMinBarForFigures
    (the -20 and the 0 alone down to kMinBarForSparseFigures; the ticks always); under kMinScreenWidth nothing is
    drawn. An instrument has no input: with `has_input` false the one bar, OUT, is shown alone with its scale under it.

    Advance() is fed what the audio device's callback held (view::IoLevels) once a display frame. The marks are drawn
    in the series' cream and red on a screen of their own near-black, whatever the plate, so the contrast does not
    depend on the plugin's anodizing.
*/
class HeaderLevelBarsView final : public view::View
{
  public:
    /** The screen's height, in design pixels: two bars, the scale between them and a little air, of the header's
        kHeaderHeight. */
    static constexpr int kScreenHeight = 46;
    /** The widest screen drawn, in design pixels. */
    static constexpr int kMaxScreenWidth = 360;
    /** The narrowest screen drawn, in design pixels; the slot has room for less and nothing is drawn. */
    static constexpr int kMinScreenWidth = 56;
    /** The clear space kept between the screen and the header's text at its left and the gear at its right, in design
        pixels. */
    static constexpr int kEdgeGap = 6;
    /** The screen's padding left and right, in design pixels; the end figures reach over the bars' ends. */
    static constexpr int kPadding = 8;
    /** A bar's thickness, in design pixels. */
    static constexpr int kBarThickness = 12;
    /** The scale's band between the two bars, in design pixels: a tick, the figures' row and a tick. */
    static constexpr int kScaleBand = 18;
    /** A figure's tick and a minor tick, in design pixels. */
    static constexpr float kMajorTick = 3.0f;
    /** A minor tick's length, in design pixels. */
    static constexpr float kMinorTick = 2.0f;
    /** The legends' column, in design pixels, with the gap after it. */
    static constexpr int kCaptionColumn = 34;
    /** The shortest the bars may be left, in design pixels, by the version stamp: the longest bar there is - the
        widest screen, less its padding and legends - so the stamp stays only where the bars are at their longest, and
        gives way to them everywhere else. */
    static constexpr int kMinTrackWithStamp = kMaxScreenWidth - 2 * kPadding - kCaptionColumn;
    /** The shortest a bar may be left, in design pixels, for the legends to be drawn at all. */
    static constexpr int kMinBarForCaptions = 40;
    /** The shortest a bar may be left, in design pixels, for the figures to be printed (the ticks stay). */
    static constexpr int kMinBarForFigures = 72;
    /** The shortest a bar may be left, in design pixels, for the -20 and the 0 to be printed on their own. */
    static constexpr int kMinBarForSparseFigures = 36;
    /** The peak line's thickness, in design pixels: the panel bars'. */
    static constexpr float kPeakLine = LevelBarGraph::kPeakLine;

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
        bool moved = graph_.Advance({levels.input, levels.output}, seconds, bar_length_);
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
        return graph_.bar_db(bar);
    }

    /** A bar's peak line in the face's decibels.
        @param bar  0 for IN, 1 for OUT
        @return     the line's level, in the face's decibels */
    double peak_db(int bar) const noexcept
    {
        return graph_.peak_db(bar);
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

    /** The version stamp the header draws: `version`, or none when keeping it would leave the bars shorter than
        kMinTrackWithStamp - every Standalone shows its levels, so on a header too full for both the stamp gives way
        (a badge, UPDATE or DEMO, stays), and nothing else moves.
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
        if (version.empty())
        {
            return version;
        }
        const int screen = ScreenWidthFor(look::TitleRight(c, title, content, version, badge), slot_right);
        return screen > 0 && BarLengthFor(screen) >= kMinTrackWithStamp ? version : std::string_view();
    }

    /** Whether a screen of `screen_width` carries the legends IN and OUT: when the bars keep at least
        kMinBarForCaptions after them.
        @param screen_width  the screen's width, in design pixels
        @return              true for captions */
    static bool HasCaptions(int screen_width) noexcept
    {
        return screen_width - 2 * kPadding - kCaptionColumn >= kMinBarForCaptions;
    }

    /** The bars' length on a screen of `screen_width`, in design pixels: the width less the padding and, with the
        legends, their column.
        @param screen_width  the screen's width, in design pixels
        @return              the bars' length */
    static int BarLengthFor(int screen_width) noexcept
    {
        return screen_width - 2 * kPadding - (HasCaptions(screen_width) ? kCaptionColumn : 0);
    }

    /** The figures the header prints on a screen of `screen_width`, of LevelBarGraph::kFigures, in the face's
        decibels: -30, -20, -10, the 0 where the red begins and the top +6 when the bars are at least kMinBarForFigures
        long; on a shorter bar, down to kMinBarForSparseFigures, the -20 and the 0 alone; under that none. The ticks
        stay whatever the figures.
        @param screen_width  the screen's width, in design pixels
        @return              the printed figures */
    static std::span<const double> PrintedFigures(int screen_width) noexcept
    {
        const int bar = BarLengthFor(screen_width);
        if (bar >= kMinBarForFigures)
        {
            return kPrintedFigures;
        }
        return bar >= kMinBarForSparseFigures ? std::span<const double>(kSparseFigures) : std::span<const double>();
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

    /** The scale's band the last paint drew between the bars (under the bar when there is no input), in the view's
        local pixels; empty when nothing was drawn.
        @return  the band's rectangle */
    gfx::RectI scale_band() const noexcept
    {
        return scale_band_;
    }

    /** Whether the last paint printed the figures.
        @return  true when the scale's figures were printed */
    bool has_figures() const noexcept
    {
        return has_figures_;
    }

    /** Whether the last paint drew the legends.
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

    /** The screen with its bars, peak lines, scale and legends.
        @param c  the canvas, in the view's local pixels */
    void Paint(gfx::Canvas &c) override
    {
        screen_          = gfx::RectI{};
        tracks_          = {};
        scale_band_      = gfx::RectI{};
        has_captions_    = false;
        has_figures_     = false;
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
        has_figures_        = !PrintedFigures(width).empty();
        const int rows      = has_input_ ? 2 : 1;
        // IN, the scale, OUT; or OUT and the scale under it.
        const int stack  = rows * kBarThickness + kScaleBand;
        const int top    = screen.y() + (screen.height() - stack) / 2;
        const int left   = screen.x() + kPadding + (captions ? kCaptionColumn : 0);
        const int right  = screen.right() - kPadding;
        bar_length_      = static_cast<float>(right - left);
        const int band_y = top + kBarThickness;
        scale_band_      = gfx::RectI{left, band_y, right - left, kScaleBand};
        for (int row = 0; row < rows; ++row)
        {
            const int  b     = has_input_ ? row : 1; // the output's bar alone when there is no input
            const int  row_y = row == 0 ? top : top + kBarThickness + kScaleBand;
            const int  bar_y = has_input_ ? row_y : top;
            const auto track = gfx::RectI{left, bar_y, right - left, kBarThickness};
            tracks_[static_cast<std::size_t>(b)] = track;
            graph_.DrawBar(c, track.ToFloat(), b, kScreen, kBarCorner);
            if (captions)
            {
                c.SetColor(look::colors::kInk.WithAlpha(0.8f));
                c.SetFont(gfx::Font(look::kCaptionFontSize * look::kTextScale).Bold());
                c.DrawText(b == 0 ? "IN" : "OUT",
                           gfx::RectF{static_cast<float>(screen.x() + kPadding), static_cast<float>(bar_y - 4),
                                      static_cast<float>(kCaptionColumn - 4), static_cast<float>(kBarThickness + 8)},
                           gfx::Justify::kCentredLeft);
            }
        }
        c.SetFont(gfx::Font(look::kFinePrintFontSize * look::kTextScale));
        const float reach = c.TextWidth(gfx::Font(look::kFinePrintFontSize * look::kTextScale), "-30") / 2.0f + 1.0f;
        graph_.DrawScale(c,
                         {static_cast<float>(left), bar_length_, static_cast<float>(band_y),
                          static_cast<float>(band_y + kScaleBand), kMajorTick, kMinorTick, reach, has_input_},
                         PrintedFigures(width));
    }

  private:
    static constexpr float kCorner    = 4.0f; ///< the screen's corner radius, in design pixels
    static constexpr float kBarCorner = 1.5f; ///< a track's corner radius, in design pixels

    /** The figures printed, in the face's decibels. */
    static constexpr double kPrintedFigures[] = {-30.0, -20.0, -10.0, 0.0, 6.0};
    /** The figures printed on a short bar. */
    static constexpr double kSparseFigures[] = {-20.0, 0.0};

    LevelBarGraph             graph_{LevelBarGraph::Orientation::kHorizontal, 2}; ///< IN and OUT: the family's bars
    std::array<gfx::RectI, 2> tracks_{};                                          ///< the tracks the last paint drew
    gfx::Color                frame_;                                             ///< the screen's outline
    std::string               title_;                                             ///< the header's title
    std::string               version_;                                           ///< the version stamp
    std::string               badge_;                                             ///< the badge after it
    gfx::RectI                content_{};               ///< the header's content area, in the panel's pixels
    gfx::RectI                screen_{};                ///< the screen the last paint drew, in local pixels
    gfx::RectI                scale_band_{};            ///< the scale's band the last paint drew
    float                     bar_length_{96.0f};       ///< the bars' length at the last paint, in pixels
    bool                      has_input_{true};         ///< whether there is an input to show
    bool                      painted_has_input_{true}; ///< has_input_ as last painted
    bool                      has_captions_{false};     ///< whether the last paint printed the legends
    bool                      has_figures_{false};      ///< whether the last paint printed the figures
};
} // namespace reckless::panel
