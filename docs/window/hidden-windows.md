# A window nobody can see draws nothing

A window that is minimized, unmapped, ordered out or fully covered used to go on requesting frames and rasterizing
them: on macOS one consumer's main thread spent about 90 % of a core drawing a minimized window. A window nobody can
see needs no frames. The rule is in `window/VisibilityGate.h`, apart from every platform, and each window keeps one.

## The rule

While a window is **not visible**:

- **no frames are requested**: the platform's frame timer is slowed to a watch (250 ms,
  `VisibilityGate::kHiddenWatchMilliseconds`) and the display clock or link is stopped, where there is one;
- **nothing is drawn**: a redraw request (`Invalidate`, `Repaint`) is **remembered, as one draw owed** however many
  arrive, and not drawn;
- **as it becomes visible again it draws once, at once, the whole window**, whether or not anything was invalidated
  meanwhile (what the screen holds of a hidden window is not known to be current).

Only drawing is gated. Input, audio, the app's own timers (`AppPlatform::StartTimer`) and posted calls
(`CallSoon`) go on exactly as before. What is drawn, and how, is unchanged: there are no dirty rectangles or caches
here; a visible window draws as it always did.

## The frame callback while hidden

`ChildWindow::SetFrameCallback`'s callback is for what moves on its own (a lamp, a meter): while hidden there is
nothing to move for, so **by default it is not called at all**, and it is called again from the first tick after the
window shows. An app whose callback also carries work it cannot move asks for a slow one,
`ChildWindow::SetHiddenFrameInterval(milliseconds)` - held to at least 250 ms - and whatever the callback invalidates
meanwhile is remembered, not drawn. `0` is the default and means never.

On macOS a product that already asked for frames off a screen (`FrameRequest::keeps_frames_off_screen`) keeps its frame callback while hidden, as it always has, and the window keeps reporting why its display link fell silent; nothing is drawn.

An app can ask `ChildWindow::IsVisibleOnScreen()` to skip its own work, such as meter ballistics, while nobody looks.
It is tracked from the platform's signals and costs no call to the system.

## Drawing while hidden, on request

`ChildWindow::SetDrawsWhileHidden(true)` bypasses the gate for drawing and frames on every platform, **default off**.
It is for a launch check or a capture that has to draw with nothing on a screen: on a machine whose display is asleep,
or whose session is not lit, every window is "not visible" and a launch check that counts drawn frames would see none.
**An app's launch check should set it.** The app shell (`RunApp`) does for `--smoke`, and for nothing else.
`IsVisibleOnScreen()` still tells the truth, and turning the opt-in on draws the whole window again.

**From outside the process:** a window made while the environment variable `RECKLESS_DRAW_WHILE_HIDDEN` is `1` starts
with the opt-in on, as if `SetDrawsWhileHidden(true)` had been called. It is read once, when the window's gate is made
(`VisibilityGate`, shared by every platform), never per frame; unset, or any value but `1`, changes nothing, and a
`SetDrawsWhileHidden` call made after creation still wins. It exists because a separate host process (an audio-unit view
tool, a plugin test host) cannot call into a plugin's own static copy of the toolkit: the host sets the variable for the
plugin it loads, for a consumer's ctest with the `ENVIRONMENT` test property, on a CI machine whose display is not lit.

## Each platform's signal

| Platform | Signal | Notes |
|---|---|---|
| macOS | `NSWindowDidChangeOcclusionStateNotification` (`occlusionState & NSWindowOcclusionStateVisible`), `NSWindowDidMiniaturizeNotification`, `NSWindowDidDeminiaturizeNotification` | Read as `Showing()` (ordered in, not miniaturized, no hidden ancestor) and the occlusion bit. A window that is only partly covered is visible. |
| Windows | `WM_SIZE` and `WM_SHOWWINDOW`, `IsIconic` of the top-level, DWM cloaking (`DWMWA_CLOAKED`, looked up, never linked) | A child window is not sent `SIZE_MINIMIZED` when its top-level is minimized, so the visibility is also read at each frame tick, and at the hidden watch's. |
| X11 | `UnmapNotify`/`MapNotify` on the window and on the window it sits in; `WM_STATE` IconicState or `_NET_WM_STATE_HIDDEN` on the host's window, read on `PropertyNotify`; `VisibilityNotify` `VisibilityFullyObscured` | Each signal re-reads whether the window is viewable and not iconic. **Coverage is never worked out from the windows above**, and nothing polls: a false hidden freezes a window a person can see, which is far worse than drawing a hidden one, and geometry goes wrong with shaped or transparent windows, compositors, panels, other monitors and other workspaces. Under a compositor `VisibilityFullyObscured` never comes, and a covered window is drawn; unmapped and iconic are the cases that hold. |

There is no Wayland backend in the toolkit.

A window kept on a list of rectangles ([redraw.md](redraw.md)) keeps what was asked while hidden in its list, as it kept
the one rectangle, and is set whole as it shows: it is still drawn whole, once, as it becomes visible.

## What is held where

`tests/test_visibility_gate.cpp` holds the rule against a fake platform on every platform: hidden then invalidated
many times then shown draws exactly once; visible draws as before; no frames requested and no callback while hidden;
the hidden interval, and the opt-in to draw while hidden. `skia/tests/test_child_window.cpp` unmaps a real X11 top-level under Xvfb and checks no paint
and no frame callback happen, and that mapping it again draws once. The macOS and Windows backends are written from
the platforms' documentation and built, not run by hand, by CI.
