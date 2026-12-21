// The child window drawn on the GPU (ChildWindow::SetDrawing, window/GpuDrawing.h), in a suite of its own because it
// links the GPU's back end (reckless_window_gpu), which the window's own suite does not, so that one holds a window
// that carries none of it. On Windows: a known frame drawn on the GPU and read back twice - from the canvas the views
// drew into, and off the screen after the swap, against a window on the CPU raster drawn the same way as the control
// that says whether this screen can be read at all - then drawn again at another scale, then with its GPU lost and made
// again, and lost until the window gives it up for the CPU raster; and the fallback taken and said where the
// environment turns the GPU off. Where this machine's GL will not draw - CI's runners, which have no GPU driver and
// Windows' own software GL 1.1 - the GPU's cases skip with the reason the window gave, and the fallback's run. macOS's
// half, on Metal, is test_gpu_window_mac.mm. On Linux the request is accepted and answered with the CPU raster, which
// is what its window draws with until it has a GPU path of its own.
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include "include/core/SkCanvas.h"
#include "include/core/SkImageInfo.h"
#include "include/core/SkSurface.h"
#include "include/gpu/ganesh/GrDirectContext.h"
#include "include/gpu/ganesh/GrRecordingContext.h"

#include "GpuPresenter.h"

#include "GpuDrawingBackend.h"
#include "GpuSurfacePresenter.h"
#include "GpuSwapInterval.h"
#include "PixelTolerance.h"
#include "SkiaCanvas.h"
#include "View.h"
#include "Window.h"

using reckless::window::Drawing;
using reckless::window::DrawingFallback;
using reckless::window::DrawingState;

namespace
{
/** RECKLESS_GPU_DRAWING set to `value` for a scope, or taken away for an empty one, and put back as it was after. */
class GpuDrawingVariable
{
  public:
    /** The variable set.
        @param value  its value; empty to take it away */
    explicit GpuDrawingVariable(const char *value)
    {
        if (const auto was = reckless::core::EnvironmentVariable(reckless::window::kGpuDrawingEnvironmentVariable))
        {
            was_ = *was;
        }
        Set(value);
    }

    ~GpuDrawingVariable()
    {
        Set(was_ ? was_->c_str() : "");
    }

    GpuDrawingVariable(const GpuDrawingVariable &)            = delete;
    GpuDrawingVariable &operator=(const GpuDrawingVariable &) = delete;

  private:
    static void Set(const char *value)
    {
#if defined(_WIN32)
        _putenv_s(reckless::window::kGpuDrawingEnvironmentVariable, value);
#else
        if (*value == '\0')
        {
            unsetenv(reckless::window::kGpuDrawingEnvironmentVariable);
        }
        else
        {
            setenv(reckless::window::kGpuDrawingEnvironmentVariable, value, 1);
        }
#endif
    }

    std::optional<std::string> was_; ///< the value it had, where it had one.
};

using reckless::gfx::Color;

/** The four colors of the known frame, its quarters from the top left, along and down. */
constexpr Color kQuarterColors[4] = {Color::FromRgb(230, 20, 30), Color::FromRgb(20, 210, 40),
                                     Color::FromRgb(30, 40, 220), Color::FromRgb(240, 230, 20)};

// Only AreTheKnownFrame calls this, and that is guarded below, so it goes the same way.
#if defined(_WIN32) || defined(__linux__)
/** Whether `pixel`, 0xAARRGGBB, is `expected` within a few levels a channel: what a compositor that leaves the color
    alone gives back, with room for one that dithers.
    @param pixel     the pixel read
    @param expected  the color drawn
    @return          true when it is that color */
bool IsColor(std::uint32_t pixel, Color expected)
{
    const auto is_close = [](int a, int b) { return std::abs(a - b) <= 6; };
    return is_close(static_cast<int>((pixel >> 16) & 0xFFu), expected.red()) &&
           is_close(static_cast<int>((pixel >> 8) & 0xFFu), expected.green()) &&
           is_close(static_cast<int>(pixel & 0xFFu), expected.blue());
}
#endif

/** The known frame: a quarter of each color, with what it learned of the canvas it was painted on as it was - whether
    the canvas is on the GPU, whether its pixels can be written by hand, and the middle of each quarter read back off it
    - and, when asked, the GPU's context abandoned after painting, as a driver reset leaves it. */
class KnownFrame final : public reckless::view::View
{
  public:
    void Paint(reckless::gfx::Canvas &canvas) override
    {
        const int half_width  = width() / 2;
        const int half_height = height() / 2;
        for (int quarter = 0; quarter < 4; ++quarter)
        {
            canvas.SetColor(kQuarterColors[quarter]);
            canvas.FillRect(reckless::gfx::RectI{(quarter % 2) * half_width, (quarter / 2) * half_height,
                                                 width() - half_width, height() - half_height});
        }
        ++paints;
        auto *skia_canvas = dynamic_cast<reckless::gfx::SkiaCanvas *>(&canvas);
        if (skia_canvas == nullptr)
        {
            return;
        }
        SkCanvas &sk = skia_canvas->skia();
        is_on_gpu    = sk.recordingContext() != nullptr;
        SkImageInfo info;
        std::size_t row_bytes = 0;
        has_pixels_in_memory  = sk.accessTopLayerPixels(&info, &row_bytes) != nullptr;
        // The middle of each quarter in the canvas's own pixels, which are the window's: the device's size halved.
        const SkISize device = sk.getBaseLayerSize();
        for (int quarter = 0; quarter < 4; ++quarter)
        {
            const int         x     = (quarter % 2) * device.width() / 2 + device.width() / 4;
            const int         y     = (quarter / 2) * device.height() / 2 + device.height() / 4;
            std::uint32_t     pixel = 0;
            const SkImageInfo one   = SkImageInfo::Make(1, 1, kBGRA_8888_SkColorType, kPremul_SkAlphaType);
            canvas_pixels[quarter]  = sk.readPixels(one, &pixel, 4, x, y) ? pixel : 0u;
        }
        if (losses_to_cause > 0 && is_on_gpu)
        {
            --losses_to_cause;
            if (GrDirectContext *direct = sk.recordingContext()->asDirectContext())
            {
                direct->abandonContext(); // what a driver reset leaves Skia with
            }
        }
    }

    int           paints{0};                   ///< how many times it has been painted.
    bool          is_on_gpu{false};            ///< the last paint's canvas had a GPU context.
    bool          has_pixels_in_memory{false}; ///< the last paint's canvas gave its pixels to be written by hand.
    std::uint32_t canvas_pixels[4]{};          ///< the middle of each quarter as the last paint read it back.
    int           losses_to_cause{0};          ///< paints still to abandon the GPU's context after.
};

// **The helpers below belong to this file's own tests, and this file has none on macOS.** Its cases are
// guarded `#if defined(_WIN32)` / `#elif defined(__linux__)`, because the Mac's half of this suite is
// tests/test_gpu_window_mac.mm - Objective-C++, to reach the Metal layer - which carries its own copies.
// Compiled on macOS they are three functions nothing calls, which is a warning, and the warning is right:
// they are dead there. So they are built for the platforms whose cases this file carries, and not for the
// one whose cases live next door.
#if defined(_WIN32) || defined(__linux__)
/** Whether every quarter read is the color drawn there.
    @param quarters  the four pixels read, 0xAARRGGBB
    @return          true when each is its quarter's color */
bool AreTheKnownFrame(const std::uint32_t *quarters)
{
    for (int quarter = 0; quarter < 4; ++quarter)
    {
        if (!IsColor(quarters[quarter], kQuarterColors[quarter]))
        {
            return false;
        }
    }
    return true;
}

/** The pixels read, for a failure's message.
    @param quarters  the four pixels
    @return          them in hexadecimal */
std::string TextOfPixels(const std::uint32_t *quarters)
{
    char text[64];
    std::snprintf(text, sizeof(text), "%08X %08X %08X %08X", quarters[0], quarters[1], quarters[2], quarters[3]);
    return text;
}

/** The state a window drawn on the GPU reports, said for the log.
    @param state  the state
    @return       it in words */
std::string Described(const DrawingState &state)
{
    return std::string(state.drawing == Drawing::kGpu ? "the GPU" : "the CPU raster") + " (" +
           reckless::window::TextOf(state.why) + "), " + (state.renderer.empty() ? "no GL" : state.renderer) + ", " +
           std::to_string(state.contexts_lost) + " lost";
}
#endif
} // namespace

#if defined(_WIN32)
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

namespace
{
/** A window on the screen for a child window to sit in: a borderless, never-activated tool window at the top of the
    z-order, so the screen under it is its own and the focus stays where it was; on a thread aware of each monitor's
   DPI, so its pixels are the screen's. */
class ShownHost
{
  public:
    /** The window, `width` x `height` pixels, shown.
        @param width   the width, in pixels
        @param height  the height, in pixels */
    ShownHost(int width, int height)
    {
        was_aware_ = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        window_    = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP, 120,
                                     120, width, height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (window_ != nullptr)
        {
            ShowWindow(window_, SW_SHOWNOACTIVATE);
        }
    }

    ~ShownHost()
    {
        if (window_ != nullptr)
        {
            DestroyWindow(window_);
        }
        if (was_aware_ != nullptr)
        {
            SetThreadDpiAwarenessContext(was_aware_);
        }
    }

    ShownHost(const ShownHost &)            = delete;
    ShownHost &operator=(const ShownHost &) = delete;

    /** @return the window; null where Windows refused it */
    HWND window() const noexcept
    {
        return window_;
    }

  private:
    HWND                  window_{nullptr};    ///< the window.
    DPI_AWARENESS_CONTEXT was_aware_{nullptr}; ///< the thread's awareness before, put back after.
};

/** The thread's messages run for `milliseconds`, or until `is_done` says so.
    @param milliseconds  the most to run them for
    @param is_done       asked after each batch; empty to run them for the whole time */
void RunMessages(int milliseconds, const std::function<bool()> &is_done = {})
{
    const ULONGLONG until = GetTickCount64() + static_cast<ULONGLONG>(milliseconds);
    MSG             message{};
    while (GetTickCount64() < until)
    {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (is_done && is_done())
        {
            return;
        }
    }
}

/** The middle of each quarter of `window`'s client area as the display is shown it: read through DXGI Desktop
    Duplication, which hands over what the compositor composed - a GL window's swapped frame among it. A read of the
    screen's device context does not do here: GDI answers it from the windows' own GDI surfaces, which a GL window's
    frame is not drawn into, and does so even with the display off and nothing composed at all. The frame is drawn
    again before each frame is waited for, since the duplication hands over only what has changed, and the read ends
    once a composed frame shows the known frame or two seconds have gone. Nothing is read where the desktop cannot be
    duplicated (a locked desktop, a service's window station) or composes nothing (a display that is off).
    @param window  the window
    @param width   its client width, in pixels
    @param height  its client height, in pixels
    @param frame   the frame drawn there, repainted while the screen is read
    @return        the four pixels, 0xAARRGGBB, from the last composed frame; empty where none could be read */
std::optional<std::vector<std::uint32_t>> QuartersOnScreen(HWND window, int width, int height, KnownFrame &frame)
{
    using Microsoft::WRL::ComPtr;
    POINT origin{0, 0};
    ClientToScreen(window, &origin);
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
    {
        return std::nullopt;
    }
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput>   output;
    DXGI_OUTPUT_DESC      output_desc{};
    for (UINT a = 0; !output && factory->EnumAdapters1(a, &adapter) != DXGI_ERROR_NOT_FOUND; ++a)
    {
        ComPtr<IDXGIOutput> candidate;
        for (UINT o = 0; adapter->EnumOutputs(o, &candidate) != DXGI_ERROR_NOT_FOUND; ++o)
        {
            candidate->GetDesc(&output_desc);
            const RECT &r = output_desc.DesktopCoordinates;
            if (origin.x >= r.left && origin.x + width <= r.right && origin.y >= r.top && origin.y + height <= r.bottom)
            {
                output = candidate;
                break;
            }
        }
    }
    ComPtr<IDXGIOutput1>           output1;
    ComPtr<ID3D11Device>           device;
    ComPtr<ID3D11DeviceContext>    context;
    ComPtr<IDXGIOutputDuplication> duplication;
    if (!output || output_desc.Rotation > DXGI_MODE_ROTATION_IDENTITY || FAILED(output.As(&output1)) ||
        FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                                 &device, nullptr, &context)) ||
        FAILED(output1->DuplicateOutput(device.Get(), &duplication)))
    {
        return std::nullopt;
    }
    std::optional<std::vector<std::uint32_t>> read;
    const ULONGLONG                           until = GetTickCount64() + 2000;
    while (GetTickCount64() < until && !(read && AreTheKnownFrame(read->data())))
    {
        frame.Repaint();
        RunMessages(20);
        DXGI_OUTDUPL_FRAME_INFO info{};
        ComPtr<IDXGIResource>   resource;
        if (FAILED(duplication->AcquireNextFrame(50, &info, &resource)))
        {
            continue; // nothing composed yet, or nothing at all
        }
        ComPtr<ID3D11Texture2D> desktop;
        D3D11_TEXTURE2D_DESC    desc{};
        if (info.LastPresentTime.QuadPart != 0 && SUCCEEDED(resource.As(&desktop)))
        {
            desktop->GetDesc(&desc);
            desc.Usage          = D3D11_USAGE_STAGING;
            desc.BindFlags      = 0;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            desc.MiscFlags      = 0;
            ComPtr<ID3D11Texture2D>  staging;
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM &&
                SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)))
            {
                context->CopyResource(staging.Get(), desktop.Get());
                if (SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
                {
                    std::vector<std::uint32_t> quarters(4, 0u);
                    for (int quarter = 0; quarter < 4; ++quarter)
                    {
                        const int x =
                            origin.x - output_desc.DesktopCoordinates.left + (quarter % 2) * width / 2 + width / 4;
                        const int y =
                            origin.y - output_desc.DesktopCoordinates.top + (quarter / 2) * height / 2 + height / 4;
                        std::memcpy(&quarters[quarter],
                                    static_cast<const unsigned char *>(mapped.pData) +
                                        static_cast<std::size_t>(y) * mapped.RowPitch +
                                        static_cast<std::size_t>(x) * 4u,
                                    4);
                    }
                    context->Unmap(staging.Get(), 0);
                    read = std::move(quarters);
                }
            }
        }
        duplication->ReleaseFrame();
    }
    return read;
}

/** The known frame drawn in a shown window on the CPU raster, and whether the screen gave it back: the control that
   says whether a window's pixels can be read off this screen at all - a locked desktop, or a window station that shows
    nothing, gives none back, and then nothing is held of what the GPU's window shows either.
    @return  true when the screen gives a window's pixels back */
bool CanTheScreenBeRead()
{
    constexpr int kSize = 160;
    ShownHost     host(kSize, kSize);
    KnownFrame    frame;
    frame.SetBounds({kSize, kSize});
    auto child = reckless::window::CreateChildWindow(host.window(), frame, kSize, kSize, 1.0f);
    if (child == nullptr)
    {
        return false;
    }
    RunMessages(1500, [&] { return frame.paints > 0; });
    const auto quarters = QuartersOnScreen(host.window(), kSize, kSize, frame);
    std::printf("[ gpu window ] the control, on the CPU raster: %d paints, %s on the screen\n", frame.paints,
                quarters ? TextOfPixels(quarters->data()).c_str() : "nothing composed");
    return frame.paints > 0 && quarters && AreTheKnownFrame(quarters->data());
}

/** The known frame as the display is shown it, checked: what a test that has seen its control read holds of a window.
    @param window  the window
    @param width   its client width, in pixels
    @param height  its client height, in pixels
    @param frame   the frame drawn there
    @param what    what is being held, for the log and a failure's message */
void HoldsTheKnownFrameOnScreen(HWND window, int width, int height, KnownFrame &frame, const char *what)
{
    const auto quarters = QuartersOnScreen(window, width, height, frame);
    std::printf("[ gpu window ] %s: %s on the screen\n", what,
                quarters ? TextOfPixels(quarters->data()).c_str() : "nothing composed");
    ASSERT_TRUE(quarters.has_value()) << what << ": the screen gave nothing back, though the control's read";
    EXPECT_TRUE(AreTheKnownFrame(quarters->data())) << what << ": " << TextOfPixels(quarters->data());
}

} // namespace

TEST(GpuWindow, DrawsAKnownFrameOnTheGpuThatTheCanvasAndTheScreenBothGiveBack)
{
    GpuDrawingVariable unset("");
    constexpr int      kWidth  = 240;
    constexpr int      kHeight = 160;
    ShownHost          host(kWidth, kHeight);
    ASSERT_NE(host.window(), nullptr);
    KnownFrame frame;
    frame.SetBounds({kWidth, kHeight});
    auto child = reckless::window::CreateChildWindow(host.window(), frame, kWidth, kHeight, 1.0f);
    ASSERT_NE(child, nullptr);
    const DrawingState state = child->SetDrawing(reckless::window::GpuDrawingRequest());
    std::printf("[ gpu window ] asked for the GPU: %s\n", Described(state).c_str());
    std::fflush(stdout);
    EXPECT_EQ(child->DrawingNow().drawing, state.drawing) << "and says the same when asked again";
    if (state.drawing != Drawing::kGpu)
    {
        EXPECT_NE(state.why, DrawingFallback::kNone);
        EXPECT_NE(state.why, DrawingFallback::kNotAsked) << "it was asked, so it says why it did not";
        GTEST_SKIP() << "no GPU to draw on here: " << reckless::window::TextOf(state.why) << " ("
                     << (state.renderer.empty() ? "no GL context" : state.renderer) << ")";
    }
    EXPECT_EQ(state.why, DrawingFallback::kNone);
    EXPECT_FALSE(state.renderer.empty()) << "the GL is named, for a product's log";

    RunMessages(1500, [&] { return frame.paints > 0; });
    if (frame.paints == 0)
    {
        GTEST_SKIP() << "nothing painted at all: a window station that shows nothing";
    }
    EXPECT_TRUE(frame.is_on_gpu) << "its canvas has a GPU context, which is how a view asks";
    EXPECT_FALSE(frame.has_pixels_in_memory) << "and gives no pixels to be written by hand";
    EXPECT_TRUE(AreTheKnownFrame(frame.canvas_pixels))
        << "the canvas gives back what was drawn on it: " << TextOfPixels(frame.canvas_pixels);
    if (!CanTheScreenBeRead())
    {
        GTEST_SKIP() << "the display composes nothing a window's pixels can be read back from here - the control on "
                        "the CPU raster read nothing or read wrong: a display that is off, a locked desktop, a "
                        "service's window station - so what the swap presented is not held";
    }
    // The swap put the frame on the screen, the right way up.
    HoldsTheKnownFrameOnScreen(host.window(), kWidth, kHeight, frame, "on the GPU");
    EXPECT_EQ(child->DrawingNow().drawing, Drawing::kGpu);
}

TEST(GpuWindow, AScaleAndASizeChangeRebuildTheSurfaceAndItGoesOnDrawing)
{
    GpuDrawingVariable unset("");
    constexpr int      kWidth  = 200;
    constexpr int      kHeight = 120;
    ShownHost          host(kWidth * 2, kHeight * 2);
    ASSERT_NE(host.window(), nullptr);
    KnownFrame frame;
    frame.SetBounds({kWidth, kHeight});
    auto child = reckless::window::CreateChildWindow(host.window(), frame, kWidth, kHeight, 1.0f);
    ASSERT_NE(child, nullptr);
    const DrawingState state = child->SetDrawing(reckless::window::GpuDrawingRequest());
    if (state.drawing != Drawing::kGpu)
    {
        GTEST_SKIP() << "no GPU to draw on here: " << reckless::window::TextOf(state.why);
    }
    RunMessages(1500, [&] { return frame.paints > 0; });
    if (frame.paints == 0)
    {
        GTEST_SKIP() << "nothing painted at all: a window station that shows nothing";
    }
    // A DPI change and a move to another monitor reach the window as a new scale, full screen and a resize as a new
    // size of the root at the same scale (app/AppRun.cpp): both come here as SetScale.
    for (const auto &[scale, width, height] : {std::tuple{2.0f, kWidth, kHeight}, std::tuple{1.0f, kWidth * 2, kHeight},
                                               std::tuple{1.5f, kWidth, kHeight * 2 / 3}})
    {
        frame.SetBounds({width, height});
        const int painted = frame.paints;
        child->SetScale(scale);
        RunMessages(1500, [&] { return frame.paints > painted; });
        ASSERT_GT(frame.paints, painted) << "the window is drawn again at " << scale;
        EXPECT_EQ(child->DrawingNow().drawing, Drawing::kGpu) << "and is still on the GPU at " << scale;
        EXPECT_TRUE(frame.is_on_gpu);
        EXPECT_TRUE(AreTheKnownFrame(frame.canvas_pixels))
            << "at " << scale << ", " << width << " x " << height << ": " << TextOfPixels(frame.canvas_pixels);
    }
    if (CanTheScreenBeRead())
    {
        HoldsTheKnownFrameOnScreen(host.window(), static_cast<int>(std::lround(frame.width() * 1.5f)),
                                   static_cast<int>(std::lround(frame.height() * 1.5f)), frame, "on the GPU at 1.5");
    }
}

TEST(GpuWindow, ALostGpuIsMadeAgainAndOneLostTooOftenIsGivenUpForTheCpuRaster)
{
    GpuDrawingVariable unset("");
    constexpr int      kSize = 160;
    ShownHost          host(kSize, kSize);
    ASSERT_NE(host.window(), nullptr);
    KnownFrame frame;
    frame.SetBounds({kSize, kSize});
    auto child = reckless::window::CreateChildWindow(host.window(), frame, kSize, kSize, 1.0f);
    ASSERT_NE(child, nullptr);
    if (const DrawingState state = child->SetDrawing(reckless::window::GpuDrawingRequest());
        state.drawing != Drawing::kGpu)
    {
        GTEST_SKIP() << "no GPU to draw on here: " << reckless::window::TextOf(state.why);
    }
    RunMessages(1500, [&] { return frame.paints > 0; });
    if (frame.paints == 0)
    {
        GTEST_SKIP() << "nothing painted at all: a window station that shows nothing";
    }

    // Lost once: made again, and the frame drawn again on the new context.
    frame.losses_to_cause = 1;
    frame.Repaint();
    RunMessages(1500, [&] { return frame.losses_to_cause == 0 && child->DrawingNow().contexts_lost == 1; });
    const int painted_after_one = frame.paints;
    RunMessages(1500, [&] { return frame.paints > painted_after_one; });
    DrawingState now = child->DrawingNow();
    std::printf("[ gpu window ] lost once: %s\n", Described(now).c_str());
    EXPECT_EQ(now.contexts_lost, 1);
    EXPECT_EQ(now.drawing, Drawing::kGpu) << "a GPU lost once is made again";
    EXPECT_EQ(now.why, DrawingFallback::kNone);
    EXPECT_TRUE(frame.is_on_gpu);
    EXPECT_TRUE(AreTheKnownFrame(frame.canvas_pixels)) << TextOfPixels(frame.canvas_pixels);

    // Lost until it is given up: the CPU raster, said, and the frame drawn on it.
    frame.losses_to_cause = reckless::window::kMostGpuContextsLost;
    for (int loss = 0; loss < reckless::window::kMostGpuContextsLost; ++loss)
    {
        const int lost_before = child->DrawingNow().contexts_lost;
        frame.Repaint();
        RunMessages(1500, [&] { return child->DrawingNow().contexts_lost > lost_before; });
    }
    const int painted_after_all = frame.paints;
    frame.Repaint();
    RunMessages(1500, [&] { return frame.paints > painted_after_all; });
    now = child->DrawingNow();
    std::printf("[ gpu window ] lost %d times: %s\n", now.contexts_lost, Described(now).c_str());
    EXPECT_EQ(now.contexts_lost, reckless::window::kMostGpuContextsLost + 1);
    EXPECT_EQ(now.drawing, Drawing::kCpuRaster) << "a GPU lost too often is given up";
    EXPECT_EQ(now.why, DrawingFallback::kContextLostTooOften);
    EXPECT_FALSE(frame.is_on_gpu) << "and the views are drawn on the CPU raster";
    EXPECT_TRUE(frame.has_pixels_in_memory) << "whose pixels a view may write by hand again";
    EXPECT_TRUE(AreTheKnownFrame(frame.canvas_pixels)) << TextOfPixels(frame.canvas_pixels);
    if (CanTheScreenBeRead())
    {
        HoldsTheKnownFrameOnScreen(host.window(), kSize, kSize, frame,
                                   "the CPU raster on a window that had a GL pixel format");
    }
}

TEST(GpuWindow, AWindowAskedBackToTheCpuRasterDrawsThereAgain)
{
    GpuDrawingVariable unset("");
    constexpr int      kSize = 160;
    ShownHost          host(kSize, kSize);
    ASSERT_NE(host.window(), nullptr);
    KnownFrame frame;
    frame.SetBounds({kSize, kSize});
    auto child = reckless::window::CreateChildWindow(host.window(), frame, kSize, kSize, 1.0f);
    ASSERT_NE(child, nullptr);
    if (child->SetDrawing(reckless::window::GpuDrawingRequest()).drawing != Drawing::kGpu)
    {
        GTEST_SKIP() << "no GPU to draw on here";
    }
    RunMessages(1500, [&] { return frame.paints > 0; });
    if (frame.paints == 0)
    {
        GTEST_SKIP() << "nothing painted at all: a window station that shows nothing";
    }
    const DrawingState back = child->SetDrawing({});
    EXPECT_EQ(back.drawing, Drawing::kCpuRaster);
    EXPECT_EQ(back.why, DrawingFallback::kNotAsked) << "a default request is the CPU raster, not asked for the GPU";
    const int painted = frame.paints;
    RunMessages(1500, [&] { return frame.paints > painted; });
    EXPECT_GT(frame.paints, painted) << "the whole window drawn again on the CPU raster";
    EXPECT_FALSE(frame.is_on_gpu);
    EXPECT_TRUE(frame.has_pixels_in_memory);
    EXPECT_TRUE(AreTheKnownFrame(frame.canvas_pixels)) << TextOfPixels(frame.canvas_pixels);
    // And to the GPU again, on the pixel format the window kept from the first time.
    EXPECT_EQ(child->SetDrawing(reckless::window::GpuDrawingRequest()).drawing, Drawing::kGpu);
    const int painted_again = frame.paints;
    RunMessages(1500, [&] { return frame.paints > painted_again; });
    EXPECT_TRUE(frame.is_on_gpu);
    EXPECT_TRUE(AreTheKnownFrame(frame.canvas_pixels)) << TextOfPixels(frame.canvas_pixels);
}

TEST(GpuWindow, TheEnvironmentTurnsTheGpuOffAndTheWindowSaysSoAndDrawsOnTheCpuRaster)
{
    // RECKLESS_GPU_DRAWING=off: what a person whose driver misdraws sets, and what holds the fallback on any machine,
    // CI's among them.
    GpuDrawingVariable off("off");
    constexpr int      kSize = 160;
    ShownHost          host(kSize, kSize);
    ASSERT_NE(host.window(), nullptr);
    KnownFrame frame;
    frame.SetBounds({kSize, kSize});
    auto child = reckless::window::CreateChildWindow(host.window(), frame, kSize, kSize, 1.0f);
    ASSERT_NE(child, nullptr);
    const DrawingState state = child->SetDrawing(reckless::window::GpuDrawingRequest());
    EXPECT_EQ(state.drawing, Drawing::kCpuRaster);
    EXPECT_EQ(state.why, DrawingFallback::kForcedOff);
    EXPECT_TRUE(state.renderer.empty()) << "and no GL context was made to find that out";
    EXPECT_EQ(child->DrawingNow().why, DrawingFallback::kForcedOff) << "it says the same when asked again";
    RunMessages(1500, [&] { return frame.paints > 0; });
    if (frame.paints == 0)
    {
        GTEST_SKIP() << "nothing painted at all: a window station that shows nothing";
    }
    EXPECT_FALSE(frame.is_on_gpu) << "the views are drawn on the CPU raster";
    EXPECT_TRUE(frame.has_pixels_in_memory) << "whose pixels a view may write by hand";
    EXPECT_TRUE(AreTheKnownFrame(frame.canvas_pixels)) << TextOfPixels(frame.canvas_pixels);
}

namespace
{
/** A presenter with no GL behind it, to see what interval the shared half asks its back end for: every
    SetSwapInterval is recorded, in the order made. */
class RecordingPresenter final : public reckless::window::SkiaGpuPresenter
{
  public:
    explicit RecordingPresenter(reckless::window::SwapIntervalRequest request) : SkiaGpuPresenter(nullptr, request)
    {
    }

    /** What Present does before it swaps. */
    void Apply()
    {
        ApplySwapInterval();
    }

    std::vector<int> intervals; ///< each interval set, in order.

  private:
    bool MakeCurrent() const noexcept override
    {
        return true;
    }

    sk_sp<SkSurface> BackBuffer(int, int) override
    {
        return nullptr;
    }

    void SwapBuffers() noexcept override
    {
    }

    void SetSwapInterval(int interval) noexcept override
    {
        intervals.push_back(interval);
    }
};
} // namespace

TEST(GpuWindow, ThePresenterAsksForIntervalOneInFullScreenAndZeroWindowed)
{
    using reckless::window::SwapIntervalRequest;
    RecordingPresenter presenter(SwapIntervalRequest::kAuto);
    presenter.Apply();
    EXPECT_TRUE(presenter.intervals.empty()) << "windowed is the 0 the context starts with: nothing to set";
    presenter.SetFullScreen(true);
    presenter.Apply();
    presenter.Apply();
    EXPECT_EQ(presenter.intervals, std::vector<int>({1})) << "set once, when full screen began";
    presenter.SetFullScreen(false);
    presenter.Apply();
    EXPECT_EQ(presenter.intervals, std::vector<int>({1, 0})) << "and back when it ended";
    presenter.SetFullScreen(false);
    presenter.Apply();
    EXPECT_EQ(presenter.intervals.size(), 2u) << "told the same again, nothing set again";
}

TEST(GpuWindow, TheEnvironmentOverridesTheIntervalWhateverTheWindowDoes)
{
    using reckless::window::SwapIntervalRequest;
    RecordingPresenter always_one(SwapIntervalRequest::kEveryBlank);
    always_one.Apply();
    always_one.SetFullScreen(true);
    always_one.Apply();
    always_one.SetFullScreen(false);
    always_one.Apply();
    EXPECT_EQ(always_one.intervals, std::vector<int>({1})) << "1 windowed too, set once";

    RecordingPresenter always_zero(SwapIntervalRequest::kNoWait);
    always_zero.SetFullScreen(true);
    always_zero.Apply();
    EXPECT_TRUE(always_zero.intervals.empty()) << "0 in full screen, which the context already has";
}

TEST(GpuWindow, TheGpuAskedForWithNoBackEndIsAnsweredNotLinked)
{
    GpuDrawingVariable unset("");
    HWND               top = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPEDWINDOW, 0, 0, 240, 160, nullptr, nullptr,
                                             GetModuleHandleW(nullptr), nullptr);
    ASSERT_NE(top, nullptr);
    reckless::view::View root;
    root.SetBounds({240, 160});
    auto child = reckless::window::CreateChildWindow(top, root, 240, 160, 1.0f);
    ASSERT_NE(child, nullptr);
    const DrawingState state = child->SetDrawing({Drawing::kGpu, nullptr});
    EXPECT_EQ(state.drawing, Drawing::kCpuRaster);
    EXPECT_EQ(state.why, DrawingFallback::kNotLinked);
    EXPECT_NE(reckless::window::GpuDrawingBackend(), nullptr) << "where this suite's own back end is Windows'";
    child.reset();
    DestroyWindow(top);
}
#elif defined(__linux__) // macOS's half is test_gpu_window_mac.mm, Objective-C++ to reach the Metal layer
// Linux, on EGL: the known frame drawn on the GPU and read back off the canvas and off the window (XGetImage, against
// a window on the CPU raster read the same way as the control), at other scales and sizes, through a lost GPU and into
// the fallback, back to the CPU raster and to the GPU again, with the environment turning the GPU off, with no back
// end, a popup over a GPU window kept on the CPU raster, and a software GL refused. Each GPU case skips with the
// window's own reason where this machine's EGL will not draw - CI's Xvfb, which has only llvmpipe - unless the run
// says a GPU is there (RECKLESS_REQUIRE_GPU), and then it fails. The software refusal is held everywhere: on CI as it
// is, and on a machine with a GPU with Mesa told to rasterise in software.
#include <dirent.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "LoadedLibrariesLinux.h"
#include "TestHostWindow.h"

#if defined(RECKLESS_GPU_EGL)
#include "include/core/SkBitmap.h"
#include "include/core/SkColor.h"
#include "include/core/SkImage.h"
#include "include/core/SkPaint.h"
#include "include/core/SkRect.h"
#include "include/core/SkSamplingOptions.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"
#include "include/gpu/ganesh/gl/GrGLAssembleInterface.h"
#include "include/gpu/ganesh/gl/GrGLDirectContext.h"
#include "include/gpu/ganesh/gl/GrGLInterface.h"
#endif

// Xlib last: its macros (None, Bool, Status) would reach into the headers above; EGL after it, which its own platform
// header includes only where it is told to.
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#if defined(RECKLESS_GPU_EGL)
#include <EGL/egl.h>
#include <EGL/eglext.h>

#include "GpuPresenterLinux.h"
#endif

namespace
{
/** A host's loop the suite turns by hand: the connection's events and the frame tick, each time it is turned. */
class TurnedLoop final : public reckless::window::RunLoop
{
  public:
    bool WatchFd(int, std::function<void()> ready) override
    {
        ready_ = std::move(ready);
        return true;
    }

    bool StartTimer(int, std::function<void()> tick) override
    {
        tick_ = std::move(tick);
        return true;
    }

    /** The connection's events read and the frame tick run - which paints what was invalidated - once. */
    void Turn()
    {
        if (ready_)
        {
            ready_();
        }
        if (tick_)
        {
            tick_();
        }
    }

  private:
    std::function<void()> ready_; ///< the connection's watch.
    std::function<void()> tick_;  ///< the frame tick.
};

/** An environment variable set for a scope, or taken away for a null value, and put back as it was after. */
class EnvironmentVariable
{
  public:
    /** The variable set.
        @param name   its name
        @param value  its value; null to take it away */
    EnvironmentVariable(const char *name, const char *value) : name_(name)
    {
        if (const char *was = std::getenv(name))
        {
            was_ = was;
        }
        Set(value);
    }

    ~EnvironmentVariable()
    {
        Set(was_ ? was_->c_str() : nullptr);
    }

    EnvironmentVariable(const EnvironmentVariable &)            = delete;
    EnvironmentVariable &operator=(const EnvironmentVariable &) = delete;

  private:
    void Set(const char *value)
    {
        if (value == nullptr)
        {
            unsetenv(name_.c_str());
        }
        else
        {
            setenv(name_.c_str(), value, 1);
        }
    }

    std::string                name_; ///< the variable's name.
    std::optional<std::string> was_;  ///< the value it had, where it had one.
};

/** Whether the run says this machine has a GPU its EGL draws with (RECKLESS_REQUIRE_GPU set, and not to 0): a GPU case
    that would skip then fails, so a hardware run whose GPU cases all skipped does not pass with nothing held.
    @return  true when the GPU is required */
bool GpuRequired()
{
    const char *required = std::getenv("RECKLESS_REQUIRE_GPU");
    return required != nullptr && *required != '\0' && std::string_view(required) != "0";
}

/** Whether the run was started with RECKLESS_GPU_DRAWING=software, which lets a software GL (llvmpipe, under CI's
    Xvfb) be drawn on: read once, as the suite starts, before any case sets the variable for itself.
    @return  true when the run draws on a software GL */
bool IsRunOnSoftwareGl()
{
    static const bool is_software = reckless::window::IsSoftwareGpuDrawingAllowed(
        reckless::core::EnvironmentVariable(reckless::window::kGpuDrawingEnvironmentVariable));
    return is_software;
}

/** The value of RECKLESS_GPU_DRAWING a case that wants the GPU runs under: what turns nothing off, and keeps the
    run's software GL where it asked for one.
    @return  `software` where the run asked for it, else empty (the variable taken away) */
const char *DrawingValueForTheRun()
{
    return IsRunOnSoftwareGl() ? reckless::window::kSoftwareGpuDrawingValue : "";
}

/** How many of this process's threads are a software rasteriser's: Mesa names llvmpipe's "llvmpipe-0" and on, one a
    core. What a GL that was refused before it drew must not have started.
    @return  the count */
int SoftwareRasteriserThreads()
{
    int  count = 0;
    DIR *tasks = opendir("/proc/self/task");
    if (tasks == nullptr)
    {
        return 0;
    }
    while (const dirent *task = readdir(tasks))
    {
        if (task->d_name[0] == '.')
        {
            continue;
        }
        std::ifstream comm(std::string("/proc/self/task/") + task->d_name + "/comm");
        std::string   name;
        std::getline(comm, name);
        if (name.rfind("llvmpipe", 0) == 0 || name.rfind("softpipe", 0) == 0)
        {
            ++count;
        }
    }
    closedir(tasks);
    return count;
}

/** A shown window for a child window to sit in, with a connection of the suite's own to read it back off the server
    by. */
class ShownHost
{
  public:
    /** The window, `width` x `height` pixels, mapped.
        @param width   the width, in pixels
        @param height  the height, in pixels */
    ShownHost(int width, int height) : host_(width, height)
    {
        if (host_.Valid())
        {
            host_.Show(true);
            display_ = XOpenDisplay(nullptr);
            // Mapped once the window manager has put it up: a read of a window that is not viewable is an X error.
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (display_ != nullptr && !IsShown() && std::chrono::steady_clock::now() < until)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
    }

    ~ShownHost()
    {
        if (display_ != nullptr)
        {
            XCloseDisplay(display_);
        }
    }

    ShownHost(const ShownHost &)            = delete;
    ShownHost &operator=(const ShownHost &) = delete;

    /** @return whether there is a window and a connection to read it by */
    bool Valid() const noexcept
    {
        return host_.Valid() && display_ != nullptr;
    }

    /** @return the window's handle, for CreateChildWindow */
    void *Parent() const noexcept
    {
        return host_.Parent();
    }

    /** The middle of each quarter of the child window in this one, `width` x `height` of its pixels, as the server
        holds them: XGetImage of the child, which on a compositing desktop is its own pixmap - what an EGL swap
        presented into - and on Xvfb the screen's. Empty where there is no child yet or the read fails.
        @param width   the child's width to read the quarters of, in pixels
        @param height  its height, in pixels
        @return        the four pixels, 0x00RRGGBB */
    std::optional<std::vector<std::uint32_t>> Quarters(int width, int height) const
    {
        XImage *image = ChildImage(width, height);
        if (image == nullptr)
        {
            return std::nullopt;
        }
        std::vector<std::uint32_t> quarters(4, 0u);
        for (int quarter = 0; quarter < 4; ++quarter)
        {
            quarters[static_cast<std::size_t>(quarter)] = static_cast<std::uint32_t>(
                XGetPixel(image, (quarter % 2) * width / 2 + width / 4, (quarter / 2) * height / 2 + height / 4) &
                0xFFFFFFu);
        }
        XDestroyImage(image);
        return quarters;
    }

    /** Every pixel of the child window in this one, `width` x `height`, as the server holds them (Quarters says
        what that is), row after row: what a present put on the window, whole, so a part of it left stale is read.
        @param width   the child's width, in pixels
        @param height  its height, in pixels
        @return        the pixels, 0x00RRGGBB; empty where there is no child yet or the read fails */
    std::vector<std::uint32_t> Whole(int width, int height) const
    {
        XImage *image = ChildImage(width, height);
        if (image == nullptr)
        {
            return {};
        }
        std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0u);
        for (int y = 0; y < height; ++y)
        {
            for (int x = 0; x < width; ++x)
            {
                pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x)] =
                    static_cast<std::uint32_t>(XGetPixel(image, x, y) & 0xFFFFFFu);
            }
        }
        XDestroyImage(image);
        return pixels;
    }

  private:
    /** The child window's pixels read off the server, `width` x `height` from its top left.
        @param width   the width, in pixels
        @param height  the height, in pixels
        @return        the image, the caller's to destroy; null where there is no child yet or the read fails */
    XImage *ChildImage(int width, int height) const
    {
        ::Window   root = 0, parent = 0, *children = nullptr;
        unsigned   count = 0;
        const auto host  = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(host_.Parent()));
        if (XQueryTree(display_, host, &root, &parent, &children, &count) == 0 || count == 0)
        {
            return nullptr;
        }
        const ::Window child = children[count - 1];
        XFree(children);
        // A window off the screen, or one the server will not read, is an X error, which Xlib's own handler would end
        // the suite for: it is no read instead.
        XSync(display_, False);
        XErrorHandler const was = XSetErrorHandler(IgnoreXErrors);
        XImage *image = XGetImage(display_, child, 0, 0, static_cast<unsigned>(width), static_cast<unsigned>(height),
                                  AllPlanes, ZPixmap);
        XSync(display_, False);
        XSetErrorHandler(was);
        return image;
    }

    /** An X error passed over, for a read that may be refused.
        @return  zero, always */
    static int IgnoreXErrors(Display *, XErrorEvent *)
    {
        return 0;
    }

    /** @return whether the window is mapped with every window above it mapped */
    bool IsShown() const
    {
        XWindowAttributes attributes{};
        const auto        window = static_cast<::Window>(reinterpret_cast<std::uintptr_t>(host_.Parent()));
        return XGetWindowAttributes(display_, window, &attributes) != 0 && attributes.map_state == IsViewable;
    }

    reckless::test::TestHostWindow host_;             ///< the window.
    Display                       *display_{nullptr}; ///< the suite's own connection, for reading the window back.
};

/** The loop turned for `milliseconds`, or until `is_done` says so, a few milliseconds apart: the child's connection is
    its own, so what it asked of the server is waited for.
    @param loop          the window's loop
    @param milliseconds  the most to turn it for
    @param is_done       asked after each turn; empty to turn it for the whole time */
void Turn(TurnedLoop &loop, int milliseconds, const std::function<bool()> &is_done = {})
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (std::chrono::steady_clock::now() < until)
    {
        loop.Turn();
        if (is_done && is_done())
        {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
}

/** The child's quarters read off the server until they are the known frame or two seconds have gone, the frame drawn
    again before each read, as a swap may reach the server a frame after it was asked for.
    @param host    the window the child is in
    @param loop    the child's loop
    @param frame   the frame drawn
    @param width   the child's width, in pixels
    @param height  its height, in pixels
    @return        the last quarters read; empty where none could be */
std::optional<std::vector<std::uint32_t>> QuartersOnScreen(const ShownHost &host, TurnedLoop &loop, KnownFrame &frame,
                                                           int width, int height)
{
    std::optional<std::vector<std::uint32_t>> read;
    const auto                                until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < until && !(read && AreTheKnownFrame(read->data())))
    {
        frame.Repaint();
        Turn(loop, 30);
        read = host.Quarters(width, height);
    }
    return read;
}

/** A child window on its own turned loop, in a shown host. */
struct GpuChild
{
    /** The host, the frame and the child window on it, `width` x `height` design pixels at `scale`, in a host of
        `host_width` x `host_height`.
        @param width        the frame's width
        @param height       its height
        @param host_width   the host's width, in pixels
        @param host_height  its height, in pixels */
    GpuChild(int width, int height, int host_width, int host_height) : host(host_width, host_height)
    {
        frame.SetBounds({width, height});
        if (host.Valid())
        {
            auto made = std::make_unique<TurnedLoop>();
            loop      = made.get();
            child     = reckless::window::CreateChildWindow(host.Parent(), frame, width, height, 1.0f, std::move(made));
        }
    }

    ~GpuChild()
    {
        child.reset(); // before the window it sits in
    }

    GpuChild(const GpuChild &)            = delete;
    GpuChild &operator=(const GpuChild &) = delete;

    ShownHost                                      host;          ///< the shown window.
    KnownFrame                                     frame;         ///< the frame drawn.
    TurnedLoop                                    *loop{nullptr}; ///< the child's loop, owned by the child.
    std::unique_ptr<reckless::window::ChildWindow> child;         ///< the child window; null where none was made.
};

/** A frame with what a real window draws and the known frame does not: antialiased edges (an ellipse, a rotated rounded
    rectangle, a curved stroke, diagonal lines), a gradient, a clip, a layer drawn at partial opacity, and text. Painted
    on the GPU it reads its whole canvas back, to be held against the same painting on the CPU raster. */
class RichFrame final : public reckless::view::View
{
  public:
    void Paint(reckless::gfx::Canvas &canvas) override
    {
        Draw(canvas);
        ++paints;
        auto *skia_canvas = dynamic_cast<reckless::gfx::SkiaCanvas *>(&canvas);
        if (skia_canvas == nullptr)
        {
            return;
        }
        SkCanvas &sk = skia_canvas->skia();
        is_on_gpu    = sk.recordingContext() != nullptr;
        pixels       = ReadPixels(sk, width(), height());
    }

    /** The frame's drawing, on any canvas.
        @param canvas  the canvas to draw on */
    void Draw(reckless::gfx::Canvas &canvas)
    {
        using namespace reckless::gfx;
        const float w = static_cast<float>(width());
        const float h = static_cast<float>(height());
        canvas.FillAll(Color::FromRgb(24, 26, 32));
        canvas.SetGradient({Color::FromRgb(250, 190, 40), {0.0f, 0.0f}, Color::FromRgb(40, 80, 200), {w, h * 0.5f}});
        canvas.FillRoundedRect({12.0f, 12.0f, w * 0.45f, h * 0.35f}, 14.0f);
        canvas.SetGradient({Color::FromRgb(255, 255, 255),
                            {w * 0.75f, h * 0.2f},
                            Color::FromRgb(20, 120, 60),
                            {w * 0.95f, h * 0.2f},
                            true});
        canvas.FillEllipse({w * 0.55f, 14.0f, w * 0.4f, h * 0.3f});
        canvas.SetColor(Color::FromRgb(230, 60, 90));
        canvas.Save();
        canvas.AddTransform(Affine::Rotation(0.35f, 0.0f, 0.0f).Translated(w * 0.3f, h * 0.62f));
        canvas.FillRoundedRect({-60.0f, -30.0f, 120.0f, 60.0f}, 10.0f);
        canvas.Restore();
        Path curve;
        curve.MoveTo(w * 0.5f, h * 0.55f);
        curve.CubicTo(w * 0.6f, h * 0.3f, w * 0.8f, h * 0.9f, w * 0.95f, h * 0.6f);
        canvas.SetColor(Color::FromRgb(240, 240, 240));
        canvas.StrokePath(curve, Stroke(3.5f, Stroke::Join::kCurved, Stroke::Cap::kRounded));
        canvas.SetColor(Color::FromRgb(120, 200, 255));
        canvas.DrawLine({8.0f, h - 8.0f}, {w - 8.0f, h * 0.45f}, 1.5f);
        canvas.DrawEllipse({w * 0.1f, h * 0.55f, 50.0f, 50.0f}, 2.0f);
        canvas.Save();
        canvas.ClipToRect(RectI{static_cast<int>(w * 0.6f), static_cast<int>(h * 0.7f), static_cast<int>(w * 0.35f),
                                static_cast<int>(h * 0.25f)});
        canvas.SetColor(Color::FromRgb(250, 250, 120));
        canvas.FillEllipse({w * 0.55f, h * 0.65f, w * 0.3f, h * 0.4f});
        canvas.Restore();
        canvas.BeginTransparencyLayer(0.5f);
        canvas.SetColor(Color::FromRgb(255, 255, 255));
        canvas.FillRect(RectF{w * 0.05f, h * 0.88f, w * 0.4f, h * 0.1f});
        canvas.SetColor(Color::FromRgb(255, 0, 0));
        canvas.FillRect(RectF{w * 0.25f, h * 0.84f, w * 0.1f, h * 0.14f});
        canvas.EndTransparencyLayer();
        canvas.SetColor(Color::FromRgb(245, 245, 245));
        canvas.SetFont(reckless::gfx::Font(18.0f));
        canvas.DrawText("Reckless 1234 gpu window", {16.0f, h * 0.4f, w * 0.5f, 26.0f}, Justify::kLeft);
        reckless::gfx::Font bold(11.0f);
        bold.bold = true;
        canvas.SetFont(bold);
        canvas.DrawText("small bold text, edges and all", {16.0f, h * 0.4f + 28.0f, w * 0.5f, 18.0f}, Justify::kLeft);
    }

    /** The canvas's pixels, 0xAARRGGBB premultiplied, row after row.
        @param sk      the canvas
        @param width   its width, in pixels
        @param height  its height, in pixels
        @return        the pixels; empty where they could not be read */
    static std::vector<std::uint32_t> ReadPixels(SkCanvas &sk, int width, int height)
    {
        std::vector<std::uint32_t> read(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 0u);
        const SkImageInfo          info = SkImageInfo::Make(width, height, kBGRA_8888_SkColorType, kPremul_SkAlphaType);
        if (!sk.readPixels(info, read.data(), static_cast<std::size_t>(width) * 4u, 0, 0))
        {
            read.clear();
        }
        return read;
    }

    /** This frame painted on the CPU raster, the reference.
        @return  its pixels, or empty where no raster surface could be made */
    std::vector<std::uint32_t> OnTheCpuRaster()
    {
        const SkImageInfo info    = SkImageInfo::Make(width(), height(), kBGRA_8888_SkColorType, kPremul_SkAlphaType);
        sk_sp<SkSurface>  surface = SkSurfaces::Raster(info);
        if (!surface)
        {
            return {};
        }
        reckless::gfx::SkiaCanvas canvas(*surface->getCanvas());
        Draw(canvas);
        return ReadPixels(*surface->getCanvas(), width(), height());
    }

    int                        paints{0};        ///< how many times it has been painted.
    bool                       is_on_gpu{false}; ///< the last paint's canvas had a GPU context.
    std::vector<std::uint32_t> pixels;           ///< the last paint's canvas, read back whole.
};

/** A child window on its own turned loop, in a shown host, with the rich frame in it. */
struct RichChild
{
    /** @param width   the frame's width and the host's, in pixels
        @param height  the frame's height and the host's */
    RichChild(int width, int height) : host(width, height)
    {
        frame.SetBounds({width, height});
        if (host.Valid())
        {
            auto made = std::make_unique<TurnedLoop>();
            loop      = made.get();
            child     = reckless::window::CreateChildWindow(host.Parent(), frame, width, height, 1.0f, std::move(made));
        }
    }

    ~RichChild()
    {
        child.reset(); // before the window it sits in
    }

    RichChild(const RichChild &)            = delete;
    RichChild &operator=(const RichChild &) = delete;

    ShownHost                                      host;          ///< the shown window.
    RichFrame                                      frame;         ///< the frame drawn.
    TurnedLoop                                    *loop{nullptr}; ///< the child's loop, owned by the child.
    std::unique_ptr<reckless::window::ChildWindow> child;         ///< the child window; null where none was made.
};

/** A frame of still bands - so a part copied from the wrong place, or the wrong way up, shows - and one square that
    moves a frame at a time, its color changing as it goes: the playhead's case, a small part of the window changed
    each frame and the rest left as it was. */
class MovingSquareFrame final : public reckless::view::View
{
  public:
    static constexpr int kSide = 40; ///< the square's side, more than a block of the tolerance's (PixelTolerance.h).

    void Paint(reckless::gfx::Canvas &canvas) override
    {
        Draw(canvas);
        ++paints;
    }

    /** The frame's drawing, on any canvas.
        @param canvas  the canvas to draw on */
    void Draw(reckless::gfx::Canvas &canvas) const
    {
        using reckless::gfx::Color;
        canvas.FillAll(Color::FromRgb(24, 26, 32));
        for (int band = 0; band * 24 < height(); ++band)
        {
            canvas.SetColor(band % 2 == 0 ? Color::FromRgb(70, 90, 120) : Color::FromRgb(140, 60, 40));
            canvas.FillRect(reckless::gfx::RectI{0, band * 24, width(), 12});
        }
        canvas.SetColor(square_color);
        canvas.FillRect(square);
    }

    /** The square moved to `to` and painted `color`: its old place and its new one asked to be painted again, and
        nothing else.
        @param to     the square's new place
        @param color  its new color */
    void MoveSquare(reckless::gfx::RectI to, reckless::gfx::Color color)
    {
        const reckless::gfx::RectI from = square;
        square                          = to;
        square_color                    = color;
        Repaint(from);
        Repaint(to);
    }

    /** This frame painted on the CPU raster, the reference.
        @return  its pixels, 0xAARRGGBB premultiplied, or empty where no raster surface could be made */
    std::vector<std::uint32_t> OnTheCpuRaster() const
    {
        const SkImageInfo info    = SkImageInfo::Make(width(), height(), kBGRA_8888_SkColorType, kPremul_SkAlphaType);
        sk_sp<SkSurface>  surface = SkSurfaces::Raster(info);
        if (!surface)
        {
            return {};
        }
        reckless::gfx::SkiaCanvas canvas(*surface->getCanvas());
        Draw(canvas);
        std::vector<std::uint32_t> read(static_cast<std::size_t>(width()) * static_cast<std::size_t>(height()), 0u);
        if (!surface->getCanvas()->readPixels(info, read.data(), static_cast<std::size_t>(width()) * 4u, 0, 0))
        {
            read.clear();
        }
        return read;
    }

    reckless::gfx::RectI square{8, 8, kSide, kSide};                                 ///< where the square is.
    reckless::gfx::Color square_color{reckless::gfx::Color::FromRgb(250, 250, 250)}; ///< its color.
    int                  paints{0}; ///< how many times the frame has been painted.
};

/** A child window on its own turned loop, in a shown host, with the moving square in it. */
struct MovingSquareChild
{
    /** @param width   the frame's width and the host's, in pixels
        @param height  the frame's height and the host's */
    MovingSquareChild(int width, int height) : host(width, height)
    {
        frame.SetBounds({width, height});
        if (host.Valid())
        {
            auto made = std::make_unique<TurnedLoop>();
            loop      = made.get();
            child     = reckless::window::CreateChildWindow(host.Parent(), frame, width, height, 1.0f, std::move(made));
        }
    }

    ~MovingSquareChild()
    {
        child.reset(); // before the window it sits in
    }

    MovingSquareChild(const MovingSquareChild &)            = delete;
    MovingSquareChild &operator=(const MovingSquareChild &) = delete;

    ShownHost                                      host;          ///< the shown window.
    MovingSquareFrame                              frame;         ///< the frame drawn.
    TurnedLoop                                    *loop{nullptr}; ///< the child's loop, owned by the child.
    std::unique_ptr<reckless::window::ChildWindow> child;         ///< the child window; null where none was made.
};

/** The whole child window read off the server until it is the CPU raster's picture of the frame within the tolerance,
    or a second has gone: a swap may reach the server a little after the present that asked for it. Nothing is drawn
    meanwhile, so a part left stale stays stale, and the last read's difference says so.
    @param made  the child and its host
    @param what  what is being held, for the log
    @return      the last read's difference from the CPU raster; a largest difference of 256 where nothing was read */
reckless::test::PixelDifference WholeWindowAgainstTheCpuRaster(const MovingSquareChild &made, const char *what)
{
    const int                        width     = made.frame.width();
    const int                        height    = made.frame.height();
    const std::vector<std::uint32_t> reference = made.frame.OnTheCpuRaster();
    reckless::test::PixelDifference  difference;
    difference.largest_difference = 256;
    const auto until              = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    do
    {
        const std::vector<std::uint32_t> read = made.host.Whole(width, height);
        if (read.size() == reference.size() && !read.empty())
        {
            difference = reckless::test::MeasuredDifference(read.data(), reference.data(), width, height);
            if (difference.IsWithinTolerance())
            {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (std::chrono::steady_clock::now() < until);
    std::printf("[ gpu window ] %s: the window against the CPU raster, %.4f %% of pixels over %d levels, worst block "
                "mean %.3f levels, largest difference %d levels\n",
                what, difference.share_over_levels * 100.0, reckless::test::kPixelLevelsAllowed,
                difference.worst_block_mean, difference.largest_difference);
    return difference;
}

/** Where the square goes, frame after frame: along the top edge, down the right, along the bottom and through the
    middle - the top and bottom rows each reached, where a change named the wrong way up is a part not put on the
    window - each place far enough from the last that the window keeps the two as rectangles of their own
    (DirtyRegion::kJoinSlack), so the old place is a change of its own to hand over.
    @param width   the frame's width, 480 or more
    @param height  its height, 360 or more
    @return        the places */
std::vector<reckless::gfx::RectI> PlacesOfTheSquare(int width, int height)
{
    constexpr int                     side = MovingSquareFrame::kSide;
    std::vector<reckless::gfx::RectI> places;
    for (const auto &[x, y] : std::vector<std::pair<int, int>>{{width * 5 / 12, 0},
                                                               {width - side, 0},
                                                               {width - side, height / 2 - side / 2},
                                                               {width - side, height - side},
                                                               {width * 5 / 12, height - side},
                                                               {0, height - side},
                                                               {width / 2 - side / 2, height / 2 - side / 2},
                                                               {0, 0},
                                                               {width * 5 / 8, height / 4},
                                                               {width / 12, height * 3 / 4 - side}})
    {
        places.push_back(reckless::gfx::RectI{x, y, side, side});
    }
    return places;
}

/** A color for each frame of the square's, each unlike the bands and the last.
    @param frame  the frame's number
    @return       the color */
reckless::gfx::Color ColorOfTheSquare(std::size_t frame)
{
    static const reckless::gfx::Color colors[] = {reckless::gfx::Color::FromRgb(250, 250, 250),
                                                  reckless::gfx::Color::FromRgb(30, 220, 90),
                                                  reckless::gfx::Color::FromRgb(250, 220, 30)};
    return colors[frame % 3];
}

/** Whether a window could be made at all, failing where the run promised one (RECKLESS_REQUIRE_WINDOW).
    @param made  the child and its host
    @return      true to go on; false where the case is to skip */
bool HasAWindow(const GpuChild &made)
{
    if (!made.host.Valid())
    {
        EXPECT_FALSE(reckless::test::WindowRequired()) << "a window is required and none was made";
        return false;
    }
    EXPECT_NE(made.child, nullptr);
    return made.child != nullptr;
}

/** The known frame drawn in a shown window on the CPU raster, and whether the server gave it back: the control that
    says whether a window's pixels can be read off this display at all.
    @return  true when the display gives a window's pixels back */
bool CanTheScreenBeRead()
{
    constexpr int kSize = 160;
    GpuChild      made(kSize, kSize, kSize, kSize);
    if (made.child == nullptr)
    {
        return false;
    }
    Turn(*made.loop, 1500, [&] { return made.frame.paints > 0; });
    const auto quarters = QuartersOnScreen(made.host, *made.loop, made.frame, kSize, kSize);
    std::printf("[ gpu window ] the control, on the CPU raster: %d paints, %s read back\n", made.frame.paints,
                quarters ? TextOfPixels(quarters->data()).c_str() : "nothing");
    return made.frame.paints > 0 && quarters && AreTheKnownFrame(quarters->data());
}

/** The known frame as the server holds the child's pixels, checked.
    @param made    the child and its host
    @param width   the child's width, in pixels
    @param height  its height, in pixels
    @param what    what is being held, for the log and a failure's message */
void HoldsTheKnownFrameOnScreen(GpuChild &made, int width, int height, const char *what)
{
    const auto quarters = QuartersOnScreen(made.host, *made.loop, made.frame, width, height);
    std::printf("[ gpu window ] %s: %s read back\n", what,
                quarters ? TextOfPixels(quarters->data()).c_str() : "nothing");
    ASSERT_TRUE(quarters.has_value()) << what << ": the server gave nothing back, though the control's read";
    EXPECT_TRUE(AreTheKnownFrame(quarters->data())) << what << ": " << TextOfPixels(quarters->data());
}

/** The GPU asked for, and whether the case goes on: true on the GPU; false, the reason said, where it fell back - a
    failure where the run requires a GPU, a skip for the caller to make otherwise.
    @param made   the child
    @param state  set to what the window answered
    @return       true when the window draws on the GPU */
bool AskedForTheGpu(GpuChild &made, DrawingState &state)
{
    state = made.child->SetDrawing(reckless::window::GpuDrawingRequest());
    std::printf("[ gpu window ] asked for the GPU: %s\n", Described(state).c_str());
    std::fflush(stdout);
    if (state.drawing != Drawing::kGpu)
    {
        EXPECT_NE(state.why, DrawingFallback::kNone);
        EXPECT_NE(state.why, DrawingFallback::kNotAsked) << "it was asked, so it says why it did not";
        EXPECT_FALSE(GpuRequired()) << "the run requires a GPU (RECKLESS_REQUIRE_GPU), and the window fell back: "
                                    << Described(state);
        return false;
    }
    return true;
}
} // namespace

#define RECKLESS_SKIP_WITHOUT_THE_GPU(made, state)                                                \
    if (!AskedForTheGpu(made, state))                                                             \
    {                                                                                             \
        GTEST_SKIP() << "no GPU to draw on here: " << reckless::window::TextOf(state.why) << " (" \
                     << (state.renderer.empty() ? "no GL context" : state.renderer) << ")";       \
    }

TEST(GpuWindow, DrawsAKnownFrameOnTheGpuThatTheCanvasAndTheWindowBothGiveBack)
{
    GpuDrawingVariable asked(DrawingValueForTheRun());
    constexpr int      kWidth  = 240;
    constexpr int      kHeight = 160;
    GpuChild           made(kWidth, kHeight, kWidth, kHeight);
    if (!HasAWindow(made))
    {
        GTEST_SKIP() << "no display";
    }
    DrawingState state;
    RECKLESS_SKIP_WITHOUT_THE_GPU(made, state);
    EXPECT_EQ(made.child->DrawingNow().drawing, Drawing::kGpu) << "and says the same when asked again";
    EXPECT_EQ(state.why, DrawingFallback::kNone);
    EXPECT_FALSE(state.renderer.empty()) << "the GL is named, for a product's log";
    if (!IsRunOnSoftwareGl())
    {
        EXPECT_FALSE(reckless::window::IsSoftwareRenderer(state.renderer.c_str())) << state.renderer;
    }

    Turn(*made.loop, 1500, [&] { return made.frame.paints > 0; });
    ASSERT_GT(made.frame.paints, 0) << "a window on the GPU is painted";
    EXPECT_TRUE(made.frame.is_on_gpu) << "its canvas has a GPU context, which is how a view asks";
    EXPECT_FALSE(made.frame.has_pixels_in_memory) << "and gives no pixels to be written by hand";
    EXPECT_TRUE(AreTheKnownFrame(made.frame.canvas_pixels))
        << "the canvas gives back what was drawn on it: " << TextOfPixels(made.frame.canvas_pixels);
    if (!CanTheScreenBeRead())
    {
        GTEST_SKIP() << "the display gives back no window's pixels - the control on the CPU raster read nothing or "
                        "read wrong - so what the swap presented is not held";
    }
    // The swap put the frame on the window, the right way up: GL's bottom-left origin turned over.
    HoldsTheKnownFrameOnScreen(made, kWidth, kHeight, "on the GPU");
    EXPECT_EQ(made.child->DrawingNow().drawing, Drawing::kGpu);
}

TEST(GpuWindow, AScaleAndASizeChangeRebuildTheSurfaceAndItGoesOnDrawing)
{
    GpuDrawingVariable asked(DrawingValueForTheRun());
    constexpr int      kWidth  = 200;
    constexpr int      kHeight = 120;
    GpuChild           made(kWidth, kHeight, kWidth * 2, kHeight * 2);
    if (!HasAWindow(made))
    {
        GTEST_SKIP() << "no display";
    }
    DrawingState state;
    RECKLESS_SKIP_WITHOUT_THE_GPU(made, state);
    Turn(*made.loop, 1500, [&] { return made.frame.paints > 0; });
    // A change of the desktop's scale reaches the window as a new scale, full screen and a resize as a new size of the
    // root at the same scale (app/AppRun.cpp): both come here as SetScale.
    for (const auto &[scale, width, height] : {std::tuple{2.0f, kWidth, kHeight}, std::tuple{1.0f, kWidth * 2, kHeight},
                                               std::tuple{1.5f, kWidth, kHeight * 2 / 3}})
    {
        made.frame.SetBounds({width, height});
        const int painted = made.frame.paints;
        made.child->SetScale(scale);
        Turn(*made.loop, 1500, [&] { return made.frame.paints > painted; });
        ASSERT_GT(made.frame.paints, painted) << "the window is drawn again at " << scale;
        EXPECT_EQ(made.child->DrawingNow().drawing, Drawing::kGpu) << "and is still on the GPU at " << scale;
        EXPECT_TRUE(made.frame.is_on_gpu);
        EXPECT_TRUE(AreTheKnownFrame(made.frame.canvas_pixels))
            << "at " << scale << ", " << width << " x " << height << ": " << TextOfPixels(made.frame.canvas_pixels);
    }
    if (CanTheScreenBeRead())
    {
        // The window surface follows the X window's size, which the server may give a frame late: what is held is
        // that the frame lands where it should once it has.
        HoldsTheKnownFrameOnScreen(made, static_cast<int>(std::lround(made.frame.width() * 1.5f)),
                                   static_cast<int>(std::lround(made.frame.height() * 1.5f)), "on the GPU at 1.5");
    }
}

TEST(GpuWindow, ALostGpuIsMadeAgainAndOneLostTooOftenIsGivenUpForTheCpuRaster)
{
    GpuDrawingVariable asked(DrawingValueForTheRun());
    constexpr int      kSize = 160;
    GpuChild           made(kSize, kSize, kSize, kSize);
    if (!HasAWindow(made))
    {
        GTEST_SKIP() << "no display";
    }
    DrawingState state;
    RECKLESS_SKIP_WITHOUT_THE_GPU(made, state);
    KnownFrame &frame = made.frame;
    Turn(*made.loop, 1500, [&] { return frame.paints > 0; });
    ASSERT_GT(frame.paints, 0);

    // Lost once: made again, and the frame drawn again on the new context.
    frame.losses_to_cause = 1;
    frame.Repaint();
    Turn(*made.loop, 1500, [&] { return frame.losses_to_cause == 0 && made.child->DrawingNow().contexts_lost == 1; });
    const int painted_after_one = frame.paints;
    Turn(*made.loop, 1500, [&] { return frame.paints > painted_after_one; });
    DrawingState now = made.child->DrawingNow();
    std::printf("[ gpu window ] lost once: %s\n", Described(now).c_str());
    EXPECT_EQ(now.contexts_lost, 1);
    EXPECT_EQ(now.drawing, Drawing::kGpu) << "a GPU lost once is made again";
    EXPECT_EQ(now.why, DrawingFallback::kNone);
    EXPECT_TRUE(frame.is_on_gpu);
    EXPECT_TRUE(AreTheKnownFrame(frame.canvas_pixels)) << TextOfPixels(frame.canvas_pixels);

    // Lost until it is given up: the CPU raster, said, and the frame drawn on it.
    frame.losses_to_cause = reckless::window::kMostGpuContextsLost;
    for (int loss = 0; loss < reckless::window::kMostGpuContextsLost; ++loss)
    {
        const int lost_before = made.child->DrawingNow().contexts_lost;
        frame.Repaint();
        Turn(*made.loop, 1500, [&] { return made.child->DrawingNow().contexts_lost > lost_before; });
    }
    const int painted_after_all = frame.paints;
    frame.Repaint();
    Turn(*made.loop, 1500, [&] { return frame.paints > painted_after_all; });
    now = made.child->DrawingNow();
    std::printf("[ gpu window ] lost %d times: %s\n", now.contexts_lost, Described(now).c_str());
    EXPECT_EQ(now.contexts_lost, reckless::window::kMostGpuContextsLost + 1);
    EXPECT_EQ(now.drawing, Drawing::kCpuRaster) << "a GPU lost too often is given up";
    EXPECT_EQ(now.why, DrawingFallback::kContextLostTooOften);
    EXPECT_FALSE(frame.is_on_gpu) << "and the views are drawn on the CPU raster";
    EXPECT_TRUE(frame.has_pixels_in_memory) << "whose pixels a view may write by hand again";
    EXPECT_TRUE(AreTheKnownFrame(frame.canvas_pixels)) << TextOfPixels(frame.canvas_pixels);
    if (CanTheScreenBeRead())
    {
        HoldsTheKnownFrameOnScreen(made, kSize, kSize, "the CPU raster through XPutImage on a window that had EGL's");
    }
}

TEST(GpuWindow, AWindowAskedBackToTheCpuRasterDrawsThereAgain)
{
    GpuDrawingVariable asked(DrawingValueForTheRun());
    constexpr int      kSize = 160;
    GpuChild           made(kSize, kSize, kSize, kSize);
    if (!HasAWindow(made))
    {
        GTEST_SKIP() << "no display";
    }
    DrawingState state;
    RECKLESS_SKIP_WITHOUT_THE_GPU(made, state);
    KnownFrame &frame = made.frame;
    Turn(*made.loop, 1500, [&] { return frame.paints > 0; });
    const DrawingState back = made.child->SetDrawing({});
    EXPECT_EQ(back.drawing, Drawing::kCpuRaster);
    EXPECT_EQ(back.why, DrawingFallback::kNotAsked) << "a default request is the CPU raster, not asked for the GPU";
    const int painted = frame.paints;
    Turn(*made.loop, 1500, [&] { return frame.paints > painted; });
    EXPECT_GT(frame.paints, painted) << "the whole window drawn again on the CPU raster";
    EXPECT_FALSE(frame.is_on_gpu);
    EXPECT_TRUE(frame.has_pixels_in_memory);
    EXPECT_TRUE(AreTheKnownFrame(frame.canvas_pixels)) << TextOfPixels(frame.canvas_pixels);
    // And to the GPU again, on a window surface made again on the same window.
    EXPECT_EQ(made.child->SetDrawing(reckless::window::GpuDrawingRequest()).drawing, Drawing::kGpu);
    const int painted_again = frame.paints;
    Turn(*made.loop, 1500, [&] { return frame.paints > painted_again; });
    EXPECT_TRUE(frame.is_on_gpu);
    EXPECT_TRUE(AreTheKnownFrame(frame.canvas_pixels)) << TextOfPixels(frame.canvas_pixels);
}

TEST(GpuWindow, APopupOverAWindowOnTheGpuStaysOnTheCpuRaster)
{
    GpuDrawingVariable asked(DrawingValueForTheRun());
    constexpr int      kSize = 160;
    GpuChild           made(kSize, kSize, kSize, kSize);
    if (!HasAWindow(made))
    {
        GTEST_SKIP() << "no display";
    }
    DrawingState state;
    RECKLESS_SKIP_WITHOUT_THE_GPU(made, state);
    Turn(*made.loop, 1500, [&] { return made.frame.paints > 0; });
    KnownFrame menu;
    menu.SetBounds({60, 40});
    auto popup = made.frame.OpenPopup(menu, {10, 10}, [](reckless::gfx::PointI) {}, false);
    ASSERT_NE(popup, nullptr);
    Turn(*made.loop, 1500, [&] { return menu.paints > 0; });
    ASSERT_GT(menu.paints, 0) << "the popup is painted";
    EXPECT_FALSE(menu.is_on_gpu) << "on the CPU raster: a popup is never asked for the GPU";
    EXPECT_TRUE(menu.has_pixels_in_memory);
    EXPECT_TRUE(AreTheKnownFrame(menu.canvas_pixels)) << TextOfPixels(menu.canvas_pixels);
    EXPECT_EQ(made.child->DrawingNow().drawing, Drawing::kGpu) << "while the window it is over stays on the GPU";
    popup.reset();
}

TEST(GpuWindow, ARichFrameDrawnOnTheGpuIsTheCpuRastersWithinTheTolerance)
{
    // What the known frame cannot say: that Ganesh draws edges, gradients, clips, layers and text as the CPU raster
    // does, to a tolerance that passes antialiasing and fails a missing or misplaced view
    // (skia/tests/PixelTolerance.h).
    GpuDrawingVariable asked(DrawingValueForTheRun());
    constexpr int      kWidth  = 480;
    constexpr int      kHeight = 320;
    RichChild          made(kWidth, kHeight);
    if (!made.host.Valid() || made.child == nullptr)
    {
        EXPECT_FALSE(reckless::test::WindowRequired()) << "a window is required and none was made";
        GTEST_SKIP() << "no display";
    }
    const DrawingState state = made.child->SetDrawing(reckless::window::GpuDrawingRequest());
    std::printf("[ gpu window ] asked for the GPU: %s\n", Described(state).c_str());
    if (state.drawing != Drawing::kGpu)
    {
        EXPECT_FALSE(GpuRequired()) << "the run requires a GPU (RECKLESS_REQUIRE_GPU), and the window fell back: "
                                    << Described(state);
        GTEST_SKIP() << "no GPU to draw on here: " << reckless::window::TextOf(state.why);
    }
    Turn(*made.loop, 1500, [&] { return made.frame.paints > 0; });
    ASSERT_GT(made.frame.paints, 0);
    ASSERT_TRUE(made.frame.is_on_gpu);
    const std::vector<std::uint32_t> reference = made.frame.OnTheCpuRaster();
    ASSERT_EQ(reference.size(), made.frame.pixels.size()) << "both pictures were read back, whole";
    ASSERT_FALSE(reference.empty());
    const reckless::test::PixelDifference difference =
        reckless::test::MeasuredDifference(made.frame.pixels.data(), reference.data(), kWidth, kHeight);
    std::printf("[ gpu window ] %s against the CPU raster: %.4f %% of pixels over %d levels (at most %.1f %%), "
                "worst %dx%d block mean %.3f levels (at most %.1f), largest difference %d levels\n",
                state.renderer.c_str(), difference.share_over_levels * 100.0, reckless::test::kPixelLevelsAllowed,
                reckless::test::kShareOfPixelsAllowed * 100.0, reckless::test::kBlockSide, reckless::test::kBlockSide,
                difference.worst_block_mean, reckless::test::kBlockMeanAllowed, difference.largest_difference);
    EXPECT_LE(difference.share_over_levels, reckless::test::kShareOfPixelsAllowed);
    EXPECT_LE(difference.worst_block_mean, reckless::test::kBlockMeanAllowed);
}

TEST(GpuWindow, ASquareMovedFrameByFrameIsPresentedAloneAndTheWholeWindowIsTheCpuRastersAfterEachFrame)
{
    // The partial present end to end (window/PartialPresent.h): the window hands the presenter the rectangles it
    // painted, the presenter copies them and swaps with them as the damage, and after every frame the whole window,
    // read back off the server, is the CPU raster's picture of the same frame - so a part of the change the window
    // did not hand over, which the back buffer then still holds from before, fails it. What it cannot reach on
    // llvmpipe under Xvfb (Mesa 25.2.8): a back buffer older than the frame shown last, since llvmpipe's age is
    // always 1 - EveryBackBufferAgeIsBroughtUpToTheFrameWithNoStalePart holds those - and the damage's way up, since
    // its swap puts the whole buffer whatever damage it is told - PartialPresent's own suite holds that.
    GpuDrawingVariable asked(DrawingValueForTheRun());
    constexpr int      kWidth  = 480;
    constexpr int      kHeight = 360;
    MovingSquareChild  made(kWidth, kHeight);
    if (!made.host.Valid() || made.child == nullptr)
    {
        EXPECT_FALSE(reckless::test::WindowRequired()) << "a window is required and none was made";
        GTEST_SKIP() << "no display";
    }
    made.child->SetRedraw(reckless::window::RedrawRequest{reckless::window::Redraw::kRectangles});
    const DrawingState state = made.child->SetDrawing(reckless::window::GpuDrawingRequest());
    std::printf("[ gpu window ] asked for the GPU: %s, present %s\n", Described(state).c_str(),
                state.is_present_partial ? "partial" : "whole");
    if (state.drawing != Drawing::kGpu)
    {
        EXPECT_FALSE(GpuRequired()) << "the run requires a GPU (RECKLESS_REQUIRE_GPU), and the window fell back: "
                                    << Described(state);
        GTEST_SKIP() << "no GPU to draw on here: " << reckless::window::TextOf(state.why);
    }
    if (GpuRequired())
    {
        // Mesa's EGL and NVIDIA's both offer EGL_EXT_buffer_age on X11; a run that requires a GPU requires this too.
        EXPECT_TRUE(state.is_present_partial) << "this EGL does not offer EGL_EXT_buffer_age: " << state.renderer;
    }
    Turn(*made.loop, 1500, [&] { return made.frame.paints > 0; });
    ASSERT_GT(made.frame.paints, 0);
    EXPECT_TRUE(WholeWindowAgainstTheCpuRaster(made, "the first frame").IsWithinTolerance());
    const std::vector<reckless::gfx::RectI> places = PlacesOfTheSquare(kWidth, kHeight);
    for (std::size_t frame = 0; frame < places.size(); ++frame)
    {
        const int paints = made.frame.paints;
        made.frame.MoveSquare(places[frame], ColorOfTheSquare(frame + 1));
        Turn(*made.loop, 1500, [&] { return made.frame.paints > paints; });
        ASSERT_GT(made.frame.paints, paints) << "frame " << frame;
        const std::string what = "frame " + std::to_string(frame + 1) + ", the square at " +
                                 std::to_string(places[frame].x()) + ", " + std::to_string(places[frame].y());
        EXPECT_TRUE(WholeWindowAgainstTheCpuRaster(made, what.c_str()).IsWithinTolerance()) << what;
    }
    const reckless::window::RedrawCounts counts = made.child->RedrawCountsNow();
    std::printf("[ gpu window ] presents: %llu whole, %llu partial, the oldest back buffer drawn on %d presents old\n",
                static_cast<unsigned long long>(counts.whole_presents),
                static_cast<unsigned long long>(counts.partial_presents), counts.largest_back_buffer_age);
    if (made.child->DrawingNow().is_present_partial)
    {
        EXPECT_GE(counts.partial_presents, places.size() - 1) << "every move after the first presented in part";
        EXPECT_GE(counts.largest_back_buffer_age, 1);
    }
    else
    {
        EXPECT_EQ(counts.partial_presents, 0u);
    }
    EXPECT_GE(counts.whole_presents, 1u) << "the first frame, whole";
}

TEST(GpuWindow, AWindowOnTheGpuDeclinesAMoveOfItsPixelsAndOneOnTheCpuRasterTakesIt)
{
    // View::MovePixels moves the CPU raster's kept pixels; the GPU's kept surface is not moved (docs/window/redraw.md,
    // "Moving kept pixels"), so a window drawing there declines and the caller paints, as it would have.
    GpuDrawingVariable asked(DrawingValueForTheRun());
    constexpr int      kWidth  = 320;
    constexpr int      kHeight = 240;
    MovingSquareChild  made(kWidth, kHeight);
    if (!made.host.Valid() || made.child == nullptr)
    {
        EXPECT_FALSE(reckless::test::WindowRequired()) << "a window is required and none was made";
        GTEST_SKIP() << "no display";
    }
    made.child->SetRedraw(reckless::window::RedrawRequest{reckless::window::Redraw::kRectangles});
    Turn(*made.loop, 1500, [&] { return made.frame.paints > 0; });
    ASSERT_GT(made.frame.paints, 0);
    EXPECT_TRUE(made.frame.MovePixels(made.frame.LocalBounds(), reckless::gfx::PointF{0.0f, 0.0f}))
        << "on the CPU raster a window keeping a list takes it";
    const DrawingState state = made.child->SetDrawing(reckless::window::GpuDrawingRequest());
    if (state.drawing != Drawing::kGpu)
    {
        EXPECT_FALSE(GpuRequired()) << "the run requires a GPU (RECKLESS_REQUIRE_GPU), and the window fell back: "
                                    << Described(state);
        GTEST_SKIP() << "no GPU to draw on here: " << reckless::window::TextOf(state.why);
    }
    const int paints = made.frame.paints;
    Turn(*made.loop, 1500, [&] { return made.frame.paints > paints; });
    const std::uint64_t moves = made.child->RedrawCountsNow().moves;
    EXPECT_FALSE(made.frame.MovePixels(made.frame.LocalBounds(), reckless::gfx::PointF{-4.0f, 0.0f}))
        << "on the GPU it declines";
    const int before = made.frame.paints;
    made.frame.MoveSquare(PlacesOfTheSquare(kWidth, kHeight)[0], ColorOfTheSquare(1));
    Turn(*made.loop, 1500, [&] { return made.frame.paints > before; });
    EXPECT_EQ(made.child->RedrawCountsNow().moves, moves) << "nothing moved";
    EXPECT_TRUE(WholeWindowAgainstTheCpuRaster(made, "after a declined move").IsWithinTolerance());
}

TEST(GpuWindow, TheEnvironmentPutsEveryPresentBackOnTheWholeSurface)
{
    // RECKLESS_GPU_PARTIAL_PRESENT=off: every present the whole surface, as before there was a partial one, and the
    // window says so.
    GpuDrawingVariable  asked(DrawingValueForTheRun());
    EnvironmentVariable off(reckless::window::kPartialPresentEnvironmentVariable, "off");
    constexpr int       kWidth  = 480;
    constexpr int       kHeight = 360;
    MovingSquareChild   made(kWidth, kHeight);
    if (!made.host.Valid() || made.child == nullptr)
    {
        EXPECT_FALSE(reckless::test::WindowRequired()) << "a window is required and none was made";
        GTEST_SKIP() << "no display";
    }
    made.child->SetRedraw(reckless::window::RedrawRequest{reckless::window::Redraw::kRectangles});
    const DrawingState state = made.child->SetDrawing(reckless::window::GpuDrawingRequest());
    if (state.drawing != Drawing::kGpu)
    {
        EXPECT_FALSE(GpuRequired()) << Described(state);
        GTEST_SKIP() << "no GPU to draw on here: " << reckless::window::TextOf(state.why);
    }
    EXPECT_FALSE(state.is_present_partial) << "the run turned it off";
    Turn(*made.loop, 1500, [&] { return made.frame.paints > 0; });
    const std::vector<reckless::gfx::RectI> places = PlacesOfTheSquare(kWidth, kHeight);
    for (std::size_t frame = 0; frame < 4; ++frame)
    {
        const int paints = made.frame.paints;
        made.frame.MoveSquare(places[frame], ColorOfTheSquare(frame + 1));
        Turn(*made.loop, 1500, [&] { return made.frame.paints > paints; });
    }
    EXPECT_TRUE(WholeWindowAgainstTheCpuRaster(made, "whole presents").IsWithinTolerance());
    const reckless::window::RedrawCounts counts = made.child->RedrawCountsNow();
    EXPECT_EQ(counts.partial_presents, 0u);
    EXPECT_GE(counts.whole_presents, 5u);
}

namespace
{
/** A frame that draws CPU-made pictures, so that Ganesh uploads each as a texture into its resource cache (the way a
    consumer's clip pictures are), and reads the cache's figures from the context its canvas is on. Which of the
    pictures it draws is the test's to move: a picture not drawn is a texture unused. */
class UploadedPicturesFrame final : public reckless::view::View
{
  public:
    static constexpr int kSide      = 128;               ///< a picture's side, in pixels.
    static constexpr int kBytesEach = kSide * kSide * 4; ///< what a picture's texture holds, 64 KiB.

    /** @param count  how many pictures to make; each a different one, so each is a texture of its own */
    explicit UploadedPicturesFrame(int count)
    {
        for (int index = 0; index < count; ++index)
        {
            SkBitmap bitmap;
            bitmap.allocN32Pixels(kSide, kSide);
            bitmap.eraseColor(SkColorSetARGB(255, static_cast<std::uint8_t>(index * 7), 90, 160));
            bitmap.setImmutable();
            pictures_.push_back(SkImages::RasterFromBitmap(bitmap));
        }
    }

    void Paint(reckless::gfx::Canvas &canvas) override
    {
        canvas.FillAll(reckless::gfx::Color::FromRgb(24, 26, 32));
        auto *skia_canvas = dynamic_cast<reckless::gfx::SkiaCanvas *>(&canvas);
        if (skia_canvas == nullptr)
        {
            return;
        }
        SkCanvas &sk = skia_canvas->skia();
        if (GrRecordingContext *recording = sk.recordingContext())
        {
            context = recording->asDirectContext();
        }
        for (int index = first; index < first + drawn && index < static_cast<int>(pictures_.size()); ++index)
        {
            sk.drawImage(pictures_[static_cast<std::size_t>(index)], 0.0f, 0.0f, SkSamplingOptions());
        }
        ++paints;
    }

    /** The pictures to draw from now on, and a paint asked for.
        @param from   the first picture
        @param count  how many, from there */
    void Draw(int from, int count)
    {
        first = from;
        drawn = count;
        Repaint();
    }

    GrDirectContext *context{nullptr}; ///< the GPU context the last paint was on; null on the CPU raster.
    int              paints{0};        ///< how many times it has been painted.
    int              first{0};         ///< the first picture drawn.
    int              drawn{0};         ///< how many are drawn.

  private:
    std::vector<sk_sp<SkImage>> pictures_; ///< the pictures, CPU rasters.
};

/** A child window on its own turned loop, in a shown host, with the uploaded pictures in it, asked for the GPU with a
    request. */
struct UploadedPicturesChild
{
    /** The window made and asked for the GPU as `request` says.
        @param count    how many pictures the frame holds
        @param request  the request to give SetDrawing */
    UploadedPicturesChild(int count, const reckless::window::DrawingRequest &request) : host(240, 160), frame(count)
    {
        frame.SetBounds({240, 160});
        if (host.Valid())
        {
            auto made = std::make_unique<TurnedLoop>();
            loop      = made.get();
            child     = reckless::window::CreateChildWindow(host.Parent(), frame, 240, 160, 1.0f, std::move(made));
            state     = child->SetDrawing(request);
        }
    }

    ~UploadedPicturesChild()
    {
        child.reset(); // before the window it sits in
    }

    UploadedPicturesChild(const UploadedPicturesChild &)            = delete;
    UploadedPicturesChild &operator=(const UploadedPicturesChild &) = delete;

    /** Whether the window is there and draws on the GPU, and the first paint has been made: the context to read.
        Skips the case, or fails it where a window or a GPU was required.
        @return  true when the case may go on */
    bool IsOnGpu()
    {
        if (!host.Valid() || child == nullptr)
        {
            EXPECT_FALSE(reckless::test::WindowRequired()) << "a window is required and none was made";
            return false;
        }
        if (state.drawing != Drawing::kGpu)
        {
            EXPECT_FALSE(GpuRequired()) << "the run requires a GPU (RECKLESS_REQUIRE_GPU), and the window fell back: "
                                        << Described(state);
            return false;
        }
        frame.Draw(0, 0);
        Turn(*loop, 1500, [&] { return frame.paints > 0; });
        return frame.context != nullptr;
    }

    /** `from` and `count` pictures drawn, in one frame, and the loop turned until it is painted and presented.
        @param from   the first picture
        @param count  how many */
    void DrawAndPresent(int from, int count)
    {
        const int paints = frame.paints;
        frame.Draw(from, count);
        Turn(*loop, 1500, [&] { return frame.paints > paints; });
        Turn(*loop, 30); // and its present
    }

    /** @return  the bytes the context's resource cache holds */
    std::size_t CacheBytes() const
    {
        std::size_t bytes = 0;
        frame.context->getResourceCacheUsage(nullptr, &bytes);
        return bytes;
    }

    ShownHost                                      host;          ///< the shown window.
    UploadedPicturesFrame                          frame;         ///< the pictures drawn.
    TurnedLoop                                    *loop{nullptr}; ///< the child's loop, owned by the child.
    std::unique_ptr<reckless::window::ChildWindow> child;         ///< the child window; null where none was made.
    DrawingState                                   state;         ///< what SetDrawing answered.
};

/** The request for the GPU with a cache asked for.
    @param bytes         the limit, 0 for none asked
    @param idle_seconds  the idle time, 0 for none asked
    @return              the request */
reckless::window::DrawingRequest GpuRequestWithCache(std::size_t bytes, double idle_seconds)
{
    reckless::window::DrawingRequest request = reckless::window::GpuDrawingRequest();
    request.gpu_cache_bytes                  = bytes;
    request.gpu_cache_idle_seconds           = idle_seconds;
    return request;
}
} // namespace

TEST(GpuCache, TheDefaultGpuRequestAsksForNoLimitAndNoPurge)
{
    // No GPU needed: what the request every consumer makes today carries.
    const reckless::window::DrawingRequest request = reckless::window::GpuDrawingRequest();
    EXPECT_EQ(request.gpu_cache_bytes, 0u);
    EXPECT_EQ(request.gpu_cache_idle_seconds, 0.0);
    EXPECT_EQ(reckless::window::GpuCacheOf(request), reckless::window::GpuCacheRequest{});
}

TEST(GpuCache, TheLimitAskedForIsTheContextsLimit)
{
    GpuDrawingVariable    asked(DrawingValueForTheRun());
    constexpr std::size_t kLimit = 3u * 1024u * 1024u + 4096u; // not a number Skia would choose
    UploadedPicturesChild made(4, GpuRequestWithCache(kLimit, 0.0));
    if (!made.IsOnGpu())
    {
        GTEST_SKIP() << "no GPU to draw on here: " << reckless::window::TextOf(made.state.why);
    }
    EXPECT_EQ(made.frame.context->getResourceCacheLimit(), kLimit);
    made.DrawAndPresent(0, 4);
    EXPECT_EQ(made.frame.context->getResourceCacheLimit(), kLimit) << "and drawing leaves it";
}

TEST(GpuCache, UploadsPastTheLimitLeaveTheCacheAtOrUnderIt)
{
    // 64 pictures of 64 KiB, 4 MiB, drawn 8 a frame; the control, a request with no limit, keeps them all.
    GpuDrawingVariable    asked(DrawingValueForTheRun());
    constexpr int         kPictures       = 64;
    constexpr std::size_t kLimit          = 1024u * 1024u;
    std::size_t           heldWithNoLimit = 0;
    {
        UploadedPicturesChild control(kPictures, reckless::window::GpuDrawingRequest());
        if (!control.IsOnGpu())
        {
            GTEST_SKIP() << "no GPU to draw on here: " << reckless::window::TextOf(control.state.why);
        }
        for (int from = 0; from < kPictures; from += 8)
        {
            control.DrawAndPresent(from, 8);
        }
        heldWithNoLimit = control.CacheBytes();
        std::printf("[ gpu cache ] with no limit asked: %zu bytes held after %d pictures\n", heldWithNoLimit,
                    kPictures);
        EXPECT_GE(heldWithNoLimit, static_cast<std::size_t>(kPictures) * UploadedPicturesFrame::kBytesEach)
            << "the control holds every picture, so the limit below is what holds the cache down";
    }
    UploadedPicturesChild limited(kPictures, GpuRequestWithCache(kLimit, 0.0));
    ASSERT_TRUE(limited.IsOnGpu());
    for (int from = 0; from < kPictures; from += 8)
    {
        limited.DrawAndPresent(from, 8);
        EXPECT_LE(limited.CacheBytes(), kLimit) << "after the frame that drew pictures " << from << " to " << from + 7;
    }
    std::printf("[ gpu cache ] with a limit of %zu bytes: %zu bytes held\n", kLimit, limited.CacheBytes());
    EXPECT_GT(limited.CacheBytes(), 0u) << "what was drawn last is still there";
}

TEST(GpuCache, ResourcesUnusedPastTheIdleTimeAreLetGoAndUsedOnesKept)
{
    // Pictures 0 to 15 and 16 to 31, a MiB each, drawn once; then only the second set drawn, frame after frame, for
    // more than the idle time. The control, asked for no idle purge, keeps both.
    GpuDrawingVariable asked(DrawingValueForTheRun());
    constexpr int      kSet            = 16;
    constexpr double   kIdleSeconds    = 0.3;
    const std::size_t  setBytes        = static_cast<std::size_t>(kSet) * UploadedPicturesFrame::kBytesEach;
    std::size_t        heldWithNoPurge = 0;
    for (const double idle : {0.0, kIdleSeconds})
    {
        UploadedPicturesChild made(2 * kSet, GpuRequestWithCache(0, idle));
        if (!made.IsOnGpu())
        {
            GTEST_SKIP() << "no GPU to draw on here: " << reckless::window::TextOf(made.state.why);
        }
        made.DrawAndPresent(0, kSet);
        made.DrawAndPresent(kSet, kSet);
        const std::size_t both = made.CacheBytes();
        EXPECT_GE(both, 2 * setBytes) << "both sets are in the cache";
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
        while (std::chrono::steady_clock::now() < until)
        {
            made.DrawAndPresent(kSet, kSet); // the second set only, each frame
        }
        const std::size_t after = made.CacheBytes();
        std::printf("[ gpu cache ] idle time %.1f s: %zu bytes held after both sets, %zu after one second of the "
                    "second set alone\n",
                    idle, both, after);
        if (idle == 0.0)
        {
            heldWithNoPurge = after;
            EXPECT_GE(after, 2 * setBytes) << "no idle time asked, nothing is let go for being old";
        }
        else
        {
            EXPECT_GE(after, setBytes) << "the set drawn every frame is kept";
            EXPECT_LE(after + setBytes * 9 / 10, heldWithNoPurge) << "the set unused past the idle time is let go";
        }
    }
}

TEST(GpuCache, AskedAgainWithNoLimitTheContextIsBackAtSkiasOwnAndADefaultRequestNeverChangedIt)
{
    GpuDrawingVariable asked(DrawingValueForTheRun());
    std::size_t        skiasOwn = 0;
    {
        UploadedPicturesChild untouched(1, reckless::window::GpuDrawingRequest());
        if (!untouched.IsOnGpu())
        {
            GTEST_SKIP() << "no GPU to draw on here: " << reckless::window::TextOf(untouched.state.why);
        }
        skiasOwn = untouched.frame.context->getResourceCacheLimit();
        std::printf("[ gpu cache ] a default request leaves the context's limit at %zu bytes\n", skiasOwn);
        EXPECT_GT(skiasOwn, 0u);
        EXPECT_NE(skiasOwn, 5u * 1024u * 1024u) << "the number below is not what Skia chose";
    }
    UploadedPicturesChild changed(1, GpuRequestWithCache(5u * 1024u * 1024u, 0.0));
    ASSERT_TRUE(changed.IsOnGpu());
    EXPECT_EQ(changed.frame.context->getResourceCacheLimit(), 5u * 1024u * 1024u);
    changed.child->SetDrawing(reckless::window::GpuDrawingRequest()); // asked again, with no limit
    EXPECT_EQ(changed.frame.context->getResourceCacheLimit(), skiasOwn);
}

#if defined(RECKLESS_GPU_EGL)
namespace
{
/** A GL context of the suite's own with no window on it - EGL on the X server's display, current on a 1 x 1 pbuffer -
    and Skia's interface to it: for presenters whose back buffers are the suite's own surfaces, each with a Skia
    context of its own, as a presenter shuts its own down. */
class OwnGlContext
{
  public:
    OwnGlContext()
    {
        x_display_ = XOpenDisplay(nullptr);
        if (x_display_ == nullptr)
        {
            return;
        }
        display_ = eglGetPlatformDisplay(EGL_PLATFORM_X11_KHR, x_display_, nullptr);
        if (display_ == EGL_NO_DISPLAY || eglInitialize(display_, nullptr, nullptr) != EGL_TRUE ||
            eglBindAPI(EGL_OPENGL_API) != EGL_TRUE)
        {
            return;
        }
        const EGLint wanted[] = {EGL_SURFACE_TYPE,
                                 EGL_PBUFFER_BIT,
                                 EGL_RENDERABLE_TYPE,
                                 EGL_OPENGL_BIT,
                                 EGL_RED_SIZE,
                                 8,
                                 EGL_GREEN_SIZE,
                                 8,
                                 EGL_BLUE_SIZE,
                                 8,
                                 EGL_NONE};
        EGLConfig    config   = nullptr;
        EGLint       count    = 0;
        if (eglChooseConfig(display_, wanted, &config, 1, &count) != EGL_TRUE || count < 1)
        {
            return;
        }
        context_               = eglCreateContext(display_, config, EGL_NO_CONTEXT, nullptr);
        const EGLint pbuffer[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        surface_               = eglCreatePbufferSurface(display_, config, pbuffer);
        if (context_ == EGL_NO_CONTEXT || surface_ == EGL_NO_SURFACE || !MakeCurrent())
        {
            return;
        }
        using GetString        = const unsigned char *(*)(unsigned);
        const auto  get_string = reinterpret_cast<GetString>(eglGetProcAddress("glGetString"));
        const auto *renderer   = get_string != nullptr ? get_string(0x1F01) : nullptr; // GL_RENDERER
        renderer_              = renderer != nullptr ? reinterpret_cast<const char *>(renderer) : "";
        interface_             = GrGLMakeAssembledInterface(
            nullptr, [](void *, const char *name) -> GrGLFuncPtr { return eglGetProcAddress(name); });
    }

    ~OwnGlContext()
    {
        if (display_ != EGL_NO_DISPLAY)
        {
            eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            if (surface_ != EGL_NO_SURFACE)
            {
                eglDestroySurface(display_, surface_);
            }
            if (context_ != EGL_NO_CONTEXT)
            {
                eglDestroyContext(display_, context_);
            }
            eglTerminate(display_);
        }
        if (x_display_ != nullptr)
        {
            XCloseDisplay(x_display_);
        }
    }

    OwnGlContext(const OwnGlContext &)            = delete;
    OwnGlContext &operator=(const OwnGlContext &) = delete;

    /** @return whether the context is current on this thread now */
    bool MakeCurrent() const noexcept
    {
        return eglMakeCurrent(display_, surface_, surface_, context_) == EGL_TRUE;
    }

    /** @return a new Skia context on this one, current; null where none could be made */
    sk_sp<GrDirectContext> NewSkia() const
    {
        return interface_ && MakeCurrent() ? GrDirectContexts::MakeGL(interface_) : nullptr;
    }

    /** @return the GL's renderer, as it names itself */
    const std::string &Renderer() const noexcept
    {
        return renderer_;
    }

  private:
    Display                   *x_display_{nullptr};      ///< the suite's own connection.
    EGLDisplay                 display_{EGL_NO_DISPLAY}; ///< EGL's display on it.
    EGLContext                 context_{EGL_NO_CONTEXT}; ///< the GL context.
    EGLSurface                 surface_{EGL_NO_SURFACE}; ///< the 1 x 1 pbuffer it is current on.
    sk_sp<const GrGLInterface> interface_;               ///< Skia's interface to the GL.
    std::string                renderer_;                ///< the GL's renderer.
};

/** A presenter over a swap chain of the suite's own: `buffers` surfaces on the GPU, drawn on in turn as a driver that
    turns over that many back buffers does, each saying its true age - how many presents ago it was shown - and the one
    swapped last being what the window would show. So every age the neutral half can be given, 1 to 4 and past them,
    is presented on a real GPU's surfaces and what was shown read back whole, where a driver's own chain - llvmpipe's,
    whose age is always 1 - cannot be made to give them. */
class RotatingPresenter final : public reckless::window::SkiaGpuPresenter
{
  public:
    /** @param gl       the suite's context, which outlives the presenter
        @param skia     a Skia context on it, the presenter's own from here; not null
        @param buffers  how many back buffers the chain turns over, 1 or more */
    RotatingPresenter(const OwnGlContext &gl, sk_sp<GrDirectContext> skia, int buffers)
        : SkiaGpuPresenter(std::move(skia)), gl_(gl), buffers_(static_cast<std::size_t>(buffers))
    {
    }

    ~RotatingPresenter() override
    {
        const bool is_current = MakeCurrent();
        chain_.clear();
        ShutDownSkia(is_current);
    }

    RotatingPresenter(const RotatingPresenter &)            = delete;
    RotatingPresenter &operator=(const RotatingPresenter &) = delete;

    /** What was shown last - the buffer swapped last - read back whole.
        @return  its pixels, 0xAARRGGBB premultiplied; empty where nothing was shown or the read failed */
    std::vector<std::uint32_t> Shown() const
    {
        if (shown_ >= chain_.size() || !chain_[shown_])
        {
            return {};
        }
        return PixelsOf(*chain_[shown_]);
    }

    /** A surface's pixels, read back whole.
        @param surface  the surface
        @return         its pixels, 0xAARRGGBB premultiplied; empty where the read failed */
    static std::vector<std::uint32_t> PixelsOf(SkSurface &surface)
    {
        const SkImageInfo info =
            SkImageInfo::Make(surface.width(), surface.height(), kBGRA_8888_SkColorType, kPremul_SkAlphaType);
        std::vector<std::uint32_t> read(
            static_cast<std::size_t>(surface.width()) * static_cast<std::size_t>(surface.height()), 0u);
        if (!surface.readPixels(info, read.data(), static_cast<std::size_t>(surface.width()) * 4u, 0, 0))
        {
            read.clear();
        }
        return read;
    }

    int damaged_swaps{0}; ///< swaps that were told their damage.

  private:
    bool MakeCurrent() const noexcept override
    {
        return gl_.MakeCurrent();
    }

    sk_sp<SkSurface> BackBuffer(int width, int height) override
    {
        if (chain_.empty() || chain_[0]->width() != width || chain_[0]->height() != height)
        {
            // New buffers, as a driver gives after a resize: undefined, here a color nothing draws, and never shown.
            chain_.assign(buffers_, nullptr);
            shown_at_.assign(buffers_, -1);
            for (sk_sp<SkSurface> &buffer : chain_)
            {
                buffer = SkSurfaces::RenderTarget(
                    Context(), skgpu::Budgeted::kNo,
                    SkImageInfo::Make(width, height, kRGBA_8888_SkColorType, kPremul_SkAlphaType), 0,
                    kTopLeft_GrSurfaceOrigin, nullptr);
                if (!buffer)
                {
                    chain_.clear();
                    return nullptr;
                }
                buffer->getCanvas()->clear(SK_ColorMAGENTA);
            }
            back_ = 0;
        }
        return chain_[back_];
    }

    int BackBufferAge() noexcept override
    {
        return back_ < shown_at_.size() && shown_at_[back_] >= 0 ? swaps_ - shown_at_[back_] : 0;
    }

    void SwapBuffers() noexcept override
    {
        if (chain_.empty())
        {
            return;
        }
        shown_at_[back_] = swaps_;
        ++swaps_;
        shown_ = back_;
        back_  = (back_ + 1) % chain_.size();
    }

    bool SwapBuffersWithDamage(std::span<const reckless::gfx::RectI>) noexcept override
    {
        ++damaged_swaps;
        SwapBuffers();
        return true;
    }

    const OwnGlContext           &gl_;       ///< the suite's context.
    std::size_t                   buffers_;  ///< how many back buffers the chain turns over.
    std::vector<sk_sp<SkSurface>> chain_;    ///< the back buffers.
    std::vector<int>              shown_at_; ///< the swap each buffer was last shown at; -1 for never.
    std::size_t                   back_{0};  ///< the buffer to be drawn on next.
    std::size_t                   shown_{0}; ///< the buffer swapped last.
    int                           swaps_{0}; ///< swaps made.
};

/** The moving square's scene drawn into `canvas`, clipped to `area`: the bands, and the square at `square` in `color`.
    @param canvas  the canvas
    @param area    the part to draw
    @param width   the scene's width
    @param square  where the square is
    @param color   its color */
void DrawSquareScene(SkCanvas &canvas, reckless::gfx::RectI area, int width, reckless::gfx::RectI square, SkColor color)
{
    canvas.save();
    canvas.clipIRect(SkIRect::MakeXYWH(area.x(), area.y(), area.width(), area.height()));
    canvas.clear(SkColorSetRGB(24, 26, 32));
    SkPaint band;
    for (int top = 0; top < canvas.getBaseLayerSize().height(); top += 24)
    {
        band.setColor(top % 48 == 0 ? SkColorSetRGB(70, 90, 120) : SkColorSetRGB(140, 60, 40));
        canvas.drawIRect(SkIRect::MakeXYWH(0, top, width, 12), band);
    }
    SkPaint fill;
    fill.setColor(color);
    canvas.drawIRect(SkIRect::MakeXYWH(square.x(), square.y(), square.width(), square.height()), fill);
    canvas.restore();
}
} // namespace

TEST(GpuWindow, EveryBackBufferAgeIsBroughtUpToTheFrameWithNoStalePart)
{
    // What a driver's own chain cannot give here: back buffers one, two, three, four and five presents old. For each,
    // a frame drawn, then a square moved frame after frame - only its old place and its new one drawn again and named
    // as the change - and after every present what was shown is the kept surface exactly, pixel for pixel: a union
    // over too few frames leaves an old square showing, one over too many costs only a copy. Ages 1 to 4 are presented
    // in part, and a chain of five, older than the four frames kept, whole.
    if (!IsRunOnSoftwareGl() && !GpuRequired())
    {
        GTEST_SKIP() << "runs where the run names a software GL (gpu_window_software) or requires a GPU: a GL context "
                        "of its own here could be a software rasterizer nobody asked for";
    }
    if (std::getenv("DISPLAY") == nullptr)
    {
        EXPECT_FALSE(reckless::test::WindowRequired()) << "a display is required and there is none";
        GTEST_SKIP() << "no display";
    }
    const OwnGlContext gl;
    ASSERT_TRUE(gl.NewSkia()) << "no GL context and Skia's on it on this display";
    std::printf("[ gpu window ] the suite's own swap chains on %s\n", gl.Renderer().c_str());
    constexpr int kWidth  = 160;
    constexpr int kHeight = 120;
    constexpr int kSide   = 24;
    for (int buffers = 1; buffers <= reckless::window::kMostBackBufferAge + 1; ++buffers)
    {
        sk_sp<GrDirectContext> skia = gl.NewSkia();
        ASSERT_TRUE(skia);
        RotatingPresenter      presenter(gl, std::move(skia), buffers);
        const sk_sp<SkSurface> kept = presenter.SurfaceOfSize(kWidth, kHeight);
        ASSERT_TRUE(kept) << buffers << " buffers";
        ASSERT_TRUE(presenter.BeginFrame());
        reckless::gfx::RectI square{0, 0, kSide, kSide};
        DrawSquareScene(*kept->getCanvas(), reckless::gfx::RectI{kWidth, kHeight}, kWidth, square, SK_ColorWHITE);
        ASSERT_TRUE(presenter.Present()) << "the first frame, whole";
        int partial = 0;
        int stale   = 0;
        for (int frame = 1; frame <= 3 * buffers + 4; ++frame)
        {
            ASSERT_TRUE(presenter.BeginFrame());
            const reckless::gfx::RectI from = square;
            square =
                reckless::gfx::RectI{(frame * 37) % (kWidth - kSide), (frame * 23) % (kHeight - kSide), kSide, kSide};
            const SkColor color = frame % 2 == 0 ? SK_ColorWHITE : SkColorSetRGB(30, 220, 90);
            for (const reckless::gfx::RectI &part : {from, square})
            {
                DrawSquareScene(*kept->getCanvas(), part, kWidth, square, color);
            }
            const std::vector<reckless::gfx::RectI> change{from, square};
            ASSERT_TRUE(presenter.Present(change)) << buffers << " buffers, frame " << frame;
            const reckless::window::PresentOutcome outcome = presenter.LastPresent();
            partial += outcome.is_partial ? 1 : 0;
            if (frame > buffers)
            {
                // Every buffer shown once: from here each is as old as the chain is long.
                EXPECT_EQ(outcome.is_partial, buffers <= reckless::window::kMostBackBufferAge)
                    << buffers << " buffers, frame " << frame;
                EXPECT_EQ(outcome.back_buffer_age, outcome.is_partial ? buffers : 0);
            }
            const std::vector<std::uint32_t> shown  = presenter.Shown();
            const std::vector<std::uint32_t> wanted = RotatingPresenter::PixelsOf(*kept);
            ASSERT_EQ(shown.size(), wanted.size());
            std::size_t different = 0;
            for (std::size_t at = 0; at < shown.size(); ++at)
            {
                different += shown[at] != wanted[at] ? 1u : 0u;
            }
            stale += different != 0 ? 1 : 0;
            EXPECT_EQ(different, 0u) << buffers << " buffers, frame " << frame << " (age " << outcome.back_buffer_age
                                     << "): pixels shown that are not the frame";
        }
        std::printf(
            "[ gpu window ] %d back buffers: %d presents of %d in part, %d swapped with damage, %d with a stale "
            "part\n",
            buffers, partial, 3 * buffers + 4, presenter.damaged_swaps, stale);
        if (buffers <= reckless::window::kMostBackBufferAge)
        {
            EXPECT_GE(partial, 2 * buffers + 4) << "every present once the chain was shown, in part";
        }
        else
        {
            EXPECT_EQ(partial, 0) << "a buffer older than the frames kept is presented whole";
        }
    }
}

TEST(GpuWindow, MeasuresAWholePresentAgainstAPresentOfAPlayheadStrip)
{
    // A measurement, not a check, run only when asked (RECKLESS_MEASURE_PRESENT=1): the time of a present - the copy,
    // Skia's submit, the swap and the X server's work on it, to an XSync - of a 3840 x 2160 window whose only change
    // is a strip 2 pixels wide moving across it, the playhead's case, presented whole (Present()) against presented
    // with its change (Present(change)). Blocks of each alternate, so a machine's drift falls on both; each block's
    // median is printed, then the median and the spread of the blocks' medians. On a software GL it measures the
    // copy and llvmpipe's swap, not a GPU, a driver's swap chain or a compositor.
    const char *asked = std::getenv("RECKLESS_MEASURE_PRESENT");
    if (asked == nullptr || std::string_view(asked) != "1")
    {
        GTEST_SKIP() << "a measurement: set RECKLESS_MEASURE_PRESENT=1 to run it";
    }
    GpuDrawingVariable software(DrawingValueForTheRun());
    constexpr int      kWidth  = 3840;
    constexpr int      kHeight = 2160;
    constexpr int      kStrip  = 2;
    Display           *display = XOpenDisplay(nullptr);
    ASSERT_NE(display, nullptr);
    const int      screen = DefaultScreen(display);
    const ::Window window = XCreateSimpleWindow(display, RootWindow(display, screen), 0, 0, kWidth, kHeight, 0, 0, 0);
    XMapWindow(display, window);
    XSync(display, False);
    {
        reckless::window::GpuPresenterMade made =
            reckless::window::GpuDrawingBackend()->make(display, window, DefaultVisual(display, screen));
        ASSERT_NE(made.presenter, nullptr) << reckless::window::TextOf(made.why);
        reckless::window::GpuPresenter &presenter = *made.presenter;
        std::printf("[ gpu window ] measuring on %s, %d x %d, present partial: %s\n", made.renderer.c_str(), kWidth,
                    kHeight, presenter.IsPresentPartial() ? "yes" : "no");
        const sk_sp<SkSurface> kept = presenter.SurfaceOfSize(kWidth, kHeight);
        ASSERT_TRUE(kept);
        ASSERT_TRUE(presenter.BeginFrame());
        DrawSquareScene(*kept->getCanvas(), reckless::gfx::RectI{kWidth, kHeight}, kWidth,
                        reckless::gfx::RectI{0, 0, kStrip, kHeight}, SK_ColorWHITE);
        ASSERT_TRUE(presenter.Present());
        int        at        = 0;
        const auto one_frame = [&](bool is_with_change) {
            EXPECT_TRUE(presenter.BeginFrame());
            const reckless::gfx::RectI from{at, 0, kStrip, kHeight};
            at = (at + 3) % (kWidth - kStrip);
            const reckless::gfx::RectI to{at, 0, kStrip, kHeight};
            for (const reckless::gfx::RectI &part : {from, to})
            {
                DrawSquareScene(*kept->getCanvas(), part, kWidth, to, SK_ColorWHITE);
            }
            const std::vector<reckless::gfx::RectI> change{from, to};
            const auto                              start = std::chrono::steady_clock::now();
            EXPECT_TRUE(is_with_change ? presenter.Present(change) : presenter.Present());
            XSync(display, False);
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        };
        constexpr int       kPairs          = 10;
        constexpr int       kFramesPerBlock = 60;
        std::vector<double> block_medians[2];
        for (int pair = 0; pair < kPairs; ++pair)
        {
            for (const bool is_with_change : {pair % 2 == 0, pair % 2 != 0}) // which goes first alternates too
            {
                std::vector<double> times;
                for (int frame = 0; frame < kFramesPerBlock; ++frame)
                {
                    times.push_back(one_frame(is_with_change));
                }
                std::sort(times.begin(), times.end());
                const double median = times[times.size() / 2];
                block_medians[is_with_change ? 1 : 0].push_back(median);
                std::printf("[ gpu window ] pair %d, %s: median %.3f ms, fastest %.3f, slowest %.3f (%d frames)\n",
                            pair + 1, is_with_change ? "with its change" : "whole", median, times.front(), times.back(),
                            kFramesPerBlock);
                if (is_with_change)
                {
                    EXPECT_EQ(presenter.LastPresent().is_partial, presenter.IsPresentPartial());
                }
            }
        }
        for (int kind = 0; kind < 2; ++kind)
        {
            std::vector<double> &medians = block_medians[kind];
            std::sort(medians.begin(), medians.end());
            std::printf("[ gpu window ] %s: median of %d blocks' medians %.3f ms, blocks from %.3f to %.3f ms\n",
                        kind == 1 ? "with its change" : "whole", kPairs, medians[medians.size() / 2], medians.front(),
                        medians.back());
        }
    }
    XDestroyWindow(display, window);
    XCloseDisplay(display);
}
#endif

TEST(GpuWindow, ASoftwareGlIsDrawnOnWhereTheEnvironmentNamesItAndNowhereElse)
{
    // The other half of the refusal above: RECKLESS_GPU_DRAWING=software, and nothing else, lets Mesa's llvmpipe be
    // drawn on, so the GPU path's code runs where a machine has no GPU. Mesa is told to rasterise in software; a
    // driver that is not Mesa's does not hear that and draws on its GPU, and the case skips there.
    EnvironmentVariable software("LIBGL_ALWAYS_SOFTWARE", "1");
    EnvironmentVariable llvmpipe("GALLIUM_DRIVER", "llvmpipe");
    constexpr int       kSize = 160;
    {
        GpuDrawingVariable named("software");
        GpuChild           made(kSize, kSize, kSize, kSize);
        if (!HasAWindow(made))
        {
            GTEST_SKIP() << "no display";
        }
        const DrawingState state = made.child->SetDrawing(reckless::window::GpuDrawingRequest());
        std::printf("[ gpu window ] asked for the GPU, software GL named: %s\n", Described(state).c_str());
        if (state.drawing == Drawing::kCpuRaster && state.why != DrawingFallback::kSoftwareRenderer)
        {
            GTEST_SKIP() << "no GL context to draw on here: " << reckless::window::TextOf(state.why);
        }
        if (state.drawing == Drawing::kGpu && !reckless::window::IsSoftwareRenderer(state.renderer.c_str()))
        {
            GTEST_SKIP() << "this EGL is not Mesa's, and draws on its GPU whatever LIBGL_ALWAYS_SOFTWARE says: "
                         << state.renderer;
        }
        EXPECT_EQ(state.drawing, Drawing::kGpu) << "named, a software GL is drawn on";
        EXPECT_EQ(state.why, DrawingFallback::kNone);
        EXPECT_TRUE(reckless::window::IsSoftwareRenderer(state.renderer.c_str())) << state.renderer;
        EXPECT_EQ(made.child->DrawingNow().drawing, Drawing::kGpu) << "and says the same when asked again";
        Turn(*made.loop, 1500, [&] { return made.frame.paints > 0; });
        EXPECT_TRUE(made.frame.is_on_gpu);
        EXPECT_TRUE(AreTheKnownFrame(made.frame.canvas_pixels)) << TextOfPixels(made.frame.canvas_pixels);
    }
    // Any other word, in any capitalization, is not the name: the refusal stands.
    for (const char *other : {"Software", "SOFTWARE", "on", "1", "true", "software ", "soft"})
    {
        GpuDrawingVariable not_the_name(other);
        GpuChild           made(kSize, kSize, kSize, kSize);
        if (!HasAWindow(made))
        {
            GTEST_SKIP() << "no display";
        }
        const DrawingState state = made.child->SetDrawing(reckless::window::GpuDrawingRequest());
        EXPECT_EQ(state.drawing, Drawing::kCpuRaster) << '"' << other << "\": " << Described(state);
        EXPECT_EQ(state.why, DrawingFallback::kSoftwareRenderer) << '"' << other << '"';
    }
    // And off still wins over a software GL that is named elsewhere: the one value is one word.
    GpuDrawingVariable off("off");
    GpuChild           made(kSize, kSize, kSize, kSize);
    if (HasAWindow(made))
    {
        EXPECT_EQ(made.child->SetDrawing(reckless::window::GpuDrawingRequest()).why, DrawingFallback::kForcedOff);
    }
}

TEST(GpuWindow, ASoftwareGlIsRefusedAndTheWindowDrawsOnTheCpuRaster)
{
    // What keeps a machine with only a CPU rasteriser - CI's Xvfb, whose EGL has only llvmpipe, on runners that are
    // also the chess matches' - from spinning one up across its cores for a window: refused as kSoftwareRenderer, the
    // window left on the CPU raster, and no rasteriser's thread started. On a machine with a GPU, Mesa is told to
    // rasterise in software for this case; a driver that is not Mesa's does not hear that, and the case skips there.
    // That skip leaves THIS case's end-to-end check unmade, but not the decision: IsSoftwareRenderer is held directly,
    // on every machine, by test_gpu_drawing.cpp. Nor can the case be re-run in this process on Mesa's EGL: glvnd
    // chooses its vendor library at the process's first EGL call, and __EGL_VENDOR_LIBRARY_FILENAMES set afterwards
    // is not read (measured on a Quadro P2000, 2026-11-18). To run it there, start the suite with it set:
    // __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json
    GpuDrawingVariable  unset("");
    EnvironmentVariable software("LIBGL_ALWAYS_SOFTWARE", "1");
    EnvironmentVariable llvmpipe("GALLIUM_DRIVER", "llvmpipe"); // over a GALLIUM_DRIVER that names a GPU (WSLg's d3d12)
    constexpr int       kSize = 160;
    GpuChild            made(kSize, kSize, kSize, kSize);
    if (!HasAWindow(made))
    {
        GTEST_SKIP() << "no display";
    }
    const int          threads_before = SoftwareRasteriserThreads();
    const DrawingState state          = made.child->SetDrawing(reckless::window::GpuDrawingRequest());
    std::printf("[ gpu window ] asked for the GPU with software GL: %s\n", Described(state).c_str());
    if (state.drawing == Drawing::kGpu && !reckless::window::IsSoftwareRenderer(state.renderer.c_str()))
    {
        GTEST_SKIP() << "the software refusal is NOT checked end to end here: this EGL is not Mesa's, and draws on "
                        "its GPU whatever LIBGL_ALWAYS_SOFTWARE says ("
                     << state.renderer
                     << "). IsSoftwareRenderer is held by test_gpu_drawing.cpp; to run this case, set "
                        "__EGL_VENDOR_LIBRARY_FILENAMES to Mesa's glvnd vendor file before starting the suite";
    }
    EXPECT_EQ(state.drawing, Drawing::kCpuRaster);
    EXPECT_EQ(state.why, DrawingFallback::kSoftwareRenderer) << reckless::window::TextOf(state.why);
    EXPECT_EQ(made.child->DrawingNow().why, DrawingFallback::kSoftwareRenderer) << "it says the same when asked again";
    EXPECT_EQ(SoftwareRasteriserThreads(), threads_before)
        << "refused before a context was made: no software rasteriser's threads were started";
    Turn(*made.loop, 1500, [&] { return made.frame.paints > 0; });
    ASSERT_GT(made.frame.paints, 0);
    EXPECT_FALSE(made.frame.is_on_gpu) << "the views are drawn on the CPU raster";
    EXPECT_TRUE(made.frame.has_pixels_in_memory);
    EXPECT_TRUE(AreTheKnownFrame(made.frame.canvas_pixels)) << TextOfPixels(made.frame.canvas_pixels);
}

TEST(GpuWindow, TheEnvironmentTurnsTheGpuOffAndTheWindowSaysSoAndDrawsOnTheCpuRaster)
{
    GpuDrawingVariable off("off");
    constexpr int      kSize = 160;
    GpuChild           made(kSize, kSize, kSize, kSize);
    if (!HasAWindow(made))
    {
        GTEST_SKIP() << "no display";
    }
    const DrawingState state = made.child->SetDrawing(reckless::window::GpuDrawingRequest());
    EXPECT_EQ(state.drawing, Drawing::kCpuRaster);
    EXPECT_EQ(state.why, DrawingFallback::kForcedOff);
    EXPECT_TRUE(state.renderer.empty()) << "and no GL context was made to find that out";
    EXPECT_EQ(made.child->DrawingNow().why, DrawingFallback::kForcedOff) << "it says the same when asked again";
    Turn(*made.loop, 1500, [&] { return made.frame.paints > 0; });
    ASSERT_GT(made.frame.paints, 0);
    EXPECT_FALSE(made.frame.is_on_gpu) << "the views are drawn on the CPU raster";
    EXPECT_TRUE(made.frame.has_pixels_in_memory) << "whose pixels a view may write by hand";
    EXPECT_TRUE(AreTheKnownFrame(made.frame.canvas_pixels)) << TextOfPixels(made.frame.canvas_pixels);
}

TEST(GpuWindow, TheGpuAskedForWithNoBackEndIsAnsweredNotLinked)
{
    GpuDrawingVariable unset("");
    GpuChild           made(240, 160, 240, 160);
    if (!HasAWindow(made))
    {
        GTEST_SKIP() << "no display";
    }
    EXPECT_EQ(made.child->DrawingNow().why, DrawingFallback::kNotAsked)
        << "a window no one has asked draws as it always did";
    const DrawingState state = made.child->SetDrawing({Drawing::kGpu, nullptr});
    EXPECT_EQ(state.drawing, Drawing::kCpuRaster);
    EXPECT_EQ(state.why, DrawingFallback::kNotLinked);
}

TEST(GpuWindow, ThisSuiteLinksTheEglBackEndAndLoadsLibEgl)
{
    // The control for the window's own suite, which links no back end and holds that libEGL is not loaded: the same
    // read finds it here, where the back end is linked.
#if defined(RECKLESS_GPU_EGL)
    EXPECT_NE(reckless::window::GpuDrawingBackend(), nullptr) << "the back end is EGL's";
    const std::string loaded = reckless::test::LoadedLibrariesOfThisProcess();
    EXPECT_TRUE(reckless::test::NamesLibrary(loaded, "libEGL.so")) << loaded;
    // libGLX is on the link line for the pack's sake (skia/CMakeLists.txt) and is never called; libGL is not linked.
    EXPECT_FALSE(reckless::test::NamesLibrary(loaded, "libGL.so")) << "and libGL is not linked: " << loaded;
#else
    EXPECT_EQ(reckless::window::GpuDrawingBackend(), nullptr);
    GTEST_SKIP() << "built where no EGL was found (libegl-dev): the back end is none";
#endif
}
#endif

// The tolerance's own measure (skia/tests/PixelTolerance.h), which needs no GPU: it passes the antialiased edge a
// rasterizer differs from another by, and fails an area that is missing, misplaced or in the wrong order - and each of
// its two bars fails what the other passes. Without it the comparison above could pass for any pair of pictures.
namespace
{
/** A picture of one color.
    @param side   its width and height, in pixels
    @param color  the pixel, 0xAARRGGBB
    @return       the pixels */
std::vector<std::uint32_t> Plain(int side, std::uint32_t color)
{
    return std::vector<std::uint32_t>(static_cast<std::size_t>(side) * static_cast<std::size_t>(side), color);
}

/** A square of a picture set to a color.
    @param picture  the picture, `side` pixels square
    @param side     its side
    @param left     the square's left
    @param top      its top
    @param extent   its side
    @param color    the pixel to set */
void SetSquare(std::vector<std::uint32_t> &picture, int side, int left, int top, int extent, std::uint32_t color)
{
    for (int y = top; y < top + extent; ++y)
    {
        for (int x = left; x < left + extent; ++x)
        {
            picture[static_cast<std::size_t>(y) * static_cast<std::size_t>(side) + static_cast<std::size_t>(x)] = color;
        }
    }
}
} // namespace

TEST(PixelTolerance, TwoEqualPicturesDifferByNothingAndAnEdgeOfOneRowIsPassed)
{
    constexpr int kSide = 128;
    auto          first = Plain(kSide, 0xFF204060u);
    auto          other = first;
    EXPECT_EQ(reckless::test::MeasuredDifference(first.data(), other.data(), kSide, kSide).largest_difference, 0);
    EXPECT_TRUE(reckless::test::MeasuredDifference(first.data(), other.data(), kSide, kSide).IsWithinTolerance());
    for (int x = 0; x < kSide; ++x)
    {
        other[static_cast<std::size_t>(60 * kSide + x)] = 0xFF204060u + 0x00640000u; // a line, 100 levels of red off
    }
    const auto difference = reckless::test::MeasuredDifference(first.data(), other.data(), kSide, kSide);
    EXPECT_EQ(difference.largest_difference, 100);
    EXPECT_NEAR(difference.share_over_levels, 1.0 / 128.0, 1e-9) << "one row in 128";
    EXPECT_TRUE(difference.IsWithinTolerance()) << "an edge is the rasterizers' to differ on";
}

TEST(PixelTolerance, ASmallLevelDifferenceEverywhereIsPassed)
{
    constexpr int kSide      = 128;
    const auto    first      = Plain(kSide, 0xFF204060u);
    const auto    other      = Plain(kSide, 0xFF204060u + 0x00080808u); // 8 levels a channel: not over the bar
    const auto    difference = reckless::test::MeasuredDifference(first.data(), other.data(), kSide, kSide);
    EXPECT_EQ(difference.share_over_levels, 0.0);
    EXPECT_TRUE(difference.IsWithinTolerance());
    const auto nine = Plain(kSide, 0xFF204060u + 0x00090909u);
    EXPECT_NEAR(reckless::test::MeasuredDifference(first.data(), nine.data(), kSide, kSide).share_over_levels, 1.0,
                1e-9)
        << "9 levels is over the bar everywhere";
}

TEST(PixelTolerance, AMissingViewFailsTheShareOfPixels)
{
    constexpr int kSide = 128;
    const auto    first = Plain(kSide, 0xFF204060u);
    auto          other = first;
    // A view 40 pixels square drawn 20 levels off: a faint fault, which the block bar (24) passes and the share does
    // not.
    SetSquare(other, kSide, 10, 10, 40, 0xFF204060u + 0x00141414u);
    const auto difference = reckless::test::MeasuredDifference(first.data(), other.data(), kSide, kSide);
    EXPECT_GT(difference.share_over_levels, reckless::test::kShareOfPixelsAllowed);
    EXPECT_LE(difference.worst_block_mean, reckless::test::kBlockMeanAllowed) << "so only the share can fail it";
    EXPECT_FALSE(difference.IsWithinTolerance());
}

TEST(PixelTolerance, ASmallWrongAreaFailsTheBlockMeanAlthoughTheShareIsFew)
{
    constexpr int kSide = 128;
    const auto    first = Plain(kSide, 0xFF000000u);
    auto          other = first;
    SetSquare(other, kSide, 32, 32, 16, 0xFFFFFFFFu); // 256 pixels, 1.6 %: under the share, and a block's mean of 64
    const auto difference = reckless::test::MeasuredDifference(first.data(), other.data(), kSide, kSide);
    EXPECT_LT(difference.share_over_levels, reckless::test::kShareOfPixelsAllowed);
    EXPECT_GT(difference.worst_block_mean, reckless::test::kBlockMeanAllowed);
    EXPECT_FALSE(difference.IsWithinTolerance());
}

TEST(PixelTolerance, AnEmptyOrMissingPictureDiffersByNothing)
{
    const auto picture = Plain(8, 0u);
    EXPECT_EQ(reckless::test::MeasuredDifference(nullptr, picture.data(), 8, 8).largest_difference, 0);
    EXPECT_EQ(reckless::test::MeasuredDifference(picture.data(), picture.data(), 0, 8).largest_difference, 0);
}

// The interface's own default (window/GpuPresenter.h): a back end that takes no back buffer early is asked on every
// frame and does nothing, so Windows and Linux are unchanged until each is measured and a product that calls it is
// no worse off than one that does not. Needs no GPU: the presenter here is a stub.
TEST(GpuPresenterDefault, APresenterThatTakesNoBackBufferEarlyIsAskedAndDoesNothing)
{
    class TakesNoneEarly final : public reckless::window::GpuPresenter
    {
      public:
        sk_sp<SkSurface> SurfaceOfSize(int, int) override
        {
            return nullptr;
        }

        bool BeginFrame() override
        {
            return true;
        }

        bool Present() override
        {
            ++presents;
            return true;
        }

        int presents = 0;
    };

    TakesNoneEarly presenter;
    presenter.AcquireBackBuffer();
    presenter.AcquireBackBuffer();
    EXPECT_EQ(presenter.presents, 0) << "asking for one early is not a present";
    EXPECT_TRUE(presenter.Present());
    EXPECT_EQ(presenter.presents, 1) << "and the present takes its own back buffer, as it always did";
}
