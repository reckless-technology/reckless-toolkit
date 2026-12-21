# Skia (BSD-3-Clause), the 2D renderer the series' panels draw through - prebuilt, from the skia-pack releases, pinned
# by the release's tag (RECKLESS_SKIA_TAG, in cmake/ToolkitPins.cmake, which a product's notices name) and each
# archive's hash like every other fetch: macOS arm64 and x86_64 (lipo-ed into one set of universal libraries when the
# build is universal), Windows x64 (built for the static runtime, /MT, as the plugins are) and Linux x64. reckless_skia
# carries the headers, the libraries in link order and the platform's own libraries they need. The pack bundles
# HarfBuzz, ICU, libpng, zlib, expat, libjpeg-turbo, libwebp, wuffs, the DNG SDK and piex, and FreeType on Linux; of
# those a module links libpng and zlib, and FreeType on Linux - the canvas declines every image decoder but PNG's, so
# the other decoders' members are never loaded (gfx/skia/SkiaCanvas.cpp), and none of the pack's modules is on
# the link line, nor the expat, HarfBuzz and ICU under them.

set(skia_url "https://github.com/JetBrains/skia-pack/releases/download/${RECKLESS_SKIA_TAG}/Skia-${RECKLESS_SKIA_TAG}")

# The two licenses of what a module links that the pack does not carry, for a product's third-party notices (its script
# reads them from here): Skia's own, from the source tree of the commit the pack was built from, which its color
# management, skcms, shares; and the Chromium source tree's, at the revision the zlib commit Skia's DEPS names was
# copied from, which governs the SIMD routines in that zlib. Each a single file at its pinned commit, with its hash, not
# extracted.
reckless_fetch_content(skia_licence
    https://raw.githubusercontent.com/JetBrains/skia/${RECKLESS_SKIA_COMMIT}/LICENSE
    5f787c1dee3c56547f09ccc2906ab5f5293c4d8dd6c8654e573216c38e908dbd
    DOWNLOAD_NO_EXTRACT TRUE
    SOURCE_SUBDIR reckless-builds-this-itself)
reckless_fetch_content(chromium_licence
    https://raw.githubusercontent.com/chromium/chromium/${RECKLESS_CHROMIUM_COMMIT}/LICENSE
    368cca1106be99d39ecd32a38d8305585d802a475effb66380b91ffc9bcf709b
    DOWNLOAD_NO_EXTRACT TRUE
    SOURCE_SUBDIR reckless-builds-this-itself)
FetchContent_MakeAvailable(skia_licence chromium_licence)

function(reckless_fetch_skia name platform hash)
    reckless_fetch_content(${name} "${skia_url}-${platform}.zip" ${hash}
        SOURCE_SUBDIR reckless-builds-this-itself)
    FetchContent_MakeAvailable(${name})
    set(${name}_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

# The libraries, in the order a single-pass linker needs them: Skia, then what it bundles that a module links. None of
# the pack's modules: the meters' artwork is read by the series' own reader of its SVG (gfx/SvgArt.h) and a
# panel's text is drawn by Skia's core alone, so the SVG module, text shaping and paragraphs - and the expat, HarfBuzz
# and ICU under them - stay off the link line; and no image codec's but PNG's: the canvas declines the others
# (gfx/skia/SkiaCanvas.cpp), so nothing a module links needs libjpeg-turbo's, libwebp's or wuffs' archives.
set(skia_names skia png zlib)

if(APPLE)
    set(archs ${CMAKE_OSX_ARCHITECTURES})
    if(NOT archs)
        set(archs ${CMAKE_HOST_SYSTEM_PROCESSOR})
    endif()
    set(lib_dirs "")
    set(slice_hashes "")
    foreach(arch IN LISTS archs)
        if(arch STREQUAL "arm64")
            set(hash 5ec2f81f28bf79ce4b9fd744dd183b3f718cb72a742a8465ae44f395a7bfb411)
            reckless_fetch_skia(skia_macos_arm64 macos-Release-arm64 ${hash})
            set(include_root "${skia_macos_arm64_DIR}")
            list(APPEND lib_dirs "${skia_macos_arm64_DIR}/out/Release-macos-arm64")
            list(APPEND slice_hashes ${hash})
        elseif(arch STREQUAL "x86_64")
            set(hash 077513011356f9d96c596def3c5b292e43c705dc6902812daa82bc147303a9f4)
            reckless_fetch_skia(skia_macos_x64 macos-Release-x64 ${hash})
            set(include_root "${skia_macos_x64_DIR}")
            list(APPEND lib_dirs "${skia_macos_x64_DIR}/out/Release-macos-x64")
            list(APPEND slice_hashes ${hash})
        else()
            message(FATAL_ERROR "Skia: no prebuilt package for macOS ${arch}")
        endif()
    endforeach()
    list(LENGTH lib_dirs dir_count)
    set(skia_libraries "")
    if(dir_count EQUAL 1)
        foreach(n IN LISTS skia_names)
            list(APPEND skia_libraries "${lib_dirs}/lib${n}.a")
        endforeach()
    else()
        # A universal build: each library's slices joined once, at configure time, into a folder named for the slices'
        # archives - the pin's hashes - so a moved pin joins its own libraries in a kept tree rather than linking the
        # last pin's against the new pin's headers; a folder another pin joined is removed.
        string(SHA256 slices_key "${slice_hashes}")
        string(SUBSTRING "${slices_key}" 0 16 slices_key)
        set(universal "${CMAKE_BINARY_DIR}/skia-universal-${slices_key}")
        file(GLOB stale LIST_DIRECTORIES true "${CMAKE_BINARY_DIR}/skia-universal*")
        list(REMOVE_ITEM stale "${universal}")
        if(stale)
            file(REMOVE_RECURSE ${stale})
        endif()
        file(MAKE_DIRECTORY "${universal}")
        foreach(n IN LISTS skia_names)
            set(slices "")
            foreach(d IN LISTS lib_dirs)
                list(APPEND slices "${d}/lib${n}.a")
            endforeach()
            if(NOT EXISTS "${universal}/lib${n}.a")
                execute_process(COMMAND lipo -create ${slices} -output "${universal}/lib${n}.a"
                                RESULT_VARIABLE lipo_result)
                if(NOT lipo_result EQUAL 0)
                    message(FATAL_ERROR "Skia: lipo failed for lib${n}.a")
                endif()
            endif()
            list(APPEND skia_libraries "${universal}/lib${n}.a")
        endforeach()
    endif()
    set(skia_system "-framework CoreFoundation" "-framework CoreGraphics" "-framework CoreText"
                    "-framework CoreServices" "-framework ApplicationServices" "-framework Foundation")
elseif(WIN32)
    reckless_fetch_skia(skia_windows_x64 windows-Release-x64
                        50869b098a4f72f5843687093a1a8fdd94e5d61d98397024bb4e521227fedcba)
    set(include_root "${skia_windows_x64_DIR}")
    set(skia_libraries "")
    foreach(n IN LISTS skia_names)
        # The package names libpng's library as its own project does (libpng.lib) and the rest bare.
        if(n STREQUAL "png")
            set(n "lib${n}")
        endif()
        list(APPEND skia_libraries "${skia_windows_x64_DIR}/out/Release-windows-x64/${n}.lib")
    endforeach()
    set(skia_system opengl32 user32 gdi32 usp10 ole32 dwrite)
else()
    reckless_fetch_skia(skia_linux_x64 linux-Release-x64
                        895628ecaf8f60dee5b4c3b04574a290335408049110a008d79ad4668382a79b)
    set(include_root "${skia_linux_x64_DIR}")
    set(skia_libraries "")
    foreach(n IN LISTS skia_names)
        list(APPEND skia_libraries "${skia_linux_x64_DIR}/out/Release-linux-x64/lib${n}.a")
    endforeach()
    find_package(Freetype REQUIRED)
    find_package(Fontconfig REQUIRED)
    set(skia_system Freetype::Freetype Fontconfig::Fontconfig dl pthread)
endif()

add_library(reckless_skia INTERFACE)
target_include_directories(reckless_skia SYSTEM INTERFACE "${include_root}")
target_link_libraries(reckless_skia INTERFACE ${skia_libraries} ${skia_system})
target_compile_definitions(reckless_skia INTERFACE SK_RELEASE)

# The Canvas on Skia (gfx/skia), with a meter's artwork drawn on it - the document through the series' own reader of
# the meters' SVG (gfx/SvgArt.h), the shadow blurred by hand (SkiaArtwork) - and its suite.
add_library(reckless_gfx_skia STATIC "${RECKLESS_TOOLKIT_DIR}/gfx/skia/SkiaCanvas.cpp"
                                     "${RECKLESS_TOOLKIT_DIR}/gfx/skia/SkiaArtwork.cpp")
target_include_directories(reckless_gfx_skia PUBLIC "${RECKLESS_TOOLKIT_DIR}/gfx/skia")
target_link_libraries(reckless_gfx_skia PUBLIC reckless_common_gfx reckless_skia PRIVATE reckless_warnings)
set_target_properties(reckless_gfx_skia PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden
                                                   VISIBILITY_INLINES_HIDDEN ON)

if(RECKLESS_TOOLKIT_BUILD_TESTS)
    add_executable(reckless_skia_test tests/test_skia_canvas.cpp tests/test_skia_svg_and_fonts.cpp)
    target_link_libraries(reckless_skia_test PRIVATE reckless_gfx_skia reckless_common_look reckless_warnings
                                                     GTest::gtest_main)
    target_compile_definitions(reckless_skia_test PRIVATE RECKLESS_ASSETS_DIR="${RECKLESS_TOOLKIT_DIR}/assets"
                                                          RECKLESS_SVG_FIXTURES="${RECKLESS_TOOLKIT_DIR}/tests/svg")
    add_test(NAME skia COMMAND reckless_skia_test)

    # The views that show many lines (view/ListView.h) drawn on Skia in the series' look (panel/ListStyles.h), with
    # their review images when RECKLESS_SCREENSHOT_DIR is set.
    add_executable(reckless_list_text_views_test tests/test_list_text_views.cpp)
    target_link_libraries(reckless_list_text_views_test PRIVATE reckless_gfx_skia reckless_common_panel
                                                                reckless_warnings GTest::gtest_main)
    target_compile_definitions(reckless_list_text_views_test PRIVATE
        RECKLESS_ASSETS_DIR="${RECKLESS_TOOLKIT_DIR}/assets")
    add_test(NAME list_text_views COMMAND reckless_list_text_views_test)

    # A menu note (view/Menu.h) painted on Skia: its text's contrast with the menu's fill measured from the pixels.
    add_executable(reckless_menu_notes_test tests/test_menu_notes.cpp)
    target_link_libraries(reckless_menu_notes_test PRIVATE reckless_gfx_skia reckless_common_panel
                                                           reckless_warnings GTest::gtest_main)
    target_compile_definitions(reckless_menu_notes_test PRIVATE RECKLESS_ASSETS_DIR="${RECKLESS_TOOLKIT_DIR}/assets")
    add_test(NAME menu_notes COMMAND reckless_menu_notes_test)

    # The two promises of a window that paints a list of rectangles (window/RegionPaint.h, window/RetainedPicture.h),
    # held with no window at four scales: every pixel of every rectangle painted and none outside, and the views'
    # requests checked against two whole paints.
    add_executable(reckless_retained_picture_test tests/test_retained_picture.cpp)
    target_link_libraries(reckless_retained_picture_test PRIVATE reckless_gfx_skia reckless_window_headers
                                                                 reckless_warnings GTest::gtest_main)
    add_test(NAME retained_picture COMMAND reckless_retained_picture_test)

    # A window's own check of the views' requests (window/RedrawCheck.h), with no window: what it counts, what it keeps
    # between the frames it checks at, and what starts it again.
    add_executable(reckless_redraw_check_test tests/test_redraw_check.cpp)
    target_link_libraries(reckless_redraw_check_test PRIVATE reckless_gfx_skia reckless_window_headers reckless_warnings
                                                             GTest::gtest_main)
    add_test(NAME redraw_check COMMAND reckless_redraw_check_test)

    # A view's move of its kept pixels (View::MovePixels, window/PixelMove.h), with no window: the move in a surface's
    # pixels, and a RetainedPicture scrolled left and right at whole and fractional scales and interface zooms, each
    # moved frame the same bytes as a whole paint.
    add_executable(reckless_pixel_move_test tests/test_pixel_move.cpp)
    target_link_libraries(reckless_pixel_move_test PRIVATE reckless_gfx_skia reckless_window_headers reckless_warnings
                                                           GTest::gtest_main)
    add_test(NAME pixel_move COMMAND reckless_pixel_move_test)
endif()

# The child window that shows a panel in a host's window on Skia (window/: an NSView on macOS, an HWND on Windows, an
# X11 window on the host's run loop on Linux). reckless_window_api is its header alone, for an adapter - the window's
# headers (reckless_window_headers: the shell, which offers the machine's license and the update check) with the
# canvas on Skia; reckless_window the window compiled once, for the tools; a plug-in module takes the window through
# reckless_module_window().
add_library(reckless_window_api INTERFACE)
target_link_libraries(reckless_window_api INTERFACE reckless_gfx_skia reckless_window_headers)

if(APPLE)
    set(RECKLESS_WINDOW_SOURCE "${RECKLESS_TOOLKIT_DIR}/window/mac/WindowMac.mm" CACHE INTERNAL "")
    # CoreVideo is the display link a Mac below 14 paces a frame callback on (ChildWindow::SetFramePacing); Core
    # Animation's, from 14, is QuartzCore's.
    set(reckless_window_system "-framework AppKit" "-framework CoreVideo" "-framework QuartzCore"
                               "-framework UniformTypeIdentifiers")
elseif(WIN32)
    set(RECKLESS_WINDOW_SOURCE "${RECKLESS_TOOLKIT_DIR}/window/win/WindowWin.cpp" CACHE INTERNAL "")
    set(reckless_window_system user32 gdi32)
else()
    find_package(X11 REQUIRED)
    set(RECKLESS_WINDOW_SOURCE "${RECKLESS_TOOLKIT_DIR}/window/linux/WindowLinux.cpp" CACHE INTERNAL "")
    # libXpresent and libXrandr, the display's clock (window/linux/DisplayClockLinux.h), are opened by name at run time
    # and never linked; only their headers are needed, and a build without them has no clock. dlopen is libc's from
    # glibc 2.34, libdl's before it.
    # libXext carries MIT-SHM, which the CPU raster is put on screen with (window/linux/SharedRaster.h); the window
    # keeps XPutImage where the server cannot read it, but the library is linked.
    set(reckless_window_system X11::X11 X11::Xext ${CMAKE_DL_LIBS})
endif()
# The platform's libraries ride on the window's interface, linked here, where X11's imported target was found: a
# module takes the window from its own directory (reckless_module_window), where that target is not known.
target_link_libraries(reckless_window_api INTERFACE ${reckless_window_system})

add_library(reckless_window STATIC "${RECKLESS_WINDOW_SOURCE}")
target_link_libraries(reckless_window PUBLIC reckless_window_api PRIVATE reckless_warnings)
if(APPLE)
    target_compile_options(reckless_window PRIVATE -fobjc-arc)
endif()
set_target_properties(reckless_window PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden
                                                 VISIBILITY_INLINES_HIDDEN ON)

# The GPU back end a product links to have its window drawn on the GPU (window/GpuDrawingBackend.h,
# ChildWindow::SetDrawing, docs/window/gpu-drawing.md): on Windows Skia's Ganesh on WGL, on macOS Ganesh on Metal,
# elsewhere none yet. A library of its own because Ganesh is about 1.8 MB of a binary and makes opengl32.dll a library
# the binary loads as it starts (a Lenovo laptop, 2026-11-07): a product that never asks - every plug-in, loaded into a
# host's process - links the window alone and carries none of it. Ganesh's GL is compiled into the pack's skia.lib
# beside its Direct3D, whose objects it shares a link with, so the link line takes d3d12 and d3dcompiler as well;
# nothing of either is called, and neither becomes a library the binary loads (dxgi is not needed at all). On macOS the
# pack's libskia.a carries Ganesh's Metal in both slices, and the back end takes Metal itself - which only a binary
# linking it then names, as the window's suite holds with otool - and QuartzCore, whose CAMetalLayer the frames are
# presented in.
if(WIN32)
    add_library(reckless_window_gpu STATIC "${RECKLESS_TOOLKIT_DIR}/window/win/GpuDrawingWin.cpp"
                                         "${RECKLESS_TOOLKIT_DIR}/window/GpuSurfacePresenter.cpp")
    target_link_libraries(reckless_window_gpu PUBLIC reckless_window_api opengl32 d3d12 d3dcompiler
                                              PRIVATE reckless_warnings)
elseif(APPLE)
    add_library(reckless_window_gpu STATIC "${RECKLESS_TOOLKIT_DIR}/window/mac/GpuDrawingMac.mm"
                                         "${RECKLESS_TOOLKIT_DIR}/window/GpuSurfacePresenter.cpp")
    set_source_files_properties("${RECKLESS_TOOLKIT_DIR}/window/mac/GpuDrawingMac.mm" PROPERTIES COMPILE_OPTIONS
                                -fobjc-arc)
    target_link_libraries(reckless_window_gpu PUBLIC reckless_window_api "-framework Metal" "-framework QuartzCore"
                                              PRIVATE reckless_warnings)
else()
    # Linux: Ganesh on desktop GL through EGL on the window's own X11 connection, every GL function EGL's to give
    # (window/linux/GpuDrawingLinux.cpp). Skia's GL context maker in the pack's libskia.a shares an object with its
    # GLX interface, so libGLX goes on the link line beside libEGL, as d3d12 does on Windows: nothing of it is called,
    # and libGL itself is not linked. Where libEGL's development files are not found (libegl-dev, which brings
    # libGLX's) the back end is none, as it was, so a product that links this library still configures on a machine
    # without them - and says so here. Found by hand rather than through FindOpenGL, which makes its EGL target only
    # where libOpenGL's files are found too (CMake 3.28), and this needs nothing of those.
    find_path(RECKLESS_EGL_INCLUDE_DIR EGL/egl.h)
    find_library(RECKLESS_EGL_LIBRARY EGL)
    find_library(RECKLESS_GLX_LIBRARY GLX)
    if(RECKLESS_EGL_INCLUDE_DIR AND RECKLESS_EGL_LIBRARY AND RECKLESS_GLX_LIBRARY)
        set(RECKLESS_WINDOW_GPU_EGL ON)
        add_library(reckless_window_gpu STATIC "${RECKLESS_TOOLKIT_DIR}/window/linux/GpuDrawingLinux.cpp"
                                             "${RECKLESS_TOOLKIT_DIR}/window/GpuSurfacePresenter.cpp")
        target_include_directories(reckless_window_gpu SYSTEM PRIVATE "${RECKLESS_EGL_INCLUDE_DIR}")
        # libGLX kept whatever its place on a product's line: under --as-needed, Ubuntu's default, a shared library is
        # linked only where something before it on the line needs it, and CMake puts it before libskia.a, whose
        # objects are what need it - Sentinel's link dropped it and failed on glXGetProcAddress.
        target_link_libraries(reckless_window_gpu PUBLIC reckless_window_api "${RECKLESS_EGL_LIBRARY}"
                                                  "-Wl,--push-state,--no-as-needed" "${RECKLESS_GLX_LIBRARY}"
                                                  "-Wl,--pop-state" PRIVATE reckless_warnings)
    else()
        message(STATUS "reckless_window_gpu: no EGL found (libegl-dev), so no GPU back end on Linux: a window asked "
                       "for the GPU draws with the CPU raster")
        add_library(reckless_window_gpu STATIC "${RECKLESS_TOOLKIT_DIR}/window/GpuDrawingNone.cpp")
        target_link_libraries(reckless_window_gpu PUBLIC reckless_window_api PRIVATE reckless_warnings)
    endif()
endif()
set_target_properties(reckless_window_gpu PROPERTIES POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden
                                                     VISIBILITY_INLINES_HIDDEN ON)

# A window of the platform's own for a suite to attach an editor to (tests/TestHostWindow.h): AppKit's
# on macOS, X11's on Linux - on the display a suite runs under, Xvfb's on the Linux runner through xvfb-run - and none
# on Windows, whose runners are services on a window station that shows nothing: a window made there is never visible.
if(RECKLESS_TOOLKIT_BUILD_TESTS)
    if(APPLE)
        add_library(reckless_test_host_window STATIC "${RECKLESS_TOOLKIT_DIR}/tests/TestHostWindowMac.mm")
        target_compile_options(reckless_test_host_window PRIVATE -fobjc-arc)
        target_link_libraries(reckless_test_host_window PUBLIC "-framework AppKit" PRIVATE reckless_warnings)
        target_include_directories(reckless_test_host_window PUBLIC "${RECKLESS_TOOLKIT_DIR}/tests")
    elseif(WIN32)
        add_library(reckless_test_host_window INTERFACE)
        target_include_directories(reckless_test_host_window INTERFACE "${RECKLESS_TOOLKIT_DIR}/tests")
    else()
        add_library(reckless_test_host_window STATIC "${RECKLESS_TOOLKIT_DIR}/tests/TestHostWindowLinux.cpp")
        target_link_libraries(reckless_test_host_window PUBLIC X11::X11 PRIVATE reckless_warnings)
        target_include_directories(reckless_test_host_window PUBLIC "${RECKLESS_TOOLKIT_DIR}/tests")
    endif()

    # The child window's own suite (tests/test_child_window.cpp): on Linux, on a display, the files a desktop drags over
    # an app's top-level window taken by the child window that fills it, through XDND's proxy - run with the window
    # suites under xvfb-run; on macOS a scroll saying whether the system inverted the device's direction; on every
    # platform the paths of a drag source's URI list (window/UriList.h), and the raw keys an owner may ask the window
    # for (window/RawKey.h) driven through the platform's own key events, with the macOS half in
    # tests/test_child_window_mac.mm. Named for its CTest, apart from a product's window suites.
    set(child_window_sources tests/test_child_window.cpp)
    if(APPLE)
        list(APPEND child_window_sources tests/test_child_window_mac.mm)
    endif()
    add_executable(reckless_child_window_test ${child_window_sources})
    target_link_libraries(reckless_child_window_test PRIVATE reckless_window reckless_test_host_window reckless_warnings
                                                             GTest::gtest_main)
    if(APPLE)
        target_compile_options(reckless_child_window_test PRIVATE -fobjc-arc)
    endif()
    add_test(NAME child_window COMMAND reckless_child_window_test)
    # TIMEOUT: a window suite once hung for two hours with no bound (vst-plugins CI, 2026-11-16). Twice the slowest run
    # measured in green CI of this repository and vst-plugins on Linux, Windows and macOS (12.98 s, on Windows (MSVC) in this repository's run 43642585588), 25.96 s, rounded up to 30.
    set_tests_properties(child_window PROPERTIES LABELS window RESOURCE_LOCK display TIMEOUT 30)

    # The child window kept on a list of rectangles (ChildWindow::SetRedraw, window/DirtyRegion.h), on Linux under
    # xvfb-run and on Windows (tests/test_redraw_window_win.cpp): what a window not asked paints, what one asked paints,
    # damage from the system (an Expose; a part invalidated from outside), a show and the window's own check.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR WIN32)
        if(WIN32)
            set(redraw_window_source tests/test_redraw_window_win.cpp)
        else()
            set(redraw_window_source tests/test_redraw_window.cpp)
        endif()
        add_executable(reckless_redraw_window_test ${redraw_window_source})
        target_link_libraries(reckless_redraw_window_test PRIVATE reckless_window reckless_test_host_window
                                                                  reckless_warnings GTest::gtest_main)
        add_test(NAME redraw_window COMMAND reckless_redraw_window_test)
        set_tests_properties(redraw_window PROPERTIES LABELS window RESOURCE_LOCK display TIMEOUT 30)
    endif()

    # The child window kept on a list of rectangles on macOS (tests/test_redraw_window_mac.mm): the same rows, each run
    # twice. The Offscreen suite puts the window's view in a view that is in no window and draws it as AppKit would, so
    # nothing reaches a screen and it runs with the suites that open no window; the OnScreen suite is the same rows in
    # a window on the display, AppKit asking for the draw, so it is a window suite.
    if(APPLE)
        add_executable(reckless_redraw_window_test tests/test_redraw_window_mac.mm)
        target_link_libraries(reckless_redraw_window_test PRIVATE reckless_window reckless_test_host_window
                                                                  reckless_warnings GTest::gtest_main)
        target_compile_options(reckless_redraw_window_test PRIVATE -fobjc-arc)
        add_test(NAME redraw_window_offscreen COMMAND reckless_redraw_window_test
                                                      --gtest_filter=RedrawWindowMacOffscreen.*)
        set_tests_properties(redraw_window_offscreen PROPERTIES TIMEOUT 30)
        add_test(NAME redraw_window COMMAND reckless_redraw_window_test --gtest_filter=RedrawWindowMacOnScreen.*)
        set_tests_properties(redraw_window PROPERTIES LABELS window RESOURCE_LOCK display TIMEOUT 30)
    endif()

    # The child window's raster put on screen through MIT-SHM (tests/test_shared_raster.cpp), on Linux under xvfb-run:
    # the pixels read back through the segment and with it forced off, a resize, the wait for the server's completion
    # and a segment the server cannot attach; and the frame reaching the window in one copy
    # (window/linux/FramePixmap.h), as the server's DAMAGE extension reports it through libXdamage, opened by name.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_executable(reckless_shared_raster_test tests/test_shared_raster.cpp)
        target_link_libraries(reckless_shared_raster_test PRIVATE reckless_window reckless_test_host_window
                                                                  reckless_warnings GTest::gtest_main ${CMAKE_DL_LIBS})
        add_test(NAME shared_raster COMMAND reckless_shared_raster_test)
        set_tests_properties(shared_raster PROPERTIES LABELS window RESOURCE_LOCK display TIMEOUT 60)
    endif()

    # The child window drawn on the GPU (tests/test_gpu_window.cpp), apart from the window's own suite because it links
    # the GPU's back end, which that suite must not: it holds a window that carries none of it. On Windows, a known
    # frame drawn on the GPU and read back off the canvas and off the screen, at other scales, through a lost GPU and
    # into the fallback, each GPU case skipped with the window's reason where this machine's GL will not draw (CI's);
    # on macOS (tests/test_gpu_window_mac.mm, Objective-C++ to reach the Metal layer and its drawables) the same frame
    # read back off the canvas and off the drawable presented, each GPU case skipped where the Mac has no Metal device
    # driving its display; elsewhere the request answered with the CPU raster. Shows windows, so with the window suites.
    set(gpu_window_sources tests/test_gpu_window.cpp)
    if(APPLE)
        list(APPEND gpu_window_sources tests/test_gpu_window_mac.mm)
    endif()
    add_executable(reckless_gpu_window_test ${gpu_window_sources})
    target_link_libraries(reckless_gpu_window_test PRIVATE reckless_window reckless_window_gpu
                                                           reckless_test_host_window reckless_warnings
                                                           GTest::gtest_main)
    if(WIN32)
        # The screen read back through Desktop Duplication, which sees a GL window's swapped frame as GDI does not.
        target_link_libraries(reckless_gpu_window_test PRIVATE d3d11 dxgi)
    elseif(APPLE)
        target_compile_options(reckless_gpu_window_test PRIVATE -fobjc-arc)
    endif()
    add_test(NAME gpu_window COMMAND reckless_gpu_window_test)
    # TIMEOUT: a window suite once hung for two hours with no bound (vst-plugins CI, 2026-11-16). Twice the slowest run
    # measured in green CI of this repository and vst-plugins on Linux, Windows and macOS (8.52 s, on macOS in this repository's run 43642585588 (vst-plugins' Windows peaks at 8.00 s)), 17.04 s, rounded up to 20.
    set_tests_properties(gpu_window PROPERTIES LABELS window RESOURCE_LOCK display TIMEOUT 20)
    if(RECKLESS_WINDOW_GPU_EGL)
        # Linux's half holds that the back end it links is EGL's, and loads libEGL (the window suite's control).
        target_compile_definitions(reckless_gpu_window_test PRIVATE RECKLESS_GPU_EGL)
        # Its partial-present cases make a GL context of their own through EGL, on swap chains of their own, and a
        # presenter straight from the back end (GpuPresenterLinux.h) to measure its present alone.
        target_include_directories(reckless_gpu_window_test SYSTEM PRIVATE "${RECKLESS_EGL_INCLUDE_DIR}")
        target_include_directories(reckless_gpu_window_test PRIVATE "${RECKLESS_TOOLKIT_DIR}/window/linux")
        # The same suite again with a software GL named (RECKLESS_GPU_DRAWING=software, window/GpuDrawing.h) and Mesa
        # told to give llvmpipe, so that on a machine with no GPU - CI's runners, under Xvfb - the context, the surface,
        # the frame, the readback, the loss handling and the comparison with the CPU raster all run, where the test
        # above skips them with the window's reason. It proves the code path, not a driver and not a speed. On a
        # machine whose EGL is not Mesa's (NVIDIA's ignores LIBGL_ALWAYS_SOFTWARE, and glvnd fixes its vendor at the
        # process's first EGL call) the cases that need llvmpipe skip: start the test with
        # __EGL_VENDOR_LIBRARY_FILENAMES set to Mesa's vendor file to run them. Not under the sanitizers
        # (.github/workflows/build.yml): Mesa's and LLVM's own code is not ours to run under them, nothing suppressed.
        add_test(NAME gpu_window_software COMMAND reckless_gpu_window_test)
        set_tests_properties(gpu_window_software PROPERTIES
            LABELS window RESOURCE_LOCK display TIMEOUT 40
            ENVIRONMENT "RECKLESS_GPU_DRAWING=software;LIBGL_ALWAYS_SOFTWARE=1;GALLIUM_DRIVER=llvmpipe")
    endif()
endif()

# reckless_module_window(<target>): the child window inside one plug-in module, compiled into it. On macOS the window's
# NSView subclass is registered as the module first makes a view, under the name given here for the module
# (RecklessPanelView_<target>) and the address of the loaded image: the Objective-C runtime finds one class per name in
# a process, so of two images sharing a name - a plug-in's VST3 and its AU in one host, or two versions of one module -
# a lookup by the name, as key-value observing makes, would take one image's class for the other's views, and lose it
# when that image is unloaded. On Windows the window class is already the module's own (named from its handle), and X
# has no class registry, but the window is compiled in the same way on every platform.
function(reckless_module_window target)
    target_sources(${target} PRIVATE "${RECKLESS_WINDOW_SOURCE}")
    string(MAKE_C_IDENTIFIER "${target}" tag)
    target_compile_definitions(${target} PRIVATE RECKLESS_PANEL_VIEW=RecklessPanelView_${tag})
    target_link_libraries(${target} PRIVATE reckless_window_api)
    if(APPLE)
        set_property(SOURCE "${RECKLESS_WINDOW_SOURCE}" TARGET_DIRECTORY ${target} APPEND PROPERTY COMPILE_OPTIONS
                     -fobjc-arc)
    endif()
endfunction()
