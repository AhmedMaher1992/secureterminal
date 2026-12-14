# Continuous integration

`.github/workflows/ci.yml` runs `tools/ci.ps1` for every push: Debug and Release, both with warnings as errors as well,
every suite that needs no Linux container, and the fuzz replays. The Docker suites run only locally
([release.md](release.md)). A newer push cancels the older run of the same branch.

## Two runners (Phase 15)

The job runs on `windows-2022` and on `windows-2025`. Both must be green. Each prints what it is in its *Runner versions*
step and keeps its own cache of libssh and mbedTLS, because the compilers may differ.

| | windows-2022 | windows-2025 |
|---|---|---|
| (filled in from the first run) | | |
