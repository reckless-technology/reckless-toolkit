#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <span>
#include <string>
#include <vector>

#include "Canvas.h"
#include "Color.h"
#include "Geometry.h"
#include "LevelMeterView.h"
#include "LookBallistics.h"
#include "LookMeters.h"
#include "LookMetrics.h"

namespace reckless::panel
{
/**
    The ballistics of one bar of the series' level bargraphs - the one law every bargraph reads by, vertical or
    horizontal: the bar takes a new peak in the frame it arrives and discharges from it with no hold, an RC of
    kBarFallSeconds; the peak line takes the same peak, holds it kPeakHoldSeconds and then discharges at the same rate.
    Both are look::PeakDecay in the linear domain.
*/
struct BarReading
{
    /** The bar's discharge time constant from the frame a peak arrives (no hold), in seconds. */
    static constexpr double kBarFallSeconds = 0.25;
    /** How long the peak line holds a peak before it discharges, in seconds. */
    static constexpr double kPeakHoldSeconds = 1.0;
    /** The peak line's discharge time constant after its hold, in seconds: the bar's. */
    static constexpr double kPeakFallSeconds = kBarFallSeconds;

    look::PeakDecay level; ///< the bar, in linear amplitude: instant up, the RC down
    look::PeakDecay peak;  ///< the line: instant up, held, the RC down

    /** One display frame: both readings stepped by `seconds` and given the frame's held peak.
        @param held_peak  the frame's held peak, linear, 1.0 = 0 dBFS
        @param seconds    the frame's length, in seconds */
    void Step(double held_peak, double seconds) noexcept
    {
        level.Step(held_peak, seconds, 0.0, kBarFallSeconds);
        peak.Step(held_peak, seconds, kPeakHoldSeconds, kPeakFallSeconds);
    }
};

/**
    The series' level bargraph, one component for every orientation: its bars' readings (BarReading, stepped once a
    display frame), its scale (the needle level meter's face: kMinDb -30 to kMaxDb +6, read six decibels over the
    digital level, kZeroDbfs, so a -6 dBFS peak stands on the 0 and full scale on the +6 at the top, linear in
    decibels along the bar, red from the 0 up), and the drawing of a bar, its peak line and the scale's ticks and
    figures. Only the axis differs: a vertical graph (LevelBarsView, the Comp's IN and OUT) grows its bars upward, a
    horizontal one (HeaderLevelBarsView, the Standalone's header) rightward; the range, the law, the detector, the
    attack and release, the peak line's hold, its zone colors and its placing are the same code.

    A level over full scale is read as it is, the bar and the line clamped at the end of the scale, the line in the
    red: that is the family's clip indication.
*/
class LevelBarGraph
{
  public:
    /** Which way the bars grow. */
    enum class Orientation
    {
        kVertical,   ///< from the bottom up
        kHorizontal, ///< from the left to the right
    };

    /** The scale and the calibration: the needle level meter's, so the two meters agree figure for figure. */
    static constexpr double kMinDb = LevelMeterView::kMinDb;
    /** The scale's top, in the face's decibels. */
    static constexpr double kMaxDb = LevelMeterView::kMaxDb;
    /** The digital level, in dBFS, that reads 0 on the face. */
    static constexpr double kZeroDbfs = LevelMeterView::kZeroDbfs;
    /** The red zone's bottom, in the face's decibels: 0 (-6 dBFS) to the top. */
    static constexpr double kRedFromDb = 0.0;

    /** The figures on the scale, in the face's decibels: the tens, the last six in threes. */
    static constexpr double kFigures[] = {-30.0, -20.0, -10.0, -6.0, -3.0, 0.0, 3.0, 6.0};
    /** A minor tick, and a segment line across the bar, every this many decibels. */
    static constexpr double kSegmentDb = 2.0;
    /** The peak line's thickness, in design pixels. */
    static constexpr float kPeakLine = 2.0f;
    /** The least a kSegmentDb may span, in design pixels, for the segment lines and the minor ticks to be drawn: on a
        bar so short that they would crowd, the bar is solid and the figures' ticks alone mark the scale. */
    static constexpr float kMinSegmentPixels = 3.0f;

    /** The length of one kSegmentDb on a bar of `length` pixels.
        @param length  the bar's length, in design pixels
        @return        the segment's length, in design pixels */
    static constexpr float SegmentPixels(float length) noexcept
    {
        return static_cast<float>(kSegmentDb / (kMaxDb - kMinDb)) * length;
    }

    /** A graph of `bar_count` bars growing the way `orientation` says.
        @param orientation  the axis the bars grow along
        @param bar_count    how many bars */
    LevelBarGraph(Orientation orientation, std::size_t bar_count) : orientation_(orientation), bars_(bar_count)
    {
    }

    /** The axis the bars grow along.
        @return  the orientation */
    Orientation orientation() const noexcept
    {
        return orientation_;
    }

    /** How many bars the graph holds.
        @return  the count */
    int bar_count() const noexcept
    {
        return static_cast<int>(bars_.size());
    }

    /** One display frame, `seconds` long, with the frame's held peaks (linear, 1.0 = 0 dBFS; one per bar, in order):
        each bar's level discharges by the frame and takes its peak if that tops it; each line spends the frame on its
        hold or its discharge and takes the peak if that tops it.
        @param peaks      each bar's held peak; peaks past the last bar are ignored
        @param seconds    the frame's length, in seconds
        @param length_px  the bars' length on the screen, in design pixels, to say what half a pixel is
        @return           true when a bar's end or a line moved half a pixel from where it was last reported */
    bool Advance(std::initializer_list<double> peaks, double seconds, float length_px)
    {
        bool        moved = false;
        std::size_t i     = 0;
        for (const double peak : peaks)
        {
            if (i >= bars_.size())
            {
                break;
            }
            auto &bar = bars_[i++];
            bar.reading.Step(peak, seconds);
            const float level_px = static_cast<float>(Position(FaceDb(bar.reading.level.level()))) * length_px;
            const float peak_px  = static_cast<float>(Position(FaceDb(bar.reading.peak.level()))) * length_px;
            if (std::fabs(level_px - bar.painted_level_px) >= 0.5f || std::fabs(peak_px - bar.painted_peak_px) >= 0.5f)
            {
                bar.painted_level_px = level_px;
                bar.painted_peak_px  = peak_px;
                moved                = true;
            }
        }
        return moved;
    }

    /** A bar's level in the face's decibels; silence reads under the scale, a level over full scale over it.
        @param bar  the bar's index, less than bar_count()
        @return     the bar's level */
    double bar_db(int bar) const noexcept
    {
        return FaceDb(bars_[static_cast<std::size_t>(bar)].reading.level.level());
    }

    /** A bar's peak line in the face's decibels.
        @param bar  the bar's index, less than bar_count()
        @return     the line's level */
    double peak_db(int bar) const noexcept
    {
        return FaceDb(bars_[static_cast<std::size_t>(bar)].reading.peak.level());
    }

    /** A linear amplitude on the face, six decibels up.
        @param linear  the amplitude, linear, 1.0 = 0 dBFS
        @return        the reading, in the face's decibels */
    static double FaceDb(double linear) noexcept
    {
        return LevelMeterView::FaceDb(linear);
    }

    /** What a digital level reads on the face: dBFS - kZeroDbfs.
        @param dbfs  the level, in dBFS
        @return      the reading, in the face's decibels */
    static constexpr double ReadingDb(double dbfs) noexcept
    {
        return dbfs - kZeroDbfs;
    }

    /** Where on the bar a reading sits, 0 (kMinDb, the start) to 1 (kMaxDb, the end), linear in decibels and clamped at
        both ends.
        @param reading_db  the reading, in the face's decibels
        @return            the position along the bar, 0 to 1 */
    static double Position(double reading_db) noexcept
    {
        return (std::clamp(reading_db, kMinDb, kMaxDb) - kMinDb) / (kMaxDb - kMinDb);
    }

    /** A mark's color: red from the 0 up, the series' ink under it.
        @param reading_db  the mark's reading, in the face's decibels
        @param alpha       the opacity, 0 to 1
        @return            the color */
    static gfx::Color ZoneColour(double reading_db, float alpha) noexcept
    {
        return (reading_db >= kRedFromDb ? look::meter_art::kRed : look::colors::kInk).WithAlpha(alpha);
    }

    /** A scale tick's color: the red from the 0 up, at full opacity - a red this dark reaches 3:1 against a near-black
        screen only undimmed - the series' ink under it at `alpha`.
        @param reading_db  the tick's reading, in the face's decibels
        @param alpha       the ink's opacity, 0 to 1
        @return            the color */
    static gfx::Color TickColour(double reading_db, float alpha) noexcept
    {
        return reading_db >= kRedFromDb ? look::meter_art::kRed : look::colors::kInk.WithAlpha(alpha);
    }

    /** The figures' opacity: every figure is the cream ink, the red zone's too, since the red is under 1.5:1 against
        a near-black screen and cannot be read by luminance. */
    static constexpr float kFigureAlpha = 0.75f;

    /** Bar `bar`: the track dark, the bar cream to the 0 and red over it, a segment line every kSegmentDb across it in
        `screen`, and the peak line in its zone's color, on the bar's end when nothing is held over it.
        @param c       the canvas
        @param track   the bar's rectangle, from kMinDb at its bottom (vertical) or left (horizontal) to kMaxDb at its
                       top or right
        @param bar     the bar's index, less than bar_count()
        @param screen  the screen's color, which the segment lines are drawn in
        @param corner  the track's corner radius */
    void DrawBar(gfx::Canvas &c, gfx::RectF track, int bar, gfx::Color screen, float corner) const
    {
        const bool  is_vertical = orientation_ == Orientation::kVertical;
        const float length      = is_vertical ? track.height() : track.width();
        const float origin      = is_vertical ? track.bottom() : track.x();
        // A mark's distance along the bar, in pixels.
        auto along = [length](double db) { return static_cast<float>(Position(db)) * length; };
        // The bar from `from` to `to` along it, in pixels from its start, as a rectangle.
        auto span = [&](float from, float to) {
            if (is_vertical)
            {
                const float top = origin - to;
                return gfx::RectF{track.x(), top, track.width(), (origin - from) - top};
            }
            return gfx::RectF{origin + from, track.y(), to - from, track.height()};
        };
        const bool has_segments = SegmentPixels(length) >= kMinSegmentPixels;
        const auto level_db     = bar_db(bar);
        const auto level        = along(level_db);
        const auto red          = along(kRedFromDb);

        c.SetColor(gfx::colors::kBlack.WithAlpha(0.35f));
        c.FillRoundedRect(track, corner);
        if (level > 0.0f)
        {
            const float cream_end = std::min(level, red);
            c.SetColor(look::colors::kInk.WithAlpha(0.92f));
            c.FillRect(span(0.0f, cream_end));
            if (level > red)
            {
                c.SetColor(look::meter_art::kRed);
                c.FillRect(span(red, level));
            }
        }
        c.SetColor(screen);
        for (double db = kMinDb + kSegmentDb; has_segments && db < kMaxDb - 1.0e-9; db += kSegmentDb)
        {
            const float mark = std::round(is_vertical ? origin - along(db) : origin + along(db)) - 0.5f;
            c.FillRect(is_vertical ? gfx::RectF{track.x(), mark, track.width(), 1.0f}
                                   : gfx::RectF{mark, track.y(), 1.0f, track.height()});
        }

        const double peak = peak_db(bar);
        if (peak > kMinDb)
        {
            c.SetColor(ZoneColour(peak, 1.0f));
            if (is_vertical)
            {
                const float peak_y = std::max(track.y(), origin - along(peak) - kPeakLine / 2.0f);
                c.FillRect(gfx::RectF{track.x(), peak_y, track.width(), kPeakLine});
            }
            else
            {
                const float peak_x = std::min(track.right() - kPeakLine, origin + along(peak) - kPeakLine / 2.0f);
                c.FillRect(gfx::RectF{peak_x, track.y(), kPeakLine, track.height()});
            }
        }
    }

    /** What DrawScale is given to place the scale between two bars. */
    struct Scale
    {
        float start{};        ///< where kMinDb is along the axis: the bars' bottom (vertical) or left (horizontal)
        float length{};       ///< the bars' length, in design pixels
        float band_from{};    ///< the band's near edge across the axis: its left (vertical) or top (horizontal)
        float band_to{};      ///< the band's far edge: its right or bottom
        float major_tick{};   ///< a figure's tick length, in design pixels
        float minor_tick{};   ///< a minor tick's length, in design pixels
        float figure_reach{}; ///< half a figure's extent along the axis, in design pixels
        bool  is_two_sided{}; ///< true to tick both edges of the band: the bars' facing edges
    };

    /** The scale between two bars (beside one when `is_two_sided` is false): a minor tick every kSegmentDb and a major
        one at each of kFigures on the band's edges, the figure between them in the canvas's font at each of
        `labelled`; the ticks red from the 0 up, the figures all cream.
        @param c         the canvas, its font set to the figures'
        @param scale     where the scale stands
        @param labelled  the kFigures that are printed; the others are ticks alone */
    void DrawScale(gfx::Canvas &c, const Scale &scale, std::span<const double> labelled) const
    {
        const bool is_vertical = orientation_ == Orientation::kVertical;
        auto       mark_at     = [&](double db) {
            const float along = static_cast<float>(Position(db)) * scale.length;
            return std::round(is_vertical ? scale.start - along : scale.start + along) - 0.5f;
        };
        auto tick = [&](double db, float length, float alpha) {
            const float mark = mark_at(db);
            c.SetColor(TickColour(db, alpha));
            if (is_vertical)
            {
                c.FillRect(gfx::RectF{scale.band_from + 1.0f, mark, length, 1.0f});
                if (scale.is_two_sided)
                {
                    c.FillRect(gfx::RectF{scale.band_to - 1.0f - length, mark, length, 1.0f});
                }
            }
            else
            {
                c.FillRect(gfx::RectF{mark, scale.band_from + 1.0f, 1.0f, length});
                if (scale.is_two_sided)
                {
                    c.FillRect(gfx::RectF{mark, scale.band_to - 1.0f - length, 1.0f, length});
                }
            }
        };
        for (double db = kMinDb; SegmentPixels(scale.length) >= kMinSegmentPixels && db <= kMaxDb + 1.0e-9;
             db += kSegmentDb)
        {
            tick(db, scale.minor_tick, 0.35f);
        }
        for (const double db : kFigures)
        {
            tick(db, scale.major_tick, 0.7f);
            if (std::find(labelled.begin(), labelled.end(), db) == labelled.end())
            {
                continue;
            }
            const float along  = static_cast<float>(Position(db)) * scale.length;
            const auto  figure = gfx::RoundToInt(db);
            c.SetColor(look::colors::kInk.WithAlpha(kFigureAlpha));
            const auto text = (figure > 0 ? "+" : "") + std::to_string(figure);
            if (is_vertical)
            {
                c.DrawText(text,
                           gfx::RectF{scale.band_from + 1.0f + scale.major_tick,
                                      (scale.start - along) - scale.figure_reach,
                                      scale.band_to - scale.band_from - 2.0f - 2.0f * scale.major_tick,
                                      2.0f * scale.figure_reach},
                           gfx::Justify::kCentred);
            }
            else
            {
                c.DrawText(text,
                           gfx::RectF{(scale.start + along) - scale.figure_reach,
                                      scale.band_from + 1.0f + scale.major_tick, 2.0f * scale.figure_reach,
                                      scale.band_to - scale.band_from - 2.0f - 2.0f * scale.major_tick},
                           gfx::Justify::kCentred);
            }
        }
    }

  private:
    /** One bar: its two readings and where it was last reported, in pixels from the bar's start. */
    struct Bar
    {
        BarReading reading;                 ///< the bar's and the line's levels, in linear amplitude
        float      painted_level_px{-1.0f}; ///< the bar's length when the graph last reported a move
        float      painted_peak_px{-1.0f};  ///< the line's position when the graph last reported a move
    };

    Orientation      orientation_; ///< the axis the bars grow along
    std::vector<Bar> bars_;        ///< the bars, in order
};
} // namespace reckless::panel
