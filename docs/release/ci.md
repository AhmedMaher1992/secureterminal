# Continuous integration

`.github/workflows/ci.yml` runs `tools/ci.ps1` for every push: Debug and Release, both with warnings as errors as well,
every suite that needs no Linux container, and the fuzz replays. The Docker suites run only locally
([release.md](release.md)). A newer push cancels the older run of the same branch.

## Three jobs per runner (Phase 16)

Until Phase 15 one job did everything one after the other, 55 to 77 minutes; most of it was building the same sources four
times. Now `tools/ci.ps1 -Part` splits it: **debug** (build, tests, fuzz replays), **release** (build, tests) and **werror** (both
configurations with warnings as errors). Together they are what `tools/ci.ps1` does without `-Part`; no suite and no configuration
was dropped. The measured times are in the [Phase 16 report](../phase16-report.md).

## Two runners (Phase 15)

Every job runs on `windows-2022` and on `windows-2025`. All six must be green. Each prints what it is in its *Runner versions*
step and keeps its own cache of libssh and mbedTLS, because the compilers may differ.

| | windows-2022 | windows-2025 |
|---|---|---|
| Image (run 49474608080, 2026-12-15) | `windows-2022` 20261207.389 | `windows-2025-vs2026` 20261207.335 |
| Visual Studio | 2022 | 2026 (18) |
| MSVC toolset | 14.44.35207 | 14.52.37025 |
| Windows SDK | 10.0.26100.0 | 10.0.26100.0 |
| Debug suite | 89 tests, 562 s | 89 tests, 532 s |
| Release suite | 89 tests, 458 s | 89 tests, 400 s |

So the second runner is also a second compiler. The releases are built locally with 14.44.

What the 2025 runner found when it was added: three wrong assumptions in `test_conpty`, none in the product. Windows gives
process ids out again, so a child must be younger than its parent; the console host sends the window title in the middle of
a word; and it can answer a question before it has worked through a burst of resizes.
