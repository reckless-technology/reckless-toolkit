# What the toolkit holds, its license files and its history

Moved here from `CLAUDE.md` so that it is read only when needed. The README is the toolkit for a reader (options,
targets, functions, suites).

## What is in it

The Reckless Technology toolkit: the C++20 library the company's products share (all of it in the namespace
`reckless`): JSON, text and the user's files (`core/`; `WriteWhole` is atomic and durable - fsync the temporary, rename,
fsync the folder, F_FULLFSYNC on macOS, FlushFileBuffers and write-through replace on Windows - and
`tests/check_write_order.cmake` reads that order from strace on Linux; with the CPU topology and thread pinning,
`CpuTopology.h`), the drawing layer (`gfx/`) and the series' look (`look/`), the views (`view/`) and the series' panel
(`panel/`), the child window on Skia (`window/`, `skia/`) - drawn with Skia's CPU raster, or on the GPU where a product
asks and links `reckless_window_gpu` (Ganesh on WGL on Windows, on Metal on macOS and on EGL on Linux, on the shared
seam: [window/gpu-drawing.md](window/gpu-drawing.md)) - an app's platform layer (`app/`), the audio device layer
(`audio/`, with the standing of the callback's thread for a consumer's own realtime threads:
`RealtimeThreadScope.h`), the controllers a program reads beside the keyboard (`input/`), the network (`net/`), the
update check every product runs (`update/`: the check, a product's description and the one factory its checker comes
from, and the Updates menu) and the license (`licence/`), with the artwork (`assets/`), the suites (`tests/`) and the
CMake helpers (`cmake/`). Every directory is an include directory and a header is included by its bare name
(`"View.h"`), so the include namespace is flat: a consumer names its own headers apart from the toolkit's.

## The device layer is native

Since 2026-10-25 every audio and MIDI API on every platform is a back end of the toolkit's own, behind the seam in
`audio/DeviceBackends.h` - CoreAudio and CoreMIDI, Windows Audio, ASIO and WinMM, ALSA, its sequencer and JACK - and
RtAudio and RtMidi, which the layer was first written on, are compiled into nothing. What is left is running the
hardware a CI runner lacks. The decision, each back end, and what was settled by measurement:
[audio/native-backends.md](audio/native-backends.md).

## The license files

The toolkit is public, free software under the GNU General Public License version 3 or later - copyright Jonny
Reckless. Three files carry that, and each holds one thing only: `COPYRIGHT` the copyright, the grant and what the
license does not cover, `LICENSE` the Free Software Foundation's text **byte for byte and nothing else** - a word of
our own above it and GitHub stops recognizing the license, reporting `NOASSERTION` instead of `GPL-3.0`, which is what
happened to the earlier private repository and is why the recital lives in `COPYRIGHT` - and `NOTICE` what of this is
another's and under what terms. The apps built on it are GPL too, and a GPL binary owes its user the whole of its
corresponding source: that is why this repository is public.

## History

**The history here starts at this repository's first commit** (2026-10-24), a snapshot of the toolkit as it then
stood, taken deliberately so that no private history was published. The development before that date lived in a
separate, since deleted repository; it shares no common ancestor with this one, so `git log --follow` does not reach
back through it, nor through the plugin suite's `common/`, from here. For anything before 2026-10-24 this repository
has nothing to read.
