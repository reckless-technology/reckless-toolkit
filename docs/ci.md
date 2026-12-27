# CI and release signing

Moved here from `CLAUDE.md`.

## CI

`.github/workflows/build.yml`, on GitHub's hosted images, each pinned - `ubuntu-24.04`, `windows-2025` (MSVC through
vswhere and `VsDevCmd.bat`) and `macos-15`, a fresh machine forevery job. This repository is public, and the
organization's self-hosted pool does not serve public repositories (a job queued for it would wait forever); the
workflow's opening comment says so. The hosted Linux kernel has no sound support - or, on some images, sound but no
snd-aloop in its build configuration - so `tools/audio-test-devices.sh` installs the ALSA and JACK headers - the back
ends compile - and the device suites are left out there (`RECKLESS_AUDIO_DEVICES=none`; a self-hosted machine whose
kernel lacks snd-aloop fails instead, [audio/device-tests.md](audio/device-tests.md)): the Linux device suites run on a
developer's machine and in the plugin suite's CI, on the organization's own runners.

Jobs:

- `changes`: the commits' identity, `check-docs.py --tracked`, and whether code changed.
- `linux`: gcc, every suite, the device suite with `RECKLESS_AUDIO_REQUIRE=ALSA,JACK` after
  `tools/audio-test-devices.sh` wherever the kernel has sound, the window suites under `tools/ci/with-display.sh`
  (`xvfb-run`) with `RECKLESS_REQUIRE_WINDOW`.
  The GPU window's suite then runs a second time, `gpu_window_software`, with a software GL named
  (`RECKLESS_GPU_DRAWING=software`) and `RECKLESS_REQUIRE_GPU=1`, on Mesa's llvmpipe under the same Xvfb, which the
  `cpp` action makes sure the runner has (`libegl-mesa0`, `libgl1-mesa-dri`; a missing `50_mesa.json` vendor file stops
  the job with the apt line). The first run skips the GPU cases with the window's reason on these runners; this one runs
  them, and its first failure is a runner that gave no llvmpipe. **What it reaches**: the EGL back end's whole path -
  the display and device probes, config, context, surface, Skia's context, the frame, the readback, the loss handling
  and the fallback - on a software device, and the partial present at llvmpipe's one age, 1, through the window, with
  older back buffers on swap chains of the suite's own
  ([window/gpu-drawing.md](window/gpu-drawing.md#presenting-only-what-changed)).
  **What it cannot**: a driver's own behavior (NVIDIA's and Intel's EGL, the robust-context reset on real hardware,
  `EGL_EXT_buffer_age`'s rotation on a real swap chain, a swap that puts only its damage), a speed, and the
  Windows and macOS back ends (the hosted Windows image's GL is Windows' own 1.1, which `kGlTooOld` refuses; macOS's
  runs on the images' Metal in the macOS job). None of `window/` is in the coverage job's filter, so none of this is
  counted in a percentage, and no floor holds them. Measured once with `gcovr` over a local build of the one suite
  (x86-64 Linux, Mesa 25.2.8 llvmpipe, 2026-12-11): `window/linux/GpuDrawingLinux.cpp` 171 of 209 lines (81 %) and
  `window/GpuSurfacePresenter.cpp` 48 of 66 (73 %); the lines left are the refusals of an EGL with no extension, a
  failed query or a failed allocation, and the robust-context reset, which a real driver gives.
  The window suites also include `shared_raster` (`skia/tests/test_shared_raster.cpp`): the CPU raster put through
  MIT-SHM on Xvfb, which offers the extension, read back pixel for pixel, with the same frame through `XPutImage`
  (`RECKLESS_X_SHM=off`), a resize, the wait for the completion event and a refused attach ([shared-memory.md](window/shared-memory.md)); the `cpp` action installs `libxext-dev` for it. What it cannot reach: a server that is
  remote or runs as another user, one with no MIT-SHM, a real X server's and a compositor's timing, and so the speed.
  None of it is in the coverage job's filter either.
- `sanitizers`: gcc 13 at `-O2` with `-fsanitize=address,undefined -fno-omit-frame-pointer` on every compile and link,
  the toolkit's `-Werror` warnings on its own targets, every target built, every suite run except the device suite
  (`audio_devices`, which needs real devices), the window suites under `tools/ci/with-display.sh` but
  `gpu_window_software` (Mesa's and LLVM's own code would run under the sanitizers with nothing suppressed).
  `ASAN_OPTIONS` and `UBSAN_OPTIONS` make any report fail the run, and nothing is suppressed. UBSan's `vptr` check
  alone is off: the prebuilt Skia has no RTTI, so the check cannot link. It catches what only a sanitizer build raises,
  as #177's false `-Warray-bounds` in `JackDevice.cpp` was.
- `windows`: MSVC, `RECKLESS_AUDIO_REQUIRE=ASIO` on the SDK fetched by name and hash.
- `macos`: universal arm64 and x86_64, every binary read with `lipo` and `vtool` for both slices and the 13.3 floor,
  `RECKLESS_AUDIO_REQUIRE=CoreAudio`, `RECKLESS_REQUIRE_WINDOW`.
- `minimal`: no GUI, no audio device layer.
- `consumers` (Linux): `tools/check-consumers.sh` clones the plugin suite, IR Capture, Amphitheater, Knect 4, Sudoku,
  Sentinel, Guardian and Reckless Studio at their default branches' heads through the consumer guard's deploy keys
  ([consumers.md](consumers.md); a private library a product pins, the plugin suite or `reckless-arcade`, is cloned at
  that commit with its own key), links this checkout in at each one's `external/reckless-toolkit`, configures each as
  its own CI does and builds a few of its targets - the suite's `reckless_update_shared` and
  `reckless_plugin_view_test`, IR Capture's `ir_capture_ui`, Amphitheater's `amphitheater_gui`, Knect 4's `knect4_gui`,
  Sudoku's `sudoku_gui`, Sentinel's `Sentinel`, Guardian's `Guardian`, Studio's `studio_app_shell` and `studio_engine` -
  so a target, CTest or option named as a product's, a header a product's shadows, or a moved function fails here.
- `coverage`: gcc, gcovr on `core/`, `gfx/` but its Skia canvas, `input/` but its platforms' translation units,
  `look/`, `view/`, `net/`, `update/` and `licence/`, red under the floor `--fail-under-line` names; built with
  `-fprofile-update=atomic`, because the Ogg Vorbis suite opens files on eight threads at once and gcovr exited 64 on
  `NegativeHits` from 2026-11-19 (the mechanism and the cure are in the `vst-plugin` skill,
  `references/testing.md`, "A gcovr `NegativeHitsError`"; never silence it with `--gcov-ignore-parse-errors`).
- `format`, `doxygen`, and `CI`, the aggregate the ruleset requires. Documentation alone builds nothing.

`RECKLESS_UPDATE_CHECK=off` everywhere. Nothing is kept between runs: each job builds from nothing and fetches what it
needs. `.github/dependabot.yml` watches the actions' majors; its commits must be made again under Jonny's identity
before they can merge.

## The ruleset on `main`

"main takes pull requests": a pull request whose `CI` check is green on a branch up to date with `main`, merged by
rebase alone (squash and merge commits are GitHub's own commits, under its identity), no force push, no deletion, no
bypass. The repository allows rebase merges alone and auto-merge. The ruleset was found missing on 2026-10-25 - lost
when the repository was made anew in public - and restored from sudoku's, which is the same: if a
`gh pr merge --auto` ever merges at once, check `gh api repos/reckless-technology/reckless-toolkit/rules/branches/main`
first.

## Release signing

`tools/sign-mac.sh` (macOS: `open` a keychain of the job's own, `sign <dir>` every `.vst3`, `.component` and `.app`
in it with the Developer ID Application identity and the hardened runtime, an app with `installer/app.entitlements`,
`notarize <pkg>`, `close`), `tools/esigner-sign.ps1` (Windows: one file Authenticode-signed through SSL.com's eSigner,
`-Check` a sign-in that spends no signing) and `tools/installer/app.entitlements` (the audio-input entitlement) are the
one copy every product's release signs with, run from `external/reckless-toolkit/tools/`; the README's "Release
signing" names what each reads. They find what they carry by their own directory, never a product's path. The secrets
are never here: each product holds its own copies (`MACOS_DEVELOPER_ID_*_P12`, `MACOS_SIGNING_P12_PASSWORD`,
`MACOS_TEAM_ID`, `MACOS_NOTARY_KEY_*`, `ESIGNER_*`) and its release job hands them over in the environment; nothing
prints one. Signing runs only in a release, so a change to these files is proved in a consumer's release dry run
(the plugin suite: `gh workflow run release.yml --ref main -f dry_run=true`) before the next real release, and keeps
working forevery consumer: `sign`'s bundle kinds, the identity check and the exit codes are what their workflows read.
Before changing a release, promotion or signing step, load the `reckless-releases` skill.
