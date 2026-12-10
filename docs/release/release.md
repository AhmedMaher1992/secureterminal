# Release build, SBOM and signing (Phase 11)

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
10. `SHA256SUMS.txt` (ZIP, MSI, SBOM), `stage-files.sha256` (every file of the tree) and `summary.txt`

Outputs: `build-release\dist`. Logs of every step: `build-release\release-logs`.

## Signing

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
