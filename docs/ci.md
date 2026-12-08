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
  `tools/audio-test-devices.sh` wherever the kernel has sound, the window suites under `xvfb-run` with
  `RECKLESS_REQUIRE_WINDOW`.
- `sanitizers`: gcc 13 at `-O2` with `-fsanitize=address,undefined -fno-omit-frame-pointer` on every compile and link,
  the toolkit's `-Werror` warnings on its own targets, every target built, every suite run except the device suite
  (`audio_devices`, which needs real devices), the window suites under `xvfb-run`. `ASAN_OPTIONS` and `UBSAN_OPTIONS`
  make any report fail the run, and nothing is suppressed. UBSan's `vptr` check alone is off: the prebuilt Skia has no
  RTTI, so the check cannot link. It catches what only a sanitizer build raises, as #177's false `-Warray-bounds` in
  `JackDevice.cpp` was.
- `windows`: MSVC, `RECKLESS_AUDIO_REQUIRE=ASIO` on the SDK fetched by name and hash.
- `macos`: universal arm64 and x86_64, every binary read with `lipo` and `vtool` for both slices and the 13.3 floor,
  `RECKLESS_AUDIO_REQUIRE=CoreAudio`, `RECKLESS_REQUIRE_WINDOW`.
- `minimal`: no GUI, no audio device layer.
- `consumers` (Linux): `tools/check-consumers.sh` clones the plugin suite, IR Capture, Amphitheater, Knect 4, Sudoku,
  Sentinel and Reckless Studio at their default branches' heads through the consumer guard's deploy keys
  ([consumers.md](consumers.md); Studio's suite dependency, the plugin suite, is cloned at Studio's pinned commit with
  `CONSUMER_VST_PLUGINS_DEPLOY_KEY`), links this checkout in at each one's `external/reckless-toolkit`, configures each
  as its own CI does and builds a few of its targets - the suite's `reckless_update_shared` and
  `reckless_plugin_view_test`, IR Capture's `ir_capture_ui`, Amphitheater's `amphitheater_gui`, Knect 4's
  `knect4_gui`, Sudoku's `sudoku_gui`, Sentinel's `Sentinel`, Studio's `studio_app_shell` and `studio_engine` - so a
  target, CTest or option named as a product's, a header a product's shadows, or a moved function fails here.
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
