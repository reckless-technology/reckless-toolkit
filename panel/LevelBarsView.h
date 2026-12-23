#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <string>
#include <vector>

#include "Canvas.h"
#include "Color.h"
#include "Geometry.h"
#include "LevelBarGraph.h"
#include "LevelMeterView.h"
#include "LookBallistics.h"
#include "LookMeters.h"
#include "LookMetrics.h"
#include "View.h"

namespace reckless::panel
{
/**
    The series' level bargraph as a view: vertical peak bars side by side on one dark screen let into the plate - the
    Comp's IN and OUT, right of its gain-reduction meter, and the Tape's, right of its deck - each a bar with a
    peak-hold line over it, a dB scale with ticks between the first two bars, the bars' captions under them.

    The bars, their scale, their ballistics and their drawing are LevelBarGraph's, the family's one component for the
    vertical and the horizontal bargraph (the Standalone's header draws it horizontally, HeaderLevelBarsView); this
    view is its vertical layout: the screen, the columns, the captions.

    The face is the needle level meter's (LevelMeterView: kMinDb -30 to kMaxDb +6, read six decibels over the digital
    level, kZeroDbfs, so a -6 dBFS peak stands on the 0 and full scale on the +6 at the top), but linear in decibels
    from bottom to top, so every 2 dB segment of the bar is the same height. From 0 to +6 the bar, its ticks and its
    figures are red; the rest cream.

    Advance() is fed each bar's block peak the core holds for the display frame and gives two readings per bar, both
    look::PeakDecay in the linear domain: the bar takes a new peak in the frame it arrives and discharges from it with
    no hold, an RC of kBarFallSeconds; and the peak line takes the same peak and holds it kPeakHoldSeconds before it
    discharges at the same rate, riding down on top of the bar. A held tone stands still; a level over full scale is
    read as it is, the bar and the line clamped at the top. A frame that moved neither a bar's top nor a line by half
    a pixel repaints nothing.
*/
class LevelBarsView final : public view::View
{
  public:
    /** The scale and the calibration: the needle level meter's, so the two meters agree figure for figure. */
    static constexpr double kMinDb = LevelBarGraph::kMinDb;
    /** The scale's top, in the face's decibels. */
    static constexpr double kMaxDb = LevelBarGraph::kMaxDb;
    /** The digital level, in dBFS, that reads 0 on the face. */
    static constexpr double kZeroDbfs = LevelBarGraph::kZeroDbfs;

    /** The red zone's bottom, in the face's decibels: 0 (-6 dBFS) to the top. */
    static constexpr double kRedFromDb = LevelBarGraph::kRedFromDb;

    /** The bar's discharge time constant from the frame a peak arrives (no hold), and the peak line's hold and then
        its discharge, in seconds. */
    static constexpr double kBarFallSeconds = BarReading::kBarFallSeconds;
    /** How long the peak line holds a peak before it discharges, in seconds. */
    static constexpr double kPeakHoldSeconds = BarReading::kPeakHoldSeconds;
    /** The peak line's discharge time constant after its hold, in seconds: the bar's. */
    static constexpr double kPeakFallSeconds = BarReading::kPeakFallSeconds;

    /** The drawing's fixed sizes, in pixels: a bar's width, the scale column between the first two bars, the gap
        between further bars, the screen's padding, the caption row, and half a figure's row. */
    static constexpr int kBarWidth = 30;
    /** The scale column between the first two bars, in design pixels. */
    static constexpr int kScaleWidth = 44;
    /** The gap between bars past the first two, in design pixels. */
    static constexpr int kBarGap = 12;
    /** The screen's padding on every side, in design pixels. */
    static constexpr int kPadding = 10;
    /** The caption row under the bars, in design pixels. */
    static constexpr int kCaptionRow = 18;
    /** Half a figure's row, in design pixels: how far a figure reaches over and under the bars' top and bottom. */
    static constexpr int kFigureReach = 7;

    /** One bar per caption ("IN", "OUT"), on a screen of `screen` (the plugin's plate color).
        @param captions  the text under each bar, in order; the strings must be valid for the call only
        @param screen    the screen's color */
    LevelBarsView(std::initializer_list<const char *> captions, gfx::Color screen)
        : graph_(LevelBarGraph::Orientation::kVertical, captions.size()), screen_(screen)
    {
        captions_.reserve(captions.size());
        for (const char *caption : captions)
        {
            captions_.emplace_back(caption);
        }
    }

    /** One display frame, `seconds` long, with the frame's held peaks (linear, 1.0 = 0 dBFS; one per bar, in order):
        each bar's level discharges by the frame and takes its peak if that tops it; each line spends the frame on its
        hold or its discharge and takes the peak if that tops it. Repainted, and true, when a bar's top or a line moved
        half a pixel from where it was last painted.
        @param peaks    each bar's held peak, linear, 1.0 = 0 dBFS; peaks past the last bar are ignored
        @param seconds  the frame's length, in seconds
        @return         true when a bar or a line moved and the view was repainted */
    bool Advance(std::initializer_list<double> peaks, double seconds)
    {
        const bool moved = graph_.Advance(peaks, seconds, BarsArea().height());
        if (moved)
        {
            Repaint();
        }
        return moved;
    }

    /** How many bars the view holds.
        @return  the count of captions given */
    int bar_count() const noexcept
    {
        return graph_.bar_count();
    }

    /** What a digital level reads on the face: dBFS - kZeroDbfs.
        @param dbfs  the level, in dBFS
        @return      the reading, in the face's decibels */
    static constexpr double ReadingDb(double dbfs) noexcept
    {
        return LevelBarGraph::ReadingDb(dbfs);
    }

    /** Where on the bar a reading sits, 0 (kMinDb, the bottom) to 1 (kMaxDb, the top), linear in decibels and
        clamped at both ends.
        @param reading_db  the reading, in the face's decibels
        @return            the position up the bar, 0 to 1 */
    static double Position(double reading_db) noexcept
    {
        return LevelBarGraph::Position(reading_db);
    }

    /** A bar's level in the face's decibels; silence reads under the scale, a level over full scale over it.
        @param bar  the bar's index, less than bar_count()
        @return     the bar's level, in the face's decibels */
    double bar_db(int bar) const noexcept
    {
        return graph_.bar_db(bar);
    }

    /** A bar's peak line in the face's decibels.
        @param bar  the bar's index, less than bar_count()
        @return     the line's level, in the face's decibels */
    double peak_db(int bar) const noexcept
    {
        return graph_.peak_db(bar);
    }

    /** The rectangle the bars stand in, from kMinDb at its bottom to kMaxDb at its top: the screen's padding off every
        side, the caption row off the bottom, half a figure's row off the top and the bottom.
        @return  the rectangle, in the view's local design pixels */
    gfx::RectF BarsArea() const noexcept
    {
        auto inner = LocalBounds().ToFloat().Reduced(static_cast<float>(kPadding));
        inner.RemoveFromBottom(static_cast<float>(kCaptionRow));
        return inner.Reduced(0.0f, static_cast<float>(kFigureReach));
    }

    /** Bar `bar`'s column: the bars and the scale one group centered on the screen - bar 0, the scale, bar 1, then any
        more at kBarGap.
        @param bar  the bar's index, less than bar_count()
        @return     the column, in the view's local design pixels, as tall as BarsArea() */
    gfx::RectF BarColumn(int bar) const noexcept
    {
        const int   count = bar_count();
        const float total = static_cast<float>(count * kBarWidth + kScaleWidth + std::max(0, count - 2) * kBarGap);
        const auto  area  = BarsArea();
        float       x     = area.CentreX() - total / 2.0f;
        for (int b = 0; b < bar; ++b)
        {
            x += static_cast<float>(kBarWidth + (b == 0 ? kScaleWidth : kBarGap));
        }
        return {x, area.y(), static_cast<float>(kBarWidth), area.height()};
    }

    /** The screen, each bar with its segments, peak line and caption, and the scale between the first two.
        @param c  the canvas, in the view's local pixels */
    void Paint(gfx::Canvas &c) override
    {
        const auto bounds = LocalBounds().ToFloat();
        const auto ink    = look::colors::kInk;

        // A dark screen let into the plate, the frames' weight round it.
        c.SetColor(screen_);
        c.FillRoundedRect(bounds, kCorner);
        c.SetColor(ink.WithAlpha(0.6f));
        c.DrawRoundedRect(bounds.Reduced(0.6f), kCorner, 1.2f);

        const auto  area   = BarsArea();
        const float bottom = area.bottom();
        c.SetFont(gfx::Font(kFigureSize));

        for (int b = 0; b < bar_count(); ++b)
        {
            const auto column = BarColumn(b);
            graph_.DrawBar(c, column, b, screen_, 1.5f);

            // The caption under the bar, the series' caption face.
            c.SetColor(ink.WithAlpha(0.8f));
            c.SetFont(gfx::Font(look::kCaptionFontSize * look::kTextScale).Bold());
            c.DrawText(captions_[static_cast<std::size_t>(b)],
                       gfx::RectF{column.x() - 10.0f, bottom + static_cast<float>(kFigureReach), column.width() + 20.0f,
                                  static_cast<float>(kCaptionRow)},
                       gfx::Justify::kCentred);
            c.SetFont(gfx::Font(kFigureSize));
        }

        // The scale between the first two bars (right of the first when it is alone): a minor tick every 2 dB and a
        // major one at each figure on both bars' facing edges, the figure between them; the ticks red from the 0 up,
        // the figures cream.
        const auto  first   = BarColumn(0);
        const float left_x  = first.right();
        const float right_x = bar_count() > 1 ? BarColumn(1).x() : left_x + static_cast<float>(kScaleWidth);
        graph_.DrawScale(c,
                         {bottom, area.height(), left_x, right_x, kMajorTick, kMinorTick,
                          static_cast<float>(kFigureReach), bar_count() > 1},
                         LevelBarGraph::kFigures);
    }

  private:
    static constexpr float kMajorTick = 6.0f; ///< a figure's tick length, in design pixels
    static constexpr float kMinorTick = 3.0f; ///< a minor tick's length, in design pixels
    static constexpr float kCorner    = 6.0f; ///< the screen's corner radius, in design pixels

    /** The figures' face: a size over the series' fine print, which read too small on a bar this tall. */
    static constexpr float kFigureSize = 11.5f;

    LevelBarGraph            graph_;    ///< the bars, their scale, ballistics and drawing
    std::vector<std::string> captions_; ///< the text under each bar
    gfx::Color               screen_;   ///< the screen's color
};
} // namespace reckless::panel
