#pragma once

// How far a picture drawn on the GPU may be from the same picture drawn on the CPU raster, and the measure of it. The
// two rasterizers' bytes differ and always will (antialiasing coverage, glyph rendering, gradient dithering), so the
// check is a tolerance that passes an edge and fails a view that is missing, misplaced or drawn in the wrong order:
// those change a whole area, an edge changes a thin line of pixels. It needs no GPU and no display, so the suite holds
// the measure itself on every machine.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace reckless::test
{
/** The most levels, of 255, a channel may differ by before a pixel counts as different. */
inline constexpr int kPixelLevelsAllowed = 8;

/** The largest share of the pixels that may differ by more than kPixelLevelsAllowed: 2 %. */
inline constexpr double kShareOfPixelsAllowed = 0.02;

/** The side of the blocks the picture is divided into to find an area that differs, in pixels. */
inline constexpr int kBlockSide = 32;

/** The largest mean difference, in levels, a block of kBlockSide by kBlockSide pixels may have. */
inline constexpr double kBlockMeanAllowed = 24.0;

/** What two pictures of the same size differ by. */
struct PixelDifference
{
    double share_over_levels{0.0}; ///< the share of pixels with a channel differing by more than kPixelLevelsAllowed
    double worst_block_mean{0.0};  ///< the largest mean, over a whole block, of a pixel's largest channel difference
    int    largest_difference{0};  ///< the largest channel difference anywhere, in levels

    /** @return true when both measures are inside the tolerance */
    bool IsWithinTolerance() const noexcept
    {
        return share_over_levels <= kShareOfPixelsAllowed && worst_block_mean <= kBlockMeanAllowed;
    }
};

/** The difference of two pictures of 0xAARRGGBB pixels, the largest of a pixel's three color channels' differences
    being that pixel's difference. A block cut by the picture's edge is the pixels it has.
    @param first   the first picture, `width` x `height` pixels, row after row
    @param second  the second, the same size
    @param width   the width, in pixels
    @param height  the height, in pixels
    @return        the difference; none where a picture is empty */
inline PixelDifference MeasuredDifference(const std::uint32_t *first, const std::uint32_t *second, int width,
                                          int height) noexcept
{
    PixelDifference difference;
    if (first == nullptr || second == nullptr || width <= 0 || height <= 0)
    {
        return difference;
    }
    std::size_t over = 0;
    for (int block_top = 0; block_top < height; block_top += kBlockSide)
    {
        for (int block_left = 0; block_left < width; block_left += kBlockSide)
        {
            long long sum    = 0;
            long long pixels = 0;
            for (int y = block_top; y < std::min(height, block_top + kBlockSide); ++y)
            {
                for (int x = block_left; x < std::min(width, block_left + kBlockSide); ++x)
                {
                    const std::size_t at =
                        static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x);
                    int pixel = 0;
                    for (int shift : {0, 8, 16})
                    {
                        const int a = static_cast<int>((first[at] >> shift) & 0xFFu);
                        const int b = static_cast<int>((second[at] >> shift) & 0xFFu);
                        pixel       = std::max(pixel, std::abs(a - b));
                    }
                    over += pixel > kPixelLevelsAllowed ? 1u : 0u;
                    sum += pixel;
                    ++pixels;
                    difference.largest_difference = std::max(difference.largest_difference, pixel);
                }
            }
            difference.worst_block_mean =
                std::max(difference.worst_block_mean, static_cast<double>(sum) / static_cast<double>(pixels));
        }
    }
    difference.share_over_levels =
        static_cast<double>(over) / (static_cast<double>(width) * static_cast<double>(height));
    return difference;
}
} // namespace reckless::test
