# Release build, SBOM, sources and signing (Phase 11, Phase 13)

## One command

From a shell with the MSVC environment (`vcvars64.bat`), `QT_ROOT` and `LIBSSH_ROOT` set:

```powershell
powershell -ExecutionPolicy Bypass -File tools\release.ps1
```

[tools/release.ps1](../../tools/release.ps1) runs, in a fresh `build-release` directory:

1. configure (the `default` preset, other binary directory) and build Release
2. the test suite in Release (`-SkipTests` skips it; the summary then says so). Docker suites run when Docker is up
   and are reported as Skipped otherwise
3. source checks: the committed icon equals what `tools/icon/make_icon.py` renders from the SVG, and
   `THIRD-PARTY-NOTICES.txt` equals what `tools/notices/make_notices.py` generates
4. stage (`cmake --install`) and `tools/check-install.ps1`
5. signing of `securet.exe` and `ssh.dll`, only with `-CertThumbprint` (below)
6. the portable ZIP: CPack packs the staged folder itself, and the script checks that the ZIP holds exactly the staged
   files (SHA-256 per file)
7. the MSI with WiX 5.0.2 (installed into `build-release\tools\wix` from nuget.org when missing) and `wix msi validate`
8. MSI signing, only with `-CertThumbprint`
9. a CycloneDX 1.5 SBOM ([tools/sbom/make_sbom.py](../../tools/sbom/make_sbom.py)): SecureTerminal (with SQLite inside),
   each Qt file (with the components bundled in it, from Qt's own SBOM), libssh (with Mbed TLS inside) and each MSVC
   runtime DLL, with versions, licences, package URLs and the SHA-256 of every shipped file. Timestamp = commit time,
   serial number derived from version, commit and hashes, so the same input gives the same SBOM
10. Phase 13: `SecureTerminal-<version>-third-party-sources.zip`, the corresponding source of the LGPL libraries: the
    exact `libssh-0.11.1.tar.xz` and `mbedtls-3.6.2.tar.bz2` that `LIBSSH_ROOT` was built from (`-DepsArchives`, default
    `%ST_DEPS_ARCHIVES%` or `D:\toolchain\deps\src`), checked against the SHA-256 values in `build-libssh.bat` (which
    `THIRD-PARTY-NOTICES.txt` must name too; a mismatch stops the release), `build-libssh.bat`, `threading_alt.h`,
    `THIRD-PARTY-NOTICES.txt` and a README that states there are no patches and what the build changes. Qt is shipped
    unmodified; `THIRD-PARTY-NOTICES.txt` names its exact version, binary package and source location
11. `SHA256SUMS.txt` (ZIP, MSI, SBOM, third-party sources), `stage-files.sha256` (every file of the tree) and `summary.txt`

Outputs: `build-release\dist`. Logs of every step: `build-release\release-logs`.

## Signing

SecureTerminal's own releases are **not signed** (owner decision, Phase 13: a non-commercial project). The step below
stays for anyone who builds and signs a release with their own certificate. What users see for unsigned files and how
they check them against `SHA256SUMS.txt` is in the user guide ([Getting started](../user/getting-started.md)) and
[SECURITY.md](../../SECURITY.md).

Signing needs a code-signing certificate in the Windows certificate store; the script never creates certificates or
keys, and none belongs in the repository. With `-CertThumbprint <SHA-1 thumbprint>` it runs

```
signtool sign /sha1 <thumbprint> /fd SHA256 /td SHA256 /tr <TimestampUrl> /d SecureTerminal <files>
signtool verify /pa /v <files>
```

on `securet.exe` and `ssh.dll` before packaging (so the ZIP and the MSI contain the signed files) and on the MSI after
it. The time-stamp server (`-TimestampUrl`, default `http://timestamp.digicert.com`) is the only network access of a
signed build. Without a thumbprint every artifact is reported as **unsigned**; Qt's and Microsoft's DLLs keep their
vendors' signatures either way.

## Reproducibility

Release objects and images are built with `/Brepro` (content-derived instead of time-based PE time stamps). Two builds of
the same commit in the same directory (Phase 11, Part 5): all 15 files of the install tree were byte-identical, and so
were the SBOM and `stage-files.sha256`. The ZIP differed only in the time stamps of its entries (names, sizes and the
SHA-256 of every file equal). The MSI differed in its PackageCode (Windows Installer requires a new one for every
package) and creation time. Compare releases by `stage-files.sha256` and the SBOM, not by the archive hashes.

## Malware scan (Phase 13)

Microsoft Defender's command-line scanner works without elevation. Before a release, scan a copy of the staged tree and
the artifacts outside the build folders (a build folder may be excluded from scanning), and an installed copy:

```powershell
& "$env:ProgramData\Microsoft\Windows Defender\Platform\CurrentVersion\MpCmdRun.exe" -Scan -ScanType 3 -File <folder> -DisableRemediation
Get-MpComputerStatus | Select-Object AMEngineVersion, AntivirusSignatureVersion
```

Results for 1.0.0-rc3 are in docs/phase13-report.md, those for 1.0.0 in docs/phase14-report.md, those for 1.1.0-rc1
in docs/phase15-report.md, those for 1.1.0 in docs/phase16-report.md.

