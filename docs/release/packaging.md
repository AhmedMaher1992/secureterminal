# Install tree, portable ZIP and installer (Phase 11)

## Install tree

`cmake --install build --config Release --prefix <dir>` (rules in [cmake/StInstall.cmake](../../cmake/StInstall.cmake))
produces exactly what `securet.exe` needs:

| Path | What |
|---|---|
| `securet.exe` | the application (version resource, icon, manifest) |
| `ssh.dll` | libssh 0.11.1 with mbedTLS 3.6.2 inside |
| `Qt6Core.dll`, `Qt6Gui.dll`, `Qt6Widgets.dll` | Qt 6.8.3 |
| `platforms/qwindows.dll`, `styles/qmodernwindowsstyle.dll` | the two Qt plugins loaded on Windows |
| `msvcp140.dll`, `msvcp140_1.dll`, `msvcp140_2.dll`, `msvcp140_atomic_wait.dll`, `vcruntime140.dll`, `vcruntime140_1.dll` | MSVC runtime, app-local (no `vc_redist.x64.exe`); the universal CRT is part of Windows 10/11 |
| `LICENSE.txt`, `THIRD-PARTY-NOTICES.txt` | licences |
| `SECURITY.md`, `CHANGELOG.md` | security notes and changes |
| `docs/user/` | the user guide (laid out as in the repository, so relative links work; checked by `test_user_docs`) |

Nothing else: no `.lib`, no test programs, no Qt modules or plugins the application does not load (windeployqt in the
build tree copies Qt6Network, Qt6Svg, TLS and image plugins and the D3D shader compiler; none of them are needed).

Checks:

* `tools/check-install.ps1 -Root <dir>`: every DLL a binary imports is in the tree or part of Windows (dumpbin).
* Run from a copy outside the build folder with `PATH=C:\Windows\System32`, a temporary `SECURETERMINAL_HOME`,
  `QT_DEBUG_PLUGINS=1` and `QT_FORCE_STDERR_LOGGING=1`: `securet --smoke-test` exits 0, and Qt's plugin log shows both
  plugins loaded from the copy and no path into the Qt installation.
* `tools/hardening-report.ps1 -Root <dir>`: ASLR, high-entropy VA, DEP, CFG, CET and signature per binary.

## Portable ZIP

`cpack -C Release --config build/CPackConfig.cmake` writes `build/packages/SecureTerminal-<version>-win64-portable.zip`:
the same tree in one folder. Unpack anywhere and run `securet.exe`. Settings and data still go to the user's
`%APPDATA%`/`%LOCALAPPDATA%` folders; set `SECURETERMINAL_HOME` to keep them next to the program instead.

## MSI (WiX)

[packaging/wix/SecureTerminal.wxs](../../packaging/wix/SecureTerminal.wxs), built with WiX 5.0.2 (a .NET tool, MS-RL;
`tools/release.ps1` installs it into `build/tools/wix`) from the staged tree:

* **Per user, no administrator rights.** A dual-purpose package (`Scope="perUserOrMachine"`, which installs per user by
  default: `MSIINSTALLPERUSER=1`); Windows Installer redirects the Program Files folder to
  `%LOCALAPPDATA%\Programs\SecureTerminal`. A plain `perUser` package was tried first: it kept `C:\Program Files` and
  failed at InstallFinalize without elevation (rolled back).
* Start menu entry `SecureTerminal` for the current user; Apps & features entry for the current user.
* **Upgrade in place**: one UpgradeCode for all versions; a newer version removes the older one, the same version can be
  reinstalled (ICE61 warns about that, intentionally), an older one is refused.
* **Uninstall** removes every installed file, the folder, the shortcut and the installer's registry value
  (`HKCU\Software\SecureTerminal\Installer`). User data is never part of the package and is kept.

`tools/test-msi.ps1` checks all of this on the build machine: it installs a 0.9.0 test package made from the same tree
plus a marker file, runs the installed program, upgrades to the release MSI (marker gone, one product, installed files
equal the staged ones by hash), tries a downgrade (refused), uninstalls (in a `finally`), and compares the user-data
folders before and after.
