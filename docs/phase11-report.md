# Phase 11 report: review fixes and release (1.0.0-rc1)

Phase 11 in eight parts: review fixes (Part 1), application identity and binary hardening (Part 2), Options, About and
notices (Part 3), install tree, portable ZIP and installer (Part 4), release script, SBOM and signing (Part 5), CI
(Part 6), user documentation (Part 7), verification (Part 8). Every part was committed only after it built and its tests
passed: `fff5709` (Part 1), `399df56` (2), `dd0fcff` (3), `b573e80` (4), `31b4aef` (5), `43c250a` (6), `8723c8a` (7),
`183e447` and the commit of this report (8). Logs referenced below are in `build/p11/` (not checked in).

Machine: Windows 11 26H2 (10.0.26300), MSVC 19.44.35229, Qt 6.8.3, libssh 0.11.1 / mbedTLS 3.6.2, Docker Desktop
25.0.3 for the Linux test containers, user without administrator rights (checked: the process token has no
Administrators membership).

## Targets written before measuring

| # | Part | Target |
|---|---|---|
| M1 | 1.3 | Worst GUI event-loop gap <= 100 ms during an output flood while a macro waits (literal and a slow but valid regular expression), Release |
| M2 | 1.3 | Flood throughput with a waiting macro >= 90 % of the same round's run without a macro, Release |
| M3 | 1.3 | A wait whose matching exceeds the runtime budget stops the macro with a message; the pane and the flood go on |
| P1 | 4 | The install tree holds only what the application needs and runs from a folder outside the build tree with `PATH` reduced to System32 |
| P2 | 4 | The MSI installs and upgrades without administrator rights, refuses a downgrade, and its uninstall leaves no installed file and keeps user data |

M1-M3 were written into `build/p11/notes.md` and the header of `tests/performance/bench_macros.cpp` on 2026-12-09
before the first measurement.

## Part 1: review fixes

Each item started with a test that was run against the unchanged product. All of them failed as required; none was
dropped.

| # | Problem | Test (failed before the fix) | Fix | After |
|---|---|---|---|---|
| 1 | YMODEM after an interrupted transfer appended to the leftover `.stpart` | `test_xfer::leftoverPartialsAreOnlyKeptByAVerifiedZmodemResume`: `y.bin` started with `LEFTOVER FROM AN INTERRUPTED TRANSFER` | `FolderSink` keeps a partial only in `Resume::VerifiedOnly` (ZMODEM); the ZMODEM receiver also discards a partial it cannot verify (longer than the file) | 25/25; removing only the ZMODEM discard makes the test fail at its `z.bin` case (mutation) |
| 2 | A password prompt that echoes asterisks was secret for one key only | `test_workspace_ui::broadcastStaysSuspendedUntilTheSecretAnswerEnds`: "7 secret inputs were broadcast"; `test_macro_ui::recordingStaysSecretWhileThePromptEchoes`: recorded `sudo -v, unter2, su -, oor, Ctrl+C, uptime` | `terminal/SecretPrompt`: sticky per-pane `SecretInput` ended only by Enter (CR, LF, keypad Enter), Ctrl+C or Ctrl+D; prompt list reviewed (PIN, OTP, passcode, security/authentication/token code, eight translations; whole-word rules) | 42/42, 9/9, `test_secret_prompt` 59 rows; recognised and unrecognised prompts listed in `docs/productivity/broadcast.md` |
| 3 | Waiting macros cost flood throughput | `bench_macros` (below) and `test_macro_runner::aSlowPatternOverItsBudgetStopsTheMacro` (old runner: still running after 32 x 64 KiB, 106 s in Debug), `waitsSeeTextAcrossChunksAndInLargeBursts` (UTF-8 split across chunks not found) | `ui/OutputMatcher` (shared with logon actions): byte-wise incremental literal search, regular expressions per piece of whole lines, window trimmed in steps, SSE2 escape scan, runtime budget 50 ms per 500 ms | new runner stops after 195-216 ms (Debug) with "took more than 50 ms of every 500 ms of output, too slow for this much output" |
| 4 | A credential step could follow any step | `test_macros::credentialStepsMustDirectlyFollowAWait` (no error); `test_macro_runner::aCredentialStepWithoutAWaitBeforeItIsRefused` (secret sent) | validation, import plan (`Invalid`), live editor hint, and the runner itself | 9/9, 15/15; editor test `test_macro_ui::theEditorExplainsWhereASavedPasswordStepMayGo` (written with the fix: it needs the new hint label) |
| 5 | "Keep both" with no free number replaced the original | `test_xfer::keepBothNeverReplacesAFile`: `full.txt` became `new` | skip the file and record it; a target that appears during the transfer is not replaced either (data stays in the partial) | 26/26 |
| 6a | Device names | `test_sftp_pure::windowsDeviceNamesAreRefused`: `CON .txt` accepted | union rule (below), shared by SFTP and X/Y/ZMODEM | 27/27 |
| 6b | Secret copies | `test_macro_runner::theRunnersCopyOfTheSecretIsWiped`, `test_logon::theRunnersCopyOfTheSecretIsWiped`: a shared reference still held `S3cret-Pane-41\r` / `pw-ZX-41\r` (`fill()` detached and wiped a fresh copy) | `ui/SecretBytes.h`: one allocation of the final size, in-place wipe after the send; Telnet/raw/serial transports wipe their input buffer and the sent part of their output | pass |

**Device names on this file system** (probe in `build/p11/device-probe-{c,d}.txt`, NTFS on C: and D:, identical):
inside a folder no name opened a device on this build; `CON`, `con.txt`, `NUL .log`, `CONIN$`, `COM0` and `LPT0` all
created plain files, and trailing spaces or dots were stripped (`CON  ` created `CON`). As bare names, `CON`, `AUX.`,
`CON  `, `CONIN$`, `CONIN$ `, `CONOUT$`, `COM¹`, `COM³`, `LPT¹`, `LPT³` resolve to `\\.\` devices; `COM0`, `LPT0`,
`CONERR$`, `CLOCK$`, `COM10`, `con.txt` do not. Refused now: the stem (before the first dot, trailing spaces removed) is
CON, PRN, AUX, NUL, CONIN$, CONOUT$, COM0-9, LPT0-9 or COM/LPT with a superscript digit. COM0 and LPT0 are refused
conservatively (not devices on this build; Windows 10 could not be checked).

**bench_macros** (Release, offscreen, raw TCP pane against a loopback flood peer, 8 s per run, 3 rounds, order alternated):

| Run | No macro MB/s | Literal wait | Slow regex `.*.*.*=.*[#~]` (checkPattern 550-664 us/row, limit 1000) | Worst gap | Result |
|---|---|---|---|---|---|
| Before (`bench-macros-before2.txt`) | 129.5-136.3 | 60.3-62.3 % | 10.9-11.2 % | 78.5 ms | M1 met, **M2 missed** |
| First fix, UTF-16 window (`bench-macros-after.txt`) | 137.0-141.7 | 79.9-81.9 % | stopped by the budget, 93.1-94.4 % | 57.6 ms | **M2 missed** (literal) |
| Final (`bench-macros-after2.txt`) | 137.2-141.4 | 92.5-94.1 % | stopped by the budget with the message, 93.4-95.6 % | 13.8 ms | **M1, M2, M3 met** |

Not a target row, reported for completeness: an ordinary prompt regex (`^\w+@[\w.-]+:\S*[$#] $`) that keeps waiting
reached 89.0 % and 90.3 % in one run (`bench-macros-ordinary.txt`) and 92.5-96.4 % in another (`bench-macros-decomp.txt`;
a macro that only pauses: 99.5-102.2 %; transport chunks are about 1 MiB). The remaining cost is converting each piece to
UTF-16 for PCRE2.

Part 1 gate: full Debug suite with Docker 79/79 (QtTest 1,345 passed, 0 failed, 2 skipped, 2 XFAIL).

## Part 2: identity and hardening

* One version in the top-level `CMakeLists.txt`: `PROJECT_VERSION 1.0.0` plus `ST_VERSION_PRERELEASE rc1`.
  `cmake/StVersion.cmake` generates `app/Version.h`, the version resource (FileVersion/ProductVersion `1.0.0-rc1`,
  `VS_FF_PRERELEASE`), the manifest and `securet-version.json` (read by the MSI build and the SBOM). The commit id is
  recorded at configure time (`-modified` for a dirty tree). `securet --version` prints
  `SecureTerminal 1.0.0-rc1 (commit 183e4476929a, Qt 6.8.3, MSVC 19.44.35229.0)` to redirected output or the parent
  console; CTest entry `securet_version` checks it.
* Icon: `tools/icon/securet-icon.svg`, drawn for this repository (terminal window, prompt chevron, cursor, shield; only
  rect/circle/polygon), rendered by `tools/icon/make_icon.py` (standard library rasteriser, 8 sub-rows, exact horizontal
  coverage) into a 9-size ICO (16-256 px). Deterministic: `tools/release.ps1` regenerates it and compares.
* Manifest (extracted with `mt.exe -inputresource`): asInvoker, PerMonitorV2 (with `true/pm`), longPathAware,
  supportedOS Windows 10/11; `/MANIFESTUAC:NO` so it is the only manifest.
* Release link options `/guard:cf /CETCOMPAT /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT` (and `/guard:cf` at compile time),
  not combined with the sanitizers; `/Brepro` added in Part 5.
* Demo menu and File > New Demo Terminal only with `--diagnostics`; Help menu (Keyboard Shortcuts, About SecureTerminal,
  About Qt), kept last (`test_workspace_ui::diagnosticsAreHiddenAndHelpIsLast`).

**Hardening of the shipped tree** (`tools/hardening-report.ps1` on `build-release/stage`, final build):

| File | ASLR | High-entropy VA | DEP (NX) | CFG | CET compatible | Signed |
|---|---|---|---|---|---|---|
| securet.exe | yes | yes | yes | yes | yes | no |
| ssh.dll | yes | yes | yes | yes | **no** | no |
| Qt6Core.dll, Qt6Gui.dll, Qt6Widgets.dll | yes | yes | yes | yes | yes | yes (The Qt Company) |
| platforms\qwindows.dll, styles\qmodernwindowsstyle.dll | yes | yes | yes | yes | yes | yes (The Qt Company) |
| msvcp140.dll, msvcp140_1.dll, msvcp140_2.dll, msvcp140_atomic_wait.dll, vcruntime140.dll, vcruntime140_1.dll | yes | yes | yes | yes | yes | yes (Microsoft) |

`ssh.dll` comes from the dependency build in `D:\toolchain\deps`; `tools/libssh/build-libssh.bat` now compiles with
`/guard:cf` and links `/guard:cf /CETCOMPAT`, but the dependency was not rebuilt (that would overwrite the toolchain's
`ssh.dll` outside the repository): open item 2.

Part 2 gate: Debug suite 79/80 at first: the new `securet_version` regex had lost its `\(` escape (the program's output
was right); fixed and re-run. Docker Desktop was not running in that run (8 Docker suites skipped); it was started and
the 8 suites re-run: 77 passed, 2 XFAIL.

## Part 3: Options, About, notices

* **Tools > Options...** (`ui/OptionsDialog`): startup behaviour, default shell, default profile (session database);
  ZMODEM offers, download folder, button bar, terminal log folder, application log level, paste confirmation,
  broadcast warning (`settings.ini`, `app::UiOptions`). Validation keeps OK/Apply disabled and shows the reason;
  everything applies at once (controller, button bar, logger level, `ui/Preferences` for the views and transfer
  dialogs); Restore Defaults. `test_options_ui`: 7 passed.
* Found while doing it: five preferences went through a default-constructed `QSettings`, i.e. the **Windows registry**
  (`HKCU\Software\SecureTerminal\SecureTerminal`), ignoring `SECURETERMINAL_HOME`, and tests wrote there too. All moved to
  `settings.ini`; no default-constructed `QSettings` remains. Old registry values are not carried over (the key on this
  machine was empty and was left in place).
* **Help > About SecureTerminal**: version, build (configuration, commit, compiler), Qt (runtime and build), libssh
  (`ssh_version`), mbedTLS (from its installed header), SQLite, data/settings/log/program folders, Copy, Third-Party
  Notices viewer (in-app, read-only).
* **THIRD-PARTY-NOTICES.txt** (generated by `tools/notices/make_notices.py`, 447 lines): Qt, libssh, Mbed TLS, SQLite,
  MSVC runtime and the 39 components bundled in the shipped Qt modules (from Qt's SBOM), with full texts of LGPL-3.0,
  GPL-3.0, LGPL-2.1, the libssh BSD terms, Apache-2.0, MIT, BSD-2/3, Zlib, FTL, libpng, Unicode, HarfBuzz, CC0, X11,
  HPND, Imlib2, MIT-open-group and four Qt LicenseRef texts; and how the LGPL terms are met (separate unmodified DLLs the
  user may replace, source locations with archive hashes, full application source).

Part 3 gate: 81/81 (QtTest 1,353 passed, 2 skipped, 2 XFAIL).

## Part 4: install tree, ZIP and MSI

**Install tree** (`cmake --install`, final build): 29 files, 29,524,046 bytes (15 program files, 29,493,637 bytes, plus
14 documentation files):

| Files | Bytes |
|---|---|
| securet.exe | 4,332,032 |
| ssh.dll | 804,864 |
| Qt6Core.dll / Qt6Gui.dll / Qt6Widgets.dll | 6,159,496 / 9,285,768 / 6,500,488 |
| platforms/qwindows.dll / styles/qmodernwindowsstyle.dll | 907,912 / 215,688 |
| msvcp140.dll / _1 / _2 / _atomic_wait | 557,728 / 35,952 / 280,200 / 50,304 |
| vcruntime140.dll / vcruntime140_1.dll | 124,544 / 49,792 |
| LICENSE.txt / THIRD-PARTY-NOTICES.txt | 1,105 / 187,764 |
| docs/ (user guide, SECURITY.md, CHANGELOG.md) | 14 files, 30,409 |

No `.lib`, no test programs, no `vc_redist.x64.exe`, none of the extra Qt files windeployqt puts into the build tree
(Qt6Network, Qt6Svg, TLS, image and network-information plugins, `dxcompiler.dll`, `dxil.dll`).

**P1 met**: `tools/check-install.ps1`: all imports of the 13 binaries resolve (46 to the tree, 80 to API sets, 68 to
System32). A copy in `%TEMP%` (outside the Defender-excluded build folder) run with `PATH=C:\Windows\System32`, a
temporary `SECURETERMINAL_HOME`, `QT_DEBUG_PLUGINS=1`: `--smoke-test` exit 0, `--version` exit 0, both plugins loaded
from the copy, no path into the Qt installation in Qt's plugin log (`build/p11/qt-plugins.txt`). Repeated on the final
tree.

**ZIP** (CPack, packing the staged folder): 12,993,965 bytes; `release.ps1` checks that it holds exactly the staged files
(SHA-256 per file).

**MSI** (WiX 5.0.2): 10,510,336 bytes; `wix msi validate`: one warning, ICE61 (same-version upgrades allowed on
purpose). First attempt with `Scope="perUser"`: Windows Installer kept `C:\Program Files`, InstallFinalize failed
without elevation and rolled back (nothing left). The package is now dual-purpose (`perUserOrMachine`, per user by
default, `MSIINSTALLPERUSER=1`), which installs into `%LOCALAPPDATA%\Programs\SecureTerminal`.

**P2 met**: `tools/test-msi.ps1` on the final MSI, 22 of 22 checks: install of a 0.9.0 test package (files, Start menu
entry, one Windows Installer product, registry value, installed `--smoke-test` exit 0); upgrade to 1.0.0 (one product,
the 0.9.0 marker file gone, the 29 installed files equal the staged ones by hash, smoke test); downgrade refused (1603);
uninstall: folder, shortcut, product and registry key gone; the test home and the `%APPDATA%`/`%LOCALAPPDATA%`
SecureTerminal folders unchanged. Only SecureTerminal's own MSIs were installed, and nothing is installed now.

## Part 5: release script, SBOM, signing

`tools/release.ps1` (one command): configure, Release build, tests, icon and notices checks, stage, install check,
optional signing, ZIP, MSI and validation, CycloneDX 1.5 SBOM, `SHA256SUMS.txt`, `stage-files.sha256`, summary. Final run
from the clean commit `183e4476929a`: 1,026 s, Release tests 82/82, artifacts:

| Artifact | Bytes | SHA-256 |
|---|---|---|
| SecureTerminal-1.0.0-rc1-win64-portable.zip | 12,993,965 | `87eddca57a45433dbe7d9dd0575ae8253d524f5518261a503620c106487f26bd` |
| SecureTerminal-1.0.0-rc1-x64.msi | 10,510,336 | `699b2a5ff81159e31e26f9a8f2242cd33aa7b0a1e9cb5ea2bf3c5ff1027394cb` |
| SecureTerminal-1.0.0-rc1.cdx.json | 34,562 | `03ec08f9a335cb7e428805693776c3fb28ea4e00ddd16f60c8daf584bd935c34` |

**All artifacts are unsigned.** No code-signing certificate exists; signing (`signtool sign /sha1 ... /fd SHA256 /td
SHA256 /tr ...` and `signtool verify /pa`) runs only with `-CertThumbprint` and was not executed. No certificate or key
was created.

SBOM (28 top-level components): SecureTerminal (SQLite inside), five Qt components (Core with 17 bundled components,
Gui with 20, the Windows platform plugin with 1, Widgets, the style plugin), libssh with Mbed TLS inside, six MSVC runtime
DLLs, and the 16 other files (licences, documentation), with SPDX licences, package URLs and the SHA-256 of every
shipped file; timestamp = commit time, serial number derived from version, commit and hashes.

**Two builds compared** (same commit, fresh `build-release` each time, Part 5): all 15 program files byte-identical
(`securet.exe` included, thanks to `/Brepro`), SBOM and `stage-files.sha256` identical. The ZIP differed only in entry
time stamps (names, sizes and content equal); the MSI in its PackageCode (`{963256E5-...}` vs `{FCDDD03B-...}`, required
to differ) and creation time; the `.wixpdb` (now moved out of `dist`).

## Part 6: CI

`.github/workflows/ci.yml`: Windows runner, MSVC, Qt 6.8.3, libssh/mbedTLS built from hash-checked archives with
`build-libssh.bat` (cached), asyncssh 2.24.1, then `tools/ci.ps1`; logs uploaded as artifacts; read-only token.
**Written, not run**: there is no remote. The actions are referenced by tag; pinning them to commit SHAs needs network
access (open item 4). `tools/ci.ps1` run locally: configure default and werror, build Debug/Release and werror
Debug/Release, Debug and Release suites without the 8 Docker suites (73/73 each, QtTest 1,276 passed, 2 skipped), fuzz
replays 4/4; 1,093 s.

## Part 7: user documentation

`docs/user/` (12 pages), `SECURITY.md`, `CHANGELOG.md`, `docs/release/manual-test-checklist.md` (serial adapter, drop
onto Explorer, OpenSSH agent and Pageant, TTYPE with a real telnetd, high-DPI, Defender scan of the installed app).
UI claims were checked against the source before the test was written (session context menu, SFTP buttons, host-key
dialog: corrected). `test_user_docs` checks every **Menu > Command** path and every `<kbd>` key in the user guide and
SECURITY.md against the running main window and the shortcut registry, and the shortcut table's defaults: 69 paths,
30 keys, 21 rows in 13 files. A wrong path, a wrong key and a wrong default were each reported when introduced
(`build/p11/docs-mutation.txt`).

## Part 8: verification

| Run | Command | Result |
|---|---|---|
| Debug, full suite, Docker running | `ctest --preset debug` | **82/82** in 1,021 s; QtTest over 74 suites: 1,356 passed, 0 failed, 2 skipped, 2 XFAIL (`final-debug.txt`) |
| Release, full suite, Docker running | `tools/release.ps1` (ctest -C Release) | **82/82**; QtTest over 74 suites: 1,356 passed, 0 failed, 2 skipped, 2 XFAIL (`final-release-ctest.txt`) |
| werror Debug / Release | `cmake --build --preset werror` / `werror-release` | 0 warnings, 0 errors (`final-werror-*.txt`; every source compiled under `/WX` with the Phase 11 flags in the CI run) |
| ASan, every suite touched in Phase 11 | `ctest --preset asan -R ...`: `test_xfer`, `test_xfer_ui`, `test_xfer_docker`, `test_workspace_ui`, `test_macro_ui`, `test_macro_runner`, `test_macros`, `test_logon`, `test_secret_prompt`, `test_sftp_pure`, `test_options_ui`, `test_settings`, `test_user_docs`, `test_conn`, `test_conn_ui`, `test_telnet`, `test_telnet_docker`, `test_serial`, `test_portability`, `fuzz_telnet_replay`, `fuzz_xmodem_replay`, `fuzz_zmodem_replay` | **24/24** in 896 s: the 22 named entries plus the `skip_summary_reset` and `skip_summary` fixtures CTest adds to any selection (corrected in Phase 12; this row said 22/22), no AddressSanitizer report; QtTest over 19 suites: 302 passed, 0 failed, 0 skipped, 2 XFAIL (`final-asan.txt`) |
| Fuzz replays | `fuzz_parser_replay`, `fuzz_telnet_replay`, `fuzz_xmodem_replay`, `fuzz_zmodem_replay` | passed in every Debug, Release and CI run; xmodem/zmodem/telnet also under ASan |

Skips in every full run: `test_localshell::realVimWhenAvailable` (vim.exe not installed) and
`test_localshell::pwshWhenInstalled` (PowerShell 7 not installed). Expected failures: the two lrzsz X/YMODEM EOT checks
in `test_xfer_docker` (Phase 10). Test count growth since Phase 10: 78 to 82 CTest entries (`test_secret_prompt`,
`test_options_ui`, `test_user_docs`, `securet_version`), 1,274 to 1,356 QtTest functions and rows.

### Measured numbers against the targets

| Target | Measured | Result |
|---|---|---|
| M1 gap <= 100 ms | 13.8 ms worst (all modes, final) | met |
| M2 >= 90 % | literal 92.5-94.1 %, slow regex 93.4-95.6 % | met |
| M3 budget stops the macro | slow regex stopped with the message in every run; flood continued | met |
| P1 tree complete and minimal | 29 files; every import resolves; runs with System32-only PATH from `%TEMP%` | met |
| P2 per-user install, upgrade, uninstall | 22/22 checks, not elevated | met |

## Everything downloaded in Phase 11

* WiX 5.0.2 as a .NET tool from nuget.org into `build\tools\wix` (`dotnet tool install --tool-path`), 2026-12-10:
  `wix.5.0.2.nupkg` SHA-256 `f30ef0c74e2a986126539c5780be93ac24e8136eaf723b1937b26272703ae173`, `wix --version`
  `5.0.2+aa65968c`. Licence **MS-RL** (package licence expression; `requireLicenseAcceptance` false, no EULA accepted).
* With the user's approval (asked in this phase): five licence texts from SPDX license-list-data tag v3.25.0
  (`https://raw.githubusercontent.com/spdx/license-list-data/v3.25.0/text/<id>.txt`): CC0-1.0, X11, HPND, Imlib2
  (2026-12-09) and MIT-open-group (2026-12-10). Hashes in `tools/notices/texts/README.md`.
* Nothing else. The Docker images came from the local layer cache (`ST_TEST_DOCKER_OFFLINE=1`).

Other changes to the machine: `%TEMP%\escape.txt` deleted (as instructed); Docker Desktop started on 2026-12-10 after it
was found not running (`securet-keepalive` resumed by its restart policy); MSIs installed and uninstalled for the tests
(nothing left installed); the empty registry key `HKCU\Software\SecureTerminal\SecureTerminal` from earlier test runs
was not touched.

## What was not done

* **Signing**: no certificate; every artifact is unsigned (the signing step exists and was not run).
* **A CI run**: the workflow is written, not run (no remote, nothing pushed).
* **Manual checks**: serial hardware, drop onto a real Explorer window, real OpenSSH agent and Pageant, TTYPE with a
  real telnetd, high-DPI display, Defender scan of the installed application: in the checklist, not performed.
* `ssh.dll` was not rebuilt with CET compatibility (needs the dependency rebuilt outside the repository).

## Open items

1. Decide how the LGPL "corresponding source" obligation is met for distributed binaries (ship the libssh/Qt source
   archives with releases, or a written offer). The notices name the sources and hashes and state the obligation; they
   make no promise on the maintainers' behalf.
2. Rebuild libssh/mbedTLS with the updated `build-libssh.bat` (CFG and CET) and update `LIBSSH_ROOT`.
3. Code-signing certificate and a time-stamp policy; then sign `securet.exe`, `ssh.dll` and the MSI with
   `tools/release.ps1 -CertThumbprint ...`. *(Withdrawn in Phase 13: the owner decided that SecureTerminal releases are not code-signed; see SECURITY.md.)*
4. Pin the workflow's actions to commit SHAs and run it once a remote exists; the Docker suites need a runner that can
   run Linux containers (or a Linux job for the server side).
5. An ordinary regular-expression wait costs 4-11 % of flood throughput (UTF-16 conversion per piece); converting only
   the pieces a pattern can match would bring it to the literal's cost.
6. The ZIP and MSI are not bit-reproducible (entry times, PackageCode); compare releases by `stage-files.sha256` and
   the SBOM.
7. The installed `docs/README.md` links to `../../SECURITY.md` (correct in the repository, installed as
   `docs/SECURITY.md`); the page says where it is installed.
8. Earlier open items stay: T8 over Telnet (Phase 10), lrzsz X/YMODEM EOT, Defender ML false positive on a test binary.

## Gap list against SecureCRT (not implemented in this phase)

| Gap | Recommendation |
|---|---|
| Key generation and public-key upload | **Do next.** Generate Ed25519 (and RSA-3072 for old servers) with libssh's key API, store with a passphrase through the existing secret handling, and upload by appending to `~/.ssh/authorized_keys` over the SFTP connection (create `~/.ssh` with 700, file with 600, never replace). Small, high value for first-time users. |
| X11 forwarding | **Later, opt-in.** libssh supports X11 channels; needs a local X server (VcXsrv/X410) and the same trust warning as agent forwarding (a server can read the X display). Few Windows users need it. |
| GSSAPI / Kerberos | **Only on demand.** libssh supports GSSAPI but was built without it; on Windows it would mean SSPI integration and testing against an AD/Kerberos realm we do not have. Wait for an enterprise requirement. |
| Remote file editing | **Do.** Download to a private temp folder, open in the user's editor, watch for saves and upload (conflict check by size/mtime, the existing resume and name rules). Clear user benefit; the SFTP pieces exist. |
| OSC 52 clipboard | **Opt-in per profile, write-only.** Allow programs to set the clipboard only after a per-session setting and with a size limit and a visible notice; never allow reading. Default off (security decision of Phase 1 stays the default). |
| Grapheme clusters and bidi | **Grapheme clusters next, bidi later.** Generate width and segmentation tables from Unicode data (UAX #29) for emoji ZWJ sequences; bidi/shaping needs a shaping-aware renderer (HarfBuzz is already in Qt) and is a larger project. |
| Printing | **Low priority.** Print selection/scrollback through Qt Print Support (would add a Qt module and its notices); "save as text" covers most uses. |
| Other emulations (VT100-only, ANSI/SCO, Wyse, TN3270/5250) | **Do not do in general.** xterm-compatible covers modern servers; consider TN3270 only for a concrete mainframe user base (it is a separate protocol, not a terminal mode). |
| Scripting (Python/VBScript in SecureCRT) | **Do not embed a general language.** It conflicts with "nothing from a file or script reaches a shell" and widens the attack surface. Extend the macro vocabulary instead (variables from prompts, conditions on output, loops with limits), kept as data with the same validation. |
