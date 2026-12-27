#include "AppRun.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>

#include "FrameSteps.h"

namespace reckless::app
{
AppOptions ParseAppOptions(const std::vector<std::string> &arguments)
{
    AppOptions options;
    for (std::size_t index = 0; index < arguments.size(); ++index)
    {
        const std::string &argument = arguments[index];
        if (argument == "--smoke")
        {
            options.is_smoke = true;
            // An optional count of frames after it.
            if (index + 1 < arguments.size())
            {
                char      *end    = nullptr;
                const long frames = std::strtol(arguments[index + 1].c_str(), &end, 10);
                if (end != nullptr && end != arguments[index + 1].c_str() && *end == '\0' && frames > 0)
                {
                    options.smoke_frames = static_cast<int>(frames);
                    ++index;
                }
            }
        }
        else
        {
            options.unknown.push_back(argument);
        }
    }
    return options;
}

int RunApp(AppPlatform &platform, view::View &root, gfx::PointI minimum, const AppOptions &options,
           const std::string &name, const std::string &version, const ChildMaker &make_child, const AppRunHooks &hooks,
           std::optional<std::pair<int, int>> position)
{
    for (const std::string &argument : options.unknown)
    {
        std::fprintf(stderr, "%s: ignoring the argument '%s'\n", name.c_str(), argument.c_str());
    }
    if (options.is_smoke)
    {
        std::printf("%s %s\n", name.c_str(), version.c_str());
        std::fflush(stdout);
    }

    std::unique_ptr<AppWindow>           window;
    std::unique_ptr<window::ChildWindow> child;
    bool                                 has_ended = false;

    // Everything outside the app's own code that ends it comes here: the app is asked first where it wants to be, and a
    // system's request that came with this one is held while it says not yet. Held weakly by a call left in the
    // platform's queue, which may outlive this run.
    const auto ask_to_end = std::make_shared<std::function<void()>>([&platform, &hooks, &options, &has_ended] {
        if (hooks.on_end_query && !options.is_smoke && !has_ended && hooks.on_end_query() == EndAnswer::kNotYet)
        {
            platform.HoldQuitFromOutside();
            return;
        }
        platform.Quit();
    });

    WindowOptions window_options;
    window_options.title              = name + "  v" + version;
    window_options.width              = root.width();
    window_options.height             = root.height();
    window_options.position           = position;
    window_options.menu_bar           = hooks.has_menu_bar;
    window_options.may_go_full_screen = hooks.may_go_full_screen;
    // The child window is told as well as the app: a GPU window swaps in step with the display in full screen.
    window_options.full_screen_changed = [&child, on_full_screen = hooks.on_full_screen](bool is_full_screen) {
        if (child)
        {
            child->SetFullScreen(is_full_screen);
        }
        if (on_full_screen)
        {
            on_full_screen(is_full_screen);
        }
    };
    window_options.closing = [&platform, asking = std::weak_ptr<std::function<void()>>(ask_to_end)] {
        platform.CallSoon([asking] {
            if (const auto ask = asking.lock())
            {
                (*ask)();
            }
        });
    };
    window_options.constrain = [minimum](gfx::PointF proposed) {
        return gfx::PointF{std::max(proposed.x, static_cast<float>(minimum.x)),
                           std::max(proposed.y, static_cast<float>(minimum.y))};
    };
    // Held to what fits the display it opens on, so a window sized on a larger display - or the first run's design
    // size on a small laptop - never opens past the screen; never below the least it may be.
    if (const gfx::PointI largest = platform.LargestContent(window_options); largest.x > 0 && largest.y > 0)
    {
        const int width  = std::max(minimum.x, std::min(root.width(), largest.x));
        const int height = std::max(minimum.y, std::min(root.height(), largest.y));
        if (width != root.width() || height != root.height())
        {
            root.SetBounds({width, height});
            window_options.width  = width;
            window_options.height = height;
        }
    }
    window_options.resized = [&root, &window, &child](int width, int height) {
        if (width == root.width() && height == root.height())
        {
            return;
        }
        root.SetBounds({width, height});
        if (child && window)
        {
            child->SetScale(window->Scale());
        }
    };
    window_options.rescaled = [&child](float scale) {
        if (child)
        {
            child->SetScale(scale);
        }
    };
    window = platform.OpenWindow(window_options);
    if (window)
    {
        child = make_child(window->Handle(), root, root.width(), root.height(), window->Scale(), platform.ChildLoop());
    }
    if (!child)
    {
        std::fprintf(stderr, "%s: no window to draw in - no display, or none Skia can draw on\n", name.c_str());
        return 1;
    }
    // A launch check proves the window draws, on a machine whose display may be asleep or not lit: a window nobody can
    // see is otherwise given no frames (docs/window/hidden-windows.md).
    if (options.is_smoke)
    {
        child->SetDrawsWhileHidden(true);
    }
    child->TakeDropsFor(window->Handle());
    if (hooks.has_menu_bar)
    {
        child->HandOnKeysTo(window->Handle());
    }
    if (hooks.on_child)
    {
        hooks.on_child(*child);
    }
    if (hooks.on_open)
    {
        hooks.on_open(*window);
    }
    if (hooks.opens_full_screen && !options.is_smoke && window->CanGoFullScreen())
    {
        // Once the loop runs: a Mac takes a window to its full-screen space only from a running application.
        platform.CallSoon([&window] {
            if (window)
            {
                window->EnterFullScreen();
            }
        });
    }

    int  drawn       = 0;
    bool is_quitting = false;
    child->SetFrameCallback([&, steps = view::FrameSteps{}]() mutable {
        if (has_ended)
        {
            return; // the app has ended, inside a terminate request that ends the process: it draws nothing more
        }
        const double seconds = steps.Next();
        if (hooks.on_frame)
        {
            hooks.on_frame(seconds);
        }
        if (options.is_smoke && !is_quitting && ++drawn >= options.smoke_frames)
        {
            is_quitting = true;
            platform.CallSoon([&platform] { platform.Quit(); });
        }
    });
    platform.SetQuitHandler([ask_to_end] { (*ask_to_end)(); });
    if (hooks.on_session_query)
    {
        platform.SetSessionQueryHandler(hooks.on_session_query);
    }
    // Files the system opens: handed over from here, once the window exists and just before the loop runs, so a
    // document that started the program reaches a product that has its window, never one that has none. An empty
    // callback sets nothing, and a platform with no such event ignores it.
    if (hooks.on_open_files)
    {
        platform.SetOpenFilesHandler(hooks.on_open_files);
    }
    const auto started = std::chrono::steady_clock::now();
    platform.StartTimer(1000 / 30, [&] {
        // A smoke run whose window draws nothing in twenty seconds has no display to draw on.
        if (options.is_smoke && drawn == 0 && std::chrono::steady_clock::now() - started > std::chrono::seconds(20))
        {
            platform.Quit();
        }
    });

    // The app's ending, once whichever way it comes: after the loop has returned, or from the platform where the
    // system ends the process without the loop returning - macOS's terminate request, answered inside AppKit's own
    // loop, and Windows' session end for an app with no session-end hook (AppPlatform::SetEndHandler).
    const auto end = [&] {
        if (has_ended)
        {
            return;
        }
        has_ended = true;
        if (hooks.on_end)
        {
            hooks.on_end(window ? std::optional<std::pair<int, int>>(window->Position()) : std::nullopt);
        }
    };
    platform.SetEndHandler(end);
    if (hooks.on_session_end)
    {
        platform.SetSessionEndHandler(hooks.on_session_end);
    }
    else if (hooks.on_end_query)
    {
        // A session ended by force: with no handler the platform runs the quit handler, which would ask.
        platform.SetSessionEndHandler([&platform, &end] {
            platform.Quit();
            end();
        });
    }

    const int code = platform.Run();
    end();
    platform.SetEndHandler(nullptr);
    child->SetFrameCallback(nullptr);
    platform.SetQuitHandler(nullptr);
    platform.SetSessionEndHandler(nullptr);
    platform.SetSessionQueryHandler(nullptr);
    if (hooks.on_open_files)
    {
        platform.SetOpenFilesHandler(nullptr); // the product's callback does not outlive the loop
    }
    child.reset();
    window.reset();
    if (options.is_smoke)
    {
        std::printf("%s: the window drew %d of %d frames\n", name.c_str(), drawn, options.smoke_frames);
        platform.FinishQuitFromOutside();
        return code != 0 ? code : (drawn >= options.smoke_frames ? 0 : 3);
    }
    // The app's ending has run: a terminate request still owed its reply, if any, may now end the process.
    platform.FinishQuitFromOutside();
    return code;
}
} // namespace reckless::app
