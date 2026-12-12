// What a window decides about drawing on the GPU (window/GpuDrawing.h), which needs no window, no GPU and no display
// and so is held on every platform and in the builds with no GUI: which a request asks for, the order the reasons it is
// refused are checked in, the environment's word, the GL versions that are drawn on, how often a lost GPU is made
// again, every reason said in words, and what a child window with no GPU path of its own answers.
#include <gtest/gtest.h>

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>

#include "EarlyBackBuffer.h"
#include "GpuDrawing.h"
#include "GpuSwapInterval.h"
#include "View.h"
#include "Window.h"

using reckless::window::ChosenDrawing;
using reckless::window::Drawing;
using reckless::window::DrawingFallback;
using reckless::window::DrawingRequest;
using reckless::window::DrawingState;

namespace
{
/** A back end to name in a request: the policy reads only whether there is one, never what it is. */
const reckless::window::GpuBackend *SomeBackEnd()
{
    static const int stand_in = 0;
    return reinterpret_cast<const reckless::window::GpuBackend *>(&stand_in);
}

/** A child window with nothing of a platform's: the defaults every platform's window inherits until it has a GPU path
    of its own, as macOS's and Linux's do. */
class WindowOfNoPlatform final : public reckless::window::ChildWindow
{
  public:
    void SetScale(float) override
    {
    }

    void SetFrameCallback(std::function<void()>) override
    {
    }
};
} // namespace

TEST(GpuDrawing, ADefaultRequestAsksForNoCacheLimitAndNoIdlePurge)
{
    const DrawingRequest unasked;
    EXPECT_EQ(unasked.gpu_cache_bytes, 0u);
    EXPECT_EQ(unasked.gpu_cache_idle_seconds, 0.0);
    EXPECT_EQ(reckless::window::GpuCacheOf(unasked), reckless::window::GpuCacheRequest{});
    // A request made by position, as GpuDrawingRequest() does, carries the same zeros.
    const DrawingRequest asked{Drawing::kGpu, SomeBackEnd()};
    EXPECT_EQ(asked.gpu_cache_bytes, 0u);
    EXPECT_EQ(asked.gpu_cache_idle_seconds, 0.0);
    EXPECT_EQ(reckless::window::GpuCacheCleanupInterval(0.0).count(), 0) << "no idle time, no purge to pace";
}

TEST(GpuDrawing, TheCacheNumbersAreCarriedFromTheRequestAndPaceThePurge)
{
    DrawingRequest request{Drawing::kGpu, SomeBackEnd()};
    request.gpu_cache_bytes                       = 128u * 1024u * 1024u;
    request.gpu_cache_idle_seconds                = 30.0;
    const reckless::window::GpuCacheRequest cache = reckless::window::GpuCacheOf(request);
    EXPECT_EQ(cache.bytes, 128u * 1024u * 1024u);
    EXPECT_EQ(cache.idle_seconds, 30.0);
    EXPECT_NE(cache, reckless::window::GpuCacheRequest{});
    // The purge looks once a second, and oftener where the idle time is short; never on every frame.
    EXPECT_EQ(reckless::window::GpuCacheCleanupInterval(30.0).count(), 1000);
    EXPECT_EQ(reckless::window::GpuCacheCleanupInterval(2.0).count(), 1000);
    EXPECT_EQ(reckless::window::GpuCacheCleanupInterval(1.0).count(), 500);
    EXPECT_EQ(reckless::window::GpuCacheCleanupInterval(0.3).count(), 150);
    EXPECT_EQ(reckless::window::GpuCacheCleanupInterval(0.0001).count(), 1);
    EXPECT_EQ(reckless::window::GpuCacheCleanupInterval(-5.0).count(), 0);
    // The idle time handed to Skia in whole milliseconds, rounded up so nothing is let go early.
    EXPECT_EQ(reckless::window::GpuCacheIdleTime(30.0).count(), 30000);
    EXPECT_EQ(reckless::window::GpuCacheIdleTime(0.3).count(), 300);
    EXPECT_EQ(reckless::window::GpuCacheIdleTime(0.0004).count(), 1);
}

TEST(GpuDrawing, ADefaultRequestAsksForTheCpuRasterAndIsAnsweredNotAsked)
{
    const DrawingRequest unasked;
    EXPECT_EQ(unasked.drawing, Drawing::kCpuRaster);
    EXPECT_EQ(unasked.gpu_backend, nullptr);
    for (const bool is_forced_off : {false, true})
    {
        for (const bool has_platform_gpu : {false, true})
        {
            const DrawingState state = ChosenDrawing(unasked, is_forced_off, has_platform_gpu);
            EXPECT_EQ(state.drawing, Drawing::kCpuRaster);
            EXPECT_EQ(state.why, DrawingFallback::kNotAsked) << "nothing refused what was never asked for";
            EXPECT_TRUE(state.renderer.empty());
            EXPECT_EQ(state.contexts_lost, 0);
        }
    }
    const DrawingState never;
    EXPECT_EQ(never.drawing, Drawing::kCpuRaster) << "a window's state before anyone asks";
    EXPECT_EQ(never.why, DrawingFallback::kNotAsked);
}

TEST(GpuDrawing, TheGpuAskedForIsTriedOnlyWhereNothingRefusesItAndEachRefusalIsSaidInItsOrder)
{
    const DrawingRequest asked{Drawing::kGpu, SomeBackEnd()};
    const DrawingState   tried = ChosenDrawing(asked, false, true);
    EXPECT_EQ(tried.drawing, Drawing::kGpu) << "the platform is to try";
    EXPECT_EQ(tried.why, DrawingFallback::kNone);

    // The environment first, so a run with the GPU turned off says so on every platform; then the platform; then the
    // back end.
    EXPECT_EQ(ChosenDrawing(asked, true, true).why, DrawingFallback::kForcedOff);
    EXPECT_EQ(ChosenDrawing(asked, true, false).why, DrawingFallback::kForcedOff);
    EXPECT_EQ(ChosenDrawing({Drawing::kGpu, nullptr}, true, true).why, DrawingFallback::kForcedOff);
    EXPECT_EQ(ChosenDrawing(asked, false, false).why, DrawingFallback::kNoGpuOnThisPlatform);
    EXPECT_EQ(ChosenDrawing({Drawing::kGpu, nullptr}, false, false).why, DrawingFallback::kNoGpuOnThisPlatform);
    EXPECT_EQ(ChosenDrawing({Drawing::kGpu, nullptr}, false, true).why, DrawingFallback::kNotLinked);
    for (const bool is_forced_off : {false, true})
    {
        for (const bool has_platform_gpu : {false, true})
        {
            const DrawingState state = ChosenDrawing(asked, is_forced_off, has_platform_gpu);
            EXPECT_EQ(state.drawing == Drawing::kGpu, state.why == DrawingFallback::kNone)
                << "on the GPU exactly where nothing fell back";
        }
    }
}

TEST(GpuDrawing, TheSwapIntervalIsOneInFullScreenAndZeroWindowedUnlessTheEnvironmentSaysOtherwise)
{
    using reckless::window::SwapIntervalFor;
    using reckless::window::SwapIntervalRequest;
    using reckless::window::SwapIntervalRequestOf;
    EXPECT_STREQ(reckless::window::kGpuSwapIntervalEnvironmentVariable, "RECKLESS_GPU_SWAP_INTERVAL");
    EXPECT_EQ(SwapIntervalFor(SwapIntervalRequest::kAuto, true), 1);
    EXPECT_EQ(SwapIntervalFor(SwapIntervalRequest::kAuto, false), 0);
    EXPECT_EQ(SwapIntervalFor(SwapIntervalRequest::kNoWait, true), 0);
    EXPECT_EQ(SwapIntervalFor(SwapIntervalRequest::kNoWait, false), 0);
    EXPECT_EQ(SwapIntervalFor(SwapIntervalRequest::kEveryBlank, true), 1);
    EXPECT_EQ(SwapIntervalFor(SwapIntervalRequest::kEveryBlank, false), 1);
    EXPECT_EQ(SwapIntervalRequestOf(std::optional<std::string>("0")), SwapIntervalRequest::kNoWait);
    EXPECT_EQ(SwapIntervalRequestOf(std::optional<std::string>("1")), SwapIntervalRequest::kEveryBlank);
    for (const char *other : {"auto", "", "2", "fs1", "AUTO"})
    {
        EXPECT_EQ(SwapIntervalRequestOf(std::optional<std::string>(other)), SwapIntervalRequest::kAuto) << other;
    }
    EXPECT_EQ(SwapIntervalRequestOf(std::nullopt), SwapIntervalRequest::kAuto);
}

TEST(GpuDrawing, OnlyOffInTheEnvironmentTurnsTheGpuOff)
{
    EXPECT_STREQ(reckless::window::kGpuDrawingEnvironmentVariable, "RECKLESS_GPU_DRAWING");
    EXPECT_TRUE(reckless::window::IsGpuDrawingForcedOff(std::optional<std::string>("off")));
    EXPECT_FALSE(reckless::window::IsGpuDrawingForcedOff(std::nullopt)) << "unset leaves it to the request";
    for (const char *other : {"", "on", "OFF", "0", "1", "cpu", "off "})
    {
        EXPECT_FALSE(reckless::window::IsGpuDrawingForcedOff(std::optional<std::string>(other)))
            << "'" << other << "' is not off, as RECKLESS_UPDATE_CHECK reads only off";
    }
}

TEST(GpuDrawing, OnlySoftwareInTheEnvironmentNamesASoftwareGl)
{
    EXPECT_STREQ(reckless::window::kSoftwareGpuDrawingValue, "software");
    EXPECT_TRUE(reckless::window::IsSoftwareGpuDrawingAllowed(std::optional<std::string>("software")));
    EXPECT_FALSE(reckless::window::IsSoftwareGpuDrawingAllowed(std::nullopt)) << "unset: a software GL is refused";
    for (const char *other : {"", "on", "off", "Software", "SOFTWARE", "software ", " software", "soft", "1", "true"})
    {
        EXPECT_FALSE(reckless::window::IsSoftwareGpuDrawingAllowed(std::optional<std::string>(other)))
            << "'" << other << "' is not the name: the refusal stands";
    }
    // One word, so the two switches never both hold: `off` is not `software`, and `software` is not `off`.
    EXPECT_FALSE(reckless::window::IsGpuDrawingForcedOff(std::optional<std::string>("software")));
    EXPECT_FALSE(reckless::window::IsSoftwareGpuDrawingAllowed(std::optional<std::string>("off")));
}

TEST(GpuDrawing, AGlIsDrawnOnFromThreeAndWindowsOwnSoftwareGlIsNot)
{
    using reckless::window::IsGlNewEnough;
    EXPECT_TRUE(IsGlNewEnough("4.6.0 NVIDIA 610.62"));
    EXPECT_TRUE(IsGlNewEnough("3.0 Mesa 23.1"));
    EXPECT_TRUE(IsGlNewEnough("3.3 (Compatibility Profile) Mesa 24.0.5"));
    EXPECT_TRUE(IsGlNewEnough("OpenGL ES 3.2 Mesa 24.0"));
    EXPECT_TRUE(IsGlNewEnough("10.0"));
    EXPECT_TRUE(IsGlNewEnough("99999999999999999999.0")) << "a number past any GL's neither overflows nor refuses";
    EXPECT_FALSE(IsGlNewEnough("1.1.0")) << "Windows' own software GL, on a machine with no GPU driver";
    EXPECT_FALSE(IsGlNewEnough("2.1 Mesa 7.0"));
    EXPECT_FALSE(IsGlNewEnough("OpenGL ES 2.0"));
    EXPECT_FALSE(IsGlNewEnough(""));
    EXPECT_FALSE(IsGlNewEnough("no version"));
    EXPECT_FALSE(IsGlNewEnough(nullptr)) << "a context that names no version is not drawn on";
}

TEST(GpuDrawing, ALostGpuIsMadeAgainAFewTimesAndThenGivenUp)
{
    using reckless::window::kMostGpuContextsLost;
    using reckless::window::MayMakeTheGpuContextAgain;
    EXPECT_GE(kMostGpuContextsLost, 1) << "a driver that resets once is drawn on again";
    for (int lost = 1; lost <= kMostGpuContextsLost; ++lost)
    {
        EXPECT_TRUE(MayMakeTheGpuContextAgain(lost)) << lost;
    }
    EXPECT_FALSE(MayMakeTheGpuContextAgain(kMostGpuContextsLost + 1));
    EXPECT_FALSE(MayMakeTheGpuContextAgain(kMostGpuContextsLost + 100));
}

TEST(GpuDrawing, EveryReasonIsSaidInWordsOfItsOwn)
{
    std::set<std::string> said;
    for (const DrawingFallback why :
         {DrawingFallback::kNone, DrawingFallback::kNotAsked, DrawingFallback::kForcedOff, DrawingFallback::kNotLinked,
          DrawingFallback::kNoGpuOnThisPlatform, DrawingFallback::kNoPixelFormat, DrawingFallback::kNoContext,
          DrawingFallback::kGlTooOld, DrawingFallback::kNoSkiaInterface, DrawingFallback::kNoSkiaContext,
          DrawingFallback::kNoSurface, DrawingFallback::kContextLostTooOften, DrawingFallback::kContextNotMadeAgain,
          DrawingFallback::kSoftwareRenderer, DrawingFallback::kNoMetalDevice})
    {
        const char *text = reckless::window::TextOf(why);
        ASSERT_NE(text, nullptr);
        EXPECT_NE(std::string(text), "");
        EXPECT_NE(std::string(text), "unknown");
        EXPECT_TRUE(said.insert(text).second) << "said twice: " << text;
    }
    EXPECT_STREQ(reckless::window::TextOf(static_cast<DrawingFallback>(999)), "unknown");
}

TEST(GpuDrawing, AWindowWithNoGpuPathOfItsOwnAnswersTheCpuRasterAndSaysWhy)
{
    WindowOfNoPlatform window;
    EXPECT_EQ(window.DrawingNow().why, DrawingFallback::kNotAsked);
    const DrawingState asked = window.SetDrawing({Drawing::kGpu, SomeBackEnd()});
    EXPECT_EQ(asked.drawing, Drawing::kCpuRaster);
    // The environment may turn the GPU off for the run this suite is in; either answer is a refusal said.
    EXPECT_TRUE(asked.why == DrawingFallback::kNoGpuOnThisPlatform || asked.why == DrawingFallback::kForcedOff)
        << reckless::window::TextOf(asked.why);
    EXPECT_EQ(window.SetDrawing({}).why, DrawingFallback::kNotAsked);
}

TEST(GpuDrawing, TheNewBackEndsReasonsAreSaidInWordsThatNameWhatRefused)
{
    using reckless::window::TextOf;
    EXPECT_STREQ(TextOf(DrawingFallback::kSoftwareRenderer),
                 "the GL is a software renderer, which the CPU raster outdraws");
    EXPECT_STREQ(TextOf(DrawingFallback::kNoMetalDevice), "there is no Metal device to draw with");
    // Words shared by every back end say nothing of one API; Windows' own say GL, as they always did.
    EXPECT_STREQ(TextOf(DrawingFallback::kNoSkiaContext),
                 "Skia would not make its GPU context on the GPU's graphics API");
    EXPECT_STREQ(TextOf(DrawingFallback::kNoContext), "the platform would not make a GL context on the window");
    EXPECT_STREQ(TextOf(DrawingFallback::kGlTooOld), "the GL given is older than 3.0");
}

TEST(GpuDrawing, ARefusalOfTheEnvironmentOrThePlatformComesBeforeAnyBackEndsOwn)
{
    // The new reasons are a back end's own, found only once the platform tries: ChosenDrawing never answers them, and
    // answers the same for every platform that has a path, so the order of its checks is the order it always was.
    const DrawingRequest asked{Drawing::kGpu, SomeBackEnd()};
    for (const bool is_forced_off : {false, true})
    {
        for (const bool has_platform_gpu : {false, true})
        {
            const DrawingFallback why = ChosenDrawing(asked, is_forced_off, has_platform_gpu).why;
            EXPECT_NE(why, DrawingFallback::kSoftwareRenderer);
            EXPECT_NE(why, DrawingFallback::kNoMetalDevice);
        }
    }
    EXPECT_EQ(ChosenDrawing(asked, true, true).why, DrawingFallback::kForcedOff);
    EXPECT_EQ(ChosenDrawing(asked, false, false).why, DrawingFallback::kNoGpuOnThisPlatform);
    EXPECT_EQ(ChosenDrawing({Drawing::kGpu, nullptr}, false, true).why, DrawingFallback::kNotLinked);
    EXPECT_EQ(ChosenDrawing(asked, false, true).why, DrawingFallback::kNone);
}

TEST(GpuDrawing, ASoftwareGlIsNamedByItsRenderer)
{
    using reckless::window::IsSoftwareRenderer;
    EXPECT_TRUE(IsSoftwareRenderer("llvmpipe (LLVM 17.0.6, 256 bits)"));
    EXPECT_TRUE(IsSoftwareRenderer("softpipe"));
    EXPECT_TRUE(IsSoftwareRenderer("Mesa Software Rasterizer"));
    EXPECT_TRUE(IsSoftwareRenderer("SWRAST"));
    EXPECT_TRUE(IsSoftwareRenderer("Apple Software Renderer"));
    EXPECT_FALSE(IsSoftwareRenderer("NVIDIA GeForce RTX 4070 Laptop GPU/PCIe/SSE2"));
    EXPECT_FALSE(IsSoftwareRenderer("Mesa Intel(R) UHD Graphics 630 (CFL GT2)"));
    EXPECT_FALSE(IsSoftwareRenderer("AMD Radeon Pro 5500M OpenGL Engine"));
    EXPECT_FALSE(IsSoftwareRenderer(""));
    EXPECT_FALSE(IsSoftwareRenderer(nullptr));
}

TEST(GpuDrawing, EachNameOfASoftwareRendererIsFoundInAnyCapitalisation)
{
    // The decision that keeps a software GL from being started for a window, held directly: it needs no display, no GPU
    // and no environment, so it runs on every machine and cannot skip. The window suite's case that proves the same
    // refusal end to end skips where the EGL is not Mesa's (NVIDIA's ignores LIBGL_ALWAYS_SOFTWARE).
    using reckless::window::IsSoftwareRenderer;
    for (const char *name : {"llvmpipe", "softpipe", "swrast", "software rasterizer", "software renderer"})
    {
        EXPECT_TRUE(IsSoftwareRenderer(name)) << name;
    }
    for (const char *name : {"LLVMPIPE (LLVM 15.0.7, 256 bits)", "SoftPipe", "Mesa SwRast", "SOFTWARE RASTERIZER",
                             "Apple Software Renderer", "Mesa Software Rasterizer"})
    {
        EXPECT_TRUE(IsSoftwareRenderer(name)) << name;
    }
    EXPECT_FALSE(IsSoftwareRenderer(nullptr));
    EXPECT_FALSE(IsSoftwareRenderer(""));
}

TEST(GpuDrawing, TheRenderersOfRealGpusAreNotSoftware)
{
    using reckless::window::IsSoftwareRenderer;
    // VMware's virtual GPU names LLVM in its renderer string but draws on the host's GPU: a bare "llvm" is deliberately
    // not among the names, and that is what lets a virtual machine run the GPU suites at all.
    EXPECT_FALSE(IsSoftwareRenderer("SVGA3D; build: RELEASE;  LLVM;"));
    EXPECT_FALSE(IsSoftwareRenderer("llvm"));
    EXPECT_FALSE(IsSoftwareRenderer("Mesa Intel(R) UHD Graphics 630 (CFL GT2)"));
    EXPECT_FALSE(IsSoftwareRenderer("Quadro P2000/PCIe/SSE2"));
}

// ---- The back buffer taken before the frame (window/EarlyBackBuffer.h) -------------------------------------------
//
// The rules for holding one between the taking and the present, which need no GPU: a frame that never presented
// keeps its buffer rather than taking a second, a resize lets one go because it can no longer be shown, and a
// present empties the holder either way. A std::shared_ptr<int> stands in for a back end's surface.

namespace
{
using StandIn = std::shared_ptr<int>;
using Held    = reckless::window::EarlyBackBuffer<StandIn>;
using reckless::gfx::PointI;

/** A surface the stand-in can tell apart. @param which what to call it @return the stand-in */
StandIn Made(int which)
{
    return std::make_shared<int>(which);
}
} // namespace

TEST(EarlyBackBuffer, HoldsNothingUntilOneIsTakenAndSaysTheSizeItWasTakenAt)
{
    Held held;
    EXPECT_FALSE(held.holds());
    EXPECT_EQ(held.size(), (PointI{0, 0}));
    held.TakeNow({640, 480}, [] { return Made(1); });
    EXPECT_TRUE(held.holds());
    EXPECT_EQ(held.size(), (PointI{640, 480}));
}

TEST(EarlyBackBuffer, AFrameThatNeverPresentedKeepsItsBufferRatherThanTakingASecond)
{
    Held held;
    int  taken = 0;
    held.TakeNow({640, 480}, [&] {
        ++taken;
        return Made(1);
    });
    held.TakeNow({640, 480}, [&] {
        ++taken;
        return Made(2);
    });
    EXPECT_EQ(taken, 1) << "two of the pool's three would be held for one frame";
    EXPECT_EQ(*held.ForPresent({640, 480}), 1) << "and it is the one already taken that is presented";
}

TEST(EarlyBackBuffer, ASizeChangeLetsTheOldOneGoBecauseItCannotBeShown)
{
    Held held;
    held.TakeNow({640, 480}, [] { return Made(1); });
    const StandIn watched = held.ForPresent({640, 480});
    held.TakeNow({640, 480}, [] { return Made(1); });
    held.TakeNow({800, 600}, [] { return Made(2); }); // a resize between one frame and the next
    EXPECT_EQ(held.size(), (PointI{800, 600}));
    EXPECT_EQ(*held.ForPresent({800, 600}), 2);
}

TEST(EarlyBackBuffer, APresentEmptiesTheHolderWhetherOrNotTheSizeStillFits)
{
    Held held;
    held.TakeNow({640, 480}, [] { return Made(1); });
    EXPECT_EQ(*held.ForPresent({640, 480}), 1);
    EXPECT_FALSE(held.holds()) << "presented, so the holder is empty";

    held.TakeNow({640, 480}, [] { return Made(2); });
    EXPECT_EQ(held.ForPresent({800, 600}), nullptr) << "a resize since: nothing to present, and the caller takes one";
    EXPECT_FALSE(held.holds()) << "and the one that cannot be shown is let go rather than kept";
}

TEST(EarlyBackBuffer, ReleaseGivesTheBufferBackAndATakeThatAnswersNothingHoldsNothing)
{
    Held held;
    held.TakeNow({640, 480}, [] { return Made(1); });
    held.Release();
    EXPECT_FALSE(held.holds());
    EXPECT_EQ(held.size(), (PointI{0, 0}));
    held.TakeNow({640, 480}, [] { return StandIn{}; }); // the back end had none free within its own timeout
    EXPECT_FALSE(held.holds()) << "nothing was taken, so nothing is held and no size is claimed";
    EXPECT_EQ(held.size(), (PointI{0, 0}));
}
