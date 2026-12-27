# The consumers

Moved here from `CLAUDE.md`. Which products carry the toolkit, how, and how this repository's CI reads them.

**Every consumer carries the toolkit as a git subtree** at `external/reckless-toolkit` - no submodule anywhere any
more, the last of them converted on 2026-10-24. A pull is made by the consumer's own `tools/toolkit-pull.sh`, which
flattens it into one linear commit, because these repositories require a linear history and are rebase-only. So a
toolkit change reaches a product in two steps: merge it here, then run that script in each product.

| Product | Repository | State |
|---|---|---|
| The plugin suite | `vst-plugins` (private) | a subtree since pull request #503; added with `add_subdirectory`; it sets `RECKLESS_TOOLKIT_BUILD_TESTS`, `RECKLESS_TOOLKIT_GUI` and `RECKLESS_TOOLKIT_FETCH_ASIO_SDK` from its own options, and reads the pins back for its third-party notices |
| Reckless IR Capture | `vst-plugins/ir-capture/` | no longer a repository of its own: it moved into the suite and shares the suite's copy of the toolkit, with the GUI and the audio layer on and its suites off |
| Reckless Amphitheater | `amphitheater-chess` (public) | a subtree, added with the GUI on and its suites and the audio layer off; its window is built on the app shell (`app/AppRun.h`, `app/app-shell.md`) |
| Knect 4 | `knect4` (public) | a subtree, added with the GUI and the audio layer on and its suites and ASIO off; its window is built on the app shell, its landings' clicks played through the audio layer's default output |
| Reckless Sudoku | `sudoku` (public) | a subtree, added with the GUI on and its suites, the audio layer and ASIO off; its window is built on the app shell, under the series' header with the company mark |
| Sentinel | `sentinel` (private) | a subtree, added with the GUI and the audio layer on and its suites and ASIO off; its window is built on the app shell, reads the raw keys, and plays through the audio layer's default output |
| Guardian | `guardian` (private) | a subtree, added with the GUI and the audio layer on; its window is built on the app shell and drawn on the GPU |
| Reckless Studio | `reckless-studio` (private) | a subtree, added with the GUI and the audio layer on, its suites and ASIO off; a digital audio workstation whose window is built on the app shell |

## Reading the consumers

**A consumer needs no key to read this repository**: it is public, so a consumer's CI clones it over https. The per-consumer read-only deploy keys that used to serve that (Settings > Deploy
keys on this repository) can go, with the secrets that held their private halves in each consumer. `CONSUMER_IR_CAPTURE_DEPLOY_KEY` is obsolete:
the standalone IR Capture repository is gone.

The other way round, this repository's CI reads each consumer for the `consumers` job ([ci.md](ci.md)), and there a
key is needed for a **private** consumer only: `vst-plugins`, `sentinel`, `guardian` and `reckless-studio`, each
through a read-only deploy key on it ("reckless-toolkit (public) CI consumer guard (read-only)") whose private half is
this repository's secret `CONSUMER_VST_PLUGINS_DEPLOY_KEY`, `CONSUMER_SENTINEL_DEPLOY_KEY`,
`CONSUMER_GUARDIAN_DEPLOY_KEY` or `CONSUMER_STUDIO_DEPLOY_KEY`, each held for Actions and, but for Guardian's, for
Dependabot (a Dependabot pull request is given only Dependabot's secrets, and a private consumer with no key is
skipped). If Sentinel goes public its line turns `public` and its key and secrets go.
`amphitheater-chess`, `knect4` and `sudoku` are public and GPL (since 2026-10-24) and are cloned over https with no
key; `tools/check-consumers.sh` chooses per consumer. A new consumer gets its line in `tools/check-consumers.sh`, its
key and its secret (`ssh-keygen -t ed25519`, `gh repo deploy-key add` on the consumer, `gh secret set` here for both
halves, the key files deleted after).
