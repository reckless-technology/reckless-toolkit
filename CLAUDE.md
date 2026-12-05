# CLAUDE.md

Guidance for Claude Code working in this repository. The README is the toolkit for a reader - its options, targets,
functions and suites; this file is how work here is done.

**In a consumer this directory is a subtree** (`external/reckless-toolkit`): it is changed only in `reckless-toolkit`
and pulled with the consumer's own `tools/toolkit-pull.sh`, never edited in place.

The general rules (naming, formatting, commits, evidence, push policy) are in the parent `claude-skills` practice:
load the `reckless-working-practice` skill before committing, formatting, testing or installing anything here; the
`reckless-app` and `reckless-releases` skills apply too. This file holds only what is specific to this repository.

## What this is

The C++20 library every Reckless product shares, all of it in the namespace `reckless`: the files and text layer, the
drawing layer and the series' look, views, the child window on Skia, an app's platform layer, the audio **device**
layer, input, the update check and the license. Every directory is an include directory and a header is included by
its bare name, so the include namespace is flat. **Public, GPLv3 or later**, default branch `main`; nothing private
belongs in this repository (no private repository's internals, machine names, local paths or personal details).
The layout, the license files and the history: [docs/overview.md](docs/overview.md).

## Commands (in the reckless-toolkit repository)

From the repository root. On Windows, natively (never WSL), inside the Visual Studio developer environment:
`cmd /c 'call "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 -no_logo && <command>'`
(any Visual Studio with the x64 C++ tools: `vswhere -latest -products * -requires
Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`).

```
cmake --preset release && cmake --build --preset release && ctest --preset release   # build/release, every suite but the window ones
cmake --preset tests && cmake --build --preset tests && ctest --preset tests         # build/tests, nothing windowed
ctest --preset windows                                                               # the window suites (they take the focus)
tools/coverage-windows.ps1                                                           # coverage on Windows, CI's floor
python3 tools/check-docs.py                                                          # every document's links and its index line
doxygen Doxyfile                                                                     # build/doxygen/html; warnings.log must be empty
```

Build trees are directories under `build/`: `release`, `debug` (RelWithDebInfo), `tests`, `cov`, and CI's
`ci-toolkit`, `ci-toolkit-minimal`, `ci-toolkit-cov` and `ci-toolkit-consumers`. Run long builds detached with `-j 16`
and write their logs to the session's scratchpad, never into the repository. `tools/setup-dev.ps1` /
`tools/setup-dev.sh` (`-Check` / `--check` reports only) install the compiler, CMake, Ninja, clang-format 22.1.8 and
gcovr and set `core.hooksPath .githooks`.

## Rules

- **A shared class never changes behavior once a product has shipped with it.** Add a parameter, a template argument or
  a class instead.
- **Tuning numbers come from the products**: a template argument, a design struct of `static constexpr` members the
  product defines, or a function argument - never a default here.
- **A change reaches a product in two steps**: merge it here when this CI is green (its `consumers` job configures
  every product on it and builds a few of each one's targets, so a clash of names or a moved header shows here first),
  then each product pulls it with its own `tools/toolkit-pull.sh`, in a pull request whose CI builds and tests it
  whole. Every consumer's suites run before it takes the change.
- **Nothing here knows a product.** No include, link or path of a product; CMake paths from
  `CMAKE_CURRENT_SOURCE_DIR` / `CMAKE_CURRENT_LIST_DIR`; machine-wide settings only under `PROJECT_IS_TOP_LEVEL`;
  `reckless_warnings` only if the product has not defined it. Keep the existing target names and the bare-name include
  style: a rename breaks every consumer.
- **Nothing here is signal processing.** The toolkit is the GUI, the app and the audio **device** layer; the suite's
  DSP is in `vst-plugins`' `common/dsp/` (where `FastTrig.h` and `FastExpLog.h` are), and the firmware library
  `dsp-embedded` is a different thing again. A building block that processes samples belongs in one of those.
- Double past the host boundary; `#pragma once`; full, descriptive names; every target links `reckless_warnings`, and
  the code stays warning-free on gcc, clang and MSVC (read CI's logs).
- **Documented where declared**: every class, function, member, parameter (`@param`), return (`@return`) and template
  parameter in `/** ... */` or `///<`; Doxygen's warnings log must be empty, and a new namespace gets its line in
  `docs/namespaces.dox`. The device suites' harness (`reckless::audio::test::suite`) is left out on purpose, as test
  cases are.
- **Documents live under `docs/`, mirroring the code, each listed in `docs/index.md`**; links stay inside the toolkit
  (`tools/check-docs.py` refuses one that leaves it).

## Commits and pull requests

Naming, clang-format 22.1.8 and identity are the practice skills'; the pre-commit hook checks the staged format and
identity, and CI's `clang-format` job checks the tree. **Commit messages**: an imperative subject, a body that says why,
and a `Co-Authored-By: Claude <model> <noreply@anthropic.com>` trailer. **Dependabot's commits must be made again under
Jonny's identity before they can merge** ([docs/ci.md](docs/ci.md)).

**In the reckless-toolkit repository itself** (not in a consumer's subtree): **`main` takes pull requests only** (the
ruleset "main takes pull requests", [docs/ci.md](docs/ci.md)): `git switch -c <topic>`, push, `gh pr create --fill`,
`gh pr merge --rebase --auto`; a green pull request is merged without asking. If `main` moves, rebase the branch and
force-push it. The pre-push hook refuses a push to `main`.

## Before you...

| Before you... | Read |
|---|---|
| touch anything under `audio/` | [docs/audio/native-backends.md](docs/audio/native-backends.md); device suites: [docs/audio/device-tests.md](docs/audio/device-tests.md) |
| change the window, GPU drawing, frame pacing or redraw | the matching document under `docs/window/` ([docs/index.md](docs/index.md) lists them) |
| change an app-shell, update-check or other shared piece a product uses | [docs/consumers.md](docs/consumers.md), then the document for that area in [docs/index.md](docs/index.md) |
| change `.github/workflows/build.yml`, the consumer check or the ruleset | [docs/ci.md](docs/ci.md), [docs/consumers.md](docs/consumers.md) |
| change `tools/sign-mac.sh`, `tools/esigner-sign.ps1` or the entitlements | [docs/ci.md](docs/ci.md), "Release signing", and the `reckless-releases` skill |
| change a license file, or look for history before 2026-10-24 | [docs/overview.md](docs/overview.md) |
