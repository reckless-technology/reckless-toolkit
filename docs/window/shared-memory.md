# The CPU raster put on screen through shared memory (Linux)

The Linux child window rasters the view tree with Skia into a buffer the size of the window and puts what changed on
screen. Put with `XPutImage`, every pixel goes down the connection to the X server: a whole 3840 x 2160 frame is 33 MB
the window thread writes into a socket. With the **MIT-SHM** extension the buffer lives in a segment of shared memory
the server attaches and reads in place, so the put is a request of a few dozen bytes. The code is
`window/linux/SharedRaster.h`, used by `window/linux/WindowLinux.cpp`; it is on by default, and nothing else in the
window changes: Skia draws into the segment exactly as it drew into the vector it replaces.

## What the window does

- **One segment, sized to the raster**: `SharedRaster::Create` makes it (`shmget`, `shmat`), has the server attach it
  (`XShmAttach`) and wraps it in an `XImage` (`XShmCreateImage`) with the same layout as before (B, G, R, A in memory,
  32 bits a pixel, `LSBFirst`), then marks it for removal, so the system frees it when the last of the two ends lets go
  and a crash leaves none behind. The segment is zero when made, as the vector was.
- **Put with `XShmPutImage`**, the same rectangles at the same places as the `XPutImage` it replaces, so the pixels on
  screen are the same ones. The **last put of each frame** asks for the completion event (`send_event` true): the server
  takes requests in order, so the last one's event says it has read all of them, and a frame of many rectangles hears
  one event, not many.
- **No drawing until the server has read**: the server reads the segment when it reaches a put in its queue, not when
  the put is sent, so a paint made in between would be shown half made. A frame that finds the last put's completion
  still unheard **waits for it** (`SharedRaster::WaitForCompletion`, an `XIfEvent` that leaves every other event queued)
  before it draws. In the ordinary case the event was read by the loop long before the next frame and the wait costs
  nothing; `RedrawCounts::completion_waits` counts the frames that did wait.
- **One segment, not two.** Two segments to alternate would let a frame draw while the server reads the other, but the
  window paints only the rectangles that changed into a raster that still holds the last frame, so a second segment
  would be a copy of the first to bring up to date, which is the cost this removes. The wait is the cheaper rule.
- **A resize** (a new scale) makes a new segment: the old one is waited for, detached by the server (`XShmDetach`, then
  an `XSync`) and only then by the window, and the whole window is painted again into the new one.
- **Close** waits for the last put, detaches, and frees the segment before the window goes.

## When it falls back to `XPutImage`, silently

`SharedRaster::Create` answers false, and the window uses its vector and `XPutImage` as it always did, saying nothing,
when:

- **`RECKLESS_X_SHM=off`** is set in the environment (for comparing the two with nothing rebuilt, and for a server that
  misdraws the shared one);
- the display is **not this machine's own socket** (`:N` or `unix:N`; a named host, even this one's, is left to
  `XPutImage`, because a server somewhere else would attach whatever segment of its own has the same number);
- the server **has no MIT-SHM**;
- the segment **cannot be made** (`shmget` or `shmat` refuses), or the server's **attach is refused** (`XShmAttach`
  answers with an X error when the server may not read the segment, a server under another user, say). The error is
  caught by a handler installed for that one call and put back, after an `XSync` that gives every earlier error to the
  handler that was there for it; any error that is not the attach's goes to that handler.

It is the same picture, a little slower.

## What is held, and where

`skia/tests/test_shared_raster.cpp` (CTest `shared_raster`, a window suite, under `xvfb-run`, whose server offers
MIT-SHM): the window's pixels read back with `XGetImage` equal a whole paint of the tree, through the segment and with
`RECKLESS_X_SHM=off`; a series of resizes leaves no stale pixels and no wrong stride; the server has read the last put
by the time its completion is heard (memory drawn in after the wait is not on screen); a frame drawn with no event read
since the last put waits; a refused attach reaches no error handler and the next try is not spoiled; and the display
names a machine's own socket are told from others.

**Not held**: a display that is really remote or under another user (the refused attach is held by a segment the server
is given no way to find, a stand-in); a server that offers no MIT-SHM (run by hand once against
`Xvfb -extension MIT-SHM`: the `redraw_window` suite, which reads the window back against a whole paint, passes there on
`XPutImage`, saying nothing; no suite holds it in CI); and a real X server on real hardware or under a compositor, where the server
may read a put later than Xvfb does.

## Measured

A whole 3840 x 2160 frame, put 60 times in alternating rounds of `XPutImage` and `XShmPutImage` (seven rounds each, the
same bytes), on a Lenovo Legion Pro 5 16IRX8 (Intel Core i9-13900HX), Linux Mint 22.3 (kernel 7.0), Xvfb 2:21.1.12 at
3840 x 2160 x 24, 2026-12-12, median of the rounds' medians and the spread of the rounds' medians:

| | `XPutImage` | `XShmPutImage` |
|---|---|---|
| the window thread's time in the put and its flush | 3.60 ms (3.52 to 3.64) | 0.007 ms (0.007 to 0.008) |
| the whole put, to the server having read it | 3.61 ms (3.53 to 3.66) | 2.53 ms (2.52 to 2.59) |

A second set of seven rounds gave 3.60 / 3.63 ms and 0.007 / 2.53 ms. The window thread's copy is the put call itself
for `XPutImage` (it writes the pixels into the socket and returns when the server has taken them), and the shared put
returns at once; the server's own read still takes about 2.5 ms, which no longer holds the window thread. This
reproduces the earlier spike's 3.31 to 2.30 ms in direction and size (this machine's figures are about 9 % higher).
These are Xvfb's figures: **a real X server and a compositor were not measured**, and a real server's read of the
segment, its copy to the screen and a compositor's own copy will differ.
