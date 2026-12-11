<#
.SYNOPSIS
  Builds a SecureTerminal release in one command (Phase 11 part 5).

.DESCRIPTION
  configure -> build (Release) -> tests -> stage (cmake --install) -> install-tree check -> [sign binaries] ->
  portable ZIP (CPack) -> MSI (WiX 5.0.2) -> [sign MSI] -> CycloneDX SBOM -> SHA-256 lists -> summary.

  Run from a shell with the MSVC environment (vcvars64) and QT_ROOT / LIBSSH_ROOT set, as for the CMake presets.
  Outputs go to <BuildDir>\dist:
    SecureTerminal-<version>-win64-portable.zip, SecureTerminal-<version>-x64.msi, SecureTerminal-<version>.cdx.json,
    SecureTerminal-<version>-third-party-sources.zip (Phase 13: the libssh/mbedTLS archives, build script, README),
    SHA256SUMS.txt (the four artifacts), stage-files.sha256 (every file of the install tree), summary.txt.

  Signing runs only when -CertThumbprint names a code-signing certificate in the current user's or machine's store:
  securet.exe and ssh.dll are signed before packaging, the MSI after it, all with SHA-256 and an RFC 3161 time stamp
  (-TimestampUrl; this is the only network access of a signed build). Without a thumbprint every artifact is reported
  as unsigned. This script never creates certificates or keys.

  Also checked: the committed icon equals what tools/icon/make_icon.py renders from its SVG, and the committed
  THIRD-PARTY-NOTICES.txt equals what tools/notices/make_notices.py generates.

.PARAMETER BuildDir      Build directory (configured fresh unless -Reuse). Default: build-release.
.PARAMETER SkipTests     Do not run ctest (the release is then marked "tests not run" in the summary).
.PARAMETER Reuse         Keep an existing build directory (incremental build) instead of starting from an empty one.
.PARAMETER CertThumbprint SHA-1 thumbprint of the code-signing certificate; signing is skipped when empty.
.PARAMETER TimestampUrl  RFC 3161 time-stamp server used when signing.
.PARAMETER DepsArchives  Folder with libssh-0.11.1.tar.xz and mbedtls-3.6.2.tar.bz2 (default %ST_DEPS_ARCHIVES%, else
                         D:\toolchain\deps\src); they go, hash-checked, into the third-party sources archive.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\release.ps1
  powershell -ExecutionPolicy Bypass -File tools\release.ps1 -CertThumbprint 0123...ABCD
#>
param(
    [string]$BuildDir = 'build-release',
    [switch]$SkipTests,
    [switch]$Reuse,
    [string]$CertThumbprint = '',
    [string]$TimestampUrl = 'http://timestamp.digicert.com',
    [string]$SignTool = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\signtool.exe',
    [string]$WixVersion = '5.0.2',
    # Phase 13: folder with the libssh and mbedTLS release archives that tools\libssh\build-libssh.bat built LIBSSH_ROOT from.
    [string]$DepsArchives = $(if ($env:ST_DEPS_ARCHIVES) { $env:ST_DEPS_ARCHIVES } else { 'D:\toolchain\deps\src' })
)
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)
$repo = (Get-Location).Path
$started = Get-Date
$log = [System.Collections.Generic.List[string]]::new()
function Step([string]$name) { $script:log.Add("== $name ($([int]((Get-Date) - $started).TotalSeconds) s)"); Write-Host "== $name" -ForegroundColor Cyan }
function Run([string]$exe, [string[]]$arguments, [string]$logFile) {
    $out = & $exe @arguments 2>&1
    $code = $LASTEXITCODE
    if ($logFile) { $out | Set-Content -Path $logFile -Encoding utf8 }
    if ($code -ne 0) { $out | Select-Object -Last 30 | Write-Host; throw "$exe $($arguments -join ' ') failed with exit code $code" }
    return $out
}

if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) { throw 'cl.exe is not on PATH: run vcvars64.bat first (see README, Building on Windows).' }
if (-not $env:QT_ROOT) { throw 'QT_ROOT is not set.' }
foreach ($tool in 'cmake', 'ctest', 'cpack', 'dumpbin', 'python', 'dotnet') {
    if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool is not on PATH." }
}

Step 'configure'
if ((Test-Path $BuildDir) -and -not $Reuse) { Remove-Item $BuildDir -Recurse -Force }
New-Item -ItemType Directory -Force $BuildDir | Out-Null
$BuildDir = (Resolve-Path $BuildDir).Path
$logs = Join-Path $BuildDir 'release-logs'
$dist = Join-Path $BuildDir 'dist'
New-Item -ItemType Directory -Force $logs, $dist | Out-Null
Run cmake @('--preset', 'default', '-B', $BuildDir) (Join-Path $logs 'configure.txt') | Out-Null
$version = Get-Content (Join-Path $BuildDir 'securet-version.json') -Raw | ConvertFrom-Json
$log.Add("version $($version.version), commit $($version.commit)")
if ($version.commit -like '*-modified') { $log.Add('WARNING: the working tree has uncommitted changes (commit id ends in -modified)') }

Step 'build (Release)'
Run cmake @('--build', $BuildDir, '--config', 'Release') (Join-Path $logs 'build.txt') | Out-Null

if ($SkipTests) {
    $log.Add('tests: NOT RUN (-SkipTests)')
} else {
    Step 'tests (Release)'
    $out = & ctest --test-dir $BuildDir -C Release 2>&1
    $code = $LASTEXITCODE
    $out | Set-Content (Join-Path $logs 'ctest.txt') -Encoding utf8
    $summary = ($out | Select-String -Pattern 'tests passed|tests failed') | ForEach-Object { $_.Line.Trim() }
    $log.Add("tests: $summary")
    if ($code -ne 0) { throw "tests failed: $summary (see $logs\ctest.txt)" }
}

Step 'source checks (icon, notices)'
$tmp = Join-Path $BuildDir 'release-check'
New-Item -ItemType Directory -Force $tmp | Out-Null
Run python @('-I', 'tools/icon/make_icon.py', '--ico', (Join-Path $tmp 'securet.ico')) $null | Out-Null
if ((Get-FileHash (Join-Path $tmp 'securet.ico')).Hash -ne (Get-FileHash 'src/app/resources/securet.ico').Hash) { throw 'src/app/resources/securet.ico differs from tools/icon/securet-icon.svg: run tools/icon/make_icon.py' }
$qtSbom = Join-Path $env:QT_ROOT 'sbom\qtbase-6.8.3.spdx.json'
Run python @('-I', 'tools/notices/make_notices.py', '--qt-sbom', $qtSbom, '--out', (Join-Path $tmp 'THIRD-PARTY-NOTICES.txt')) $null | Out-Null
if ((Get-FileHash (Join-Path $tmp 'THIRD-PARTY-NOTICES.txt')).Hash -ne (Get-FileHash 'THIRD-PARTY-NOTICES.txt').Hash) { throw 'THIRD-PARTY-NOTICES.txt is out of date: run tools/notices/make_notices.py' }
$log.Add('icon and notices match their sources')

Step 'stage'
$stage = Join-Path $BuildDir 'stage'
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
Run cmake @('--install', $BuildDir, '--config', 'Release', '--prefix', $stage) (Join-Path $logs 'install.txt') | Out-Null
Run powershell @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', 'tools/check-install.ps1', '-Root', $stage) (Join-Path $logs 'check-install.txt') | Out-Null
$stageFiles = Get-ChildItem $stage -Recurse -File
$log.Add("stage: $($stageFiles.Count) files, $(($stageFiles | Measure-Object Length -Sum).Sum) bytes; every import resolves (check-install)")

$signed = $false
if ($CertThumbprint) {
    Step 'sign binaries'
    if (-not (Test-Path $SignTool)) { throw "signtool not found: $SignTool" }
    $ours = @((Join-Path $stage 'securet.exe'), (Join-Path $stage 'ssh.dll'))
    Run $SignTool (@('sign', '/sha1', $CertThumbprint, '/fd', 'SHA256', '/td', 'SHA256', '/tr', $TimestampUrl, '/d', 'SecureTerminal') + $ours) (Join-Path $logs 'sign-binaries.txt') | Out-Null
    Run $SignTool (@('verify', '/pa', '/v') + $ours) (Join-Path $logs 'verify-binaries.txt') | Out-Null
    $signed = $true
}

Step 'portable ZIP (CPack)'
# CPack packs the staged folder itself (not a fresh install from the build tree), so the ZIP holds exactly the staged
# files, signed ones included.
Run cpack @('-C', 'Release', '--config', (Join-Path $BuildDir 'CPackConfig.cmake'), '-B', (Join-Path $BuildDir 'packages'),
            '-D', "CPACK_INSTALLED_DIRECTORIES=$($stage.Replace('\', '/'));.", '-D', 'CPACK_INSTALL_CMAKE_PROJECTS=') (Join-Path $logs 'cpack.txt') | Out-Null
$zipName = "SecureTerminal-$($version.version)-win64-portable.zip"
Copy-Item (Join-Path $BuildDir "packages\$zipName") (Join-Path $dist $zipName) -Force
Add-Type -AssemblyName System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::OpenRead((Join-Path $dist $zipName))
try {
    $sha = [Security.Cryptography.SHA256]::Create()
    $zipFiles = @{}
    foreach ($e in $zip.Entries | Where-Object { $_.Length -gt 0 -or -not $_.FullName.EndsWith('/') }) {
        $rel = $e.FullName.Substring($e.FullName.IndexOf('/') + 1)
        if (-not $rel) { continue }
        $s = $e.Open(); $zipFiles[$rel] = [BitConverter]::ToString($sha.ComputeHash($s)).Replace('-', ''); $s.Dispose()
    }
    $stageRootPath = (Resolve-Path $stage).Path
    foreach ($f in $stageFiles) {
        $rel = $f.FullName.Substring($stageRootPath.Length + 1).Replace('\', '/')
        if ($zipFiles[$rel] -ne (Get-FileHash $f.FullName).Hash) { throw "the ZIP does not hold the staged $rel" }
    }
    if ($zipFiles.Count -ne $stageFiles.Count) { throw "the ZIP holds $($zipFiles.Count) files, the stage $($stageFiles.Count)" }
} finally { $zip.Dispose() }
$log.Add("ZIP holds exactly the $($stageFiles.Count) staged files (SHA-256 per file)")

Step "MSI (WiX $WixVersion)"
$wix = Join-Path $BuildDir "tools\wix\wix.exe"
if (-not (Test-Path $wix)) {
    $shared = Join-Path $repo 'build\tools\wix\wix.exe'  # an earlier installation of the same pinned version
    if ((Test-Path $shared) -and ((& $shared --version) -like "$WixVersion*")) { $wix = $shared }
    else { Run dotnet @('tool', 'install', '--tool-path', (Join-Path $BuildDir 'tools\wix'), 'wix', '--version', $WixVersion) (Join-Path $logs 'wix-install.txt') | Out-Null }
}
$wixVersionText = (& $wix --version)
if ($wixVersionText -notlike "$WixVersion*") { throw "WiX $WixVersion expected, found $wixVersionText" }
$msiName = "SecureTerminal-$($version.version)-x64.msi"
$msi = Join-Path $dist $msiName
Run $wix @('build', 'packaging/wix/SecureTerminal.wxs', '-arch', 'x64', '-d', "Version=$($version.numeric)", '-d', "DisplayVersion=$($version.version)",
           '-d', "StageDir=$stage", '-d', "IconFile=$repo\src\app\resources\securet.ico", '-o', $msi) (Join-Path $logs 'wix-build.txt') | Out-Null
$pdb = [IO.Path]::ChangeExtension($msi, '.wixpdb')
if (Test-Path $pdb) { Move-Item $pdb (Join-Path $logs (Split-Path $pdb -Leaf)) -Force }  # WiX debug data, not a release artifact
Run $wix @('msi', 'validate', $msi) (Join-Path $logs 'wix-validate.txt') | Out-Null
if ($signed) {
    Step 'sign MSI'
    Run $SignTool @('sign', '/sha1', $CertThumbprint, '/fd', 'SHA256', '/td', 'SHA256', '/tr', $TimestampUrl, '/d', 'SecureTerminal', $msi) (Join-Path $logs 'sign-msi.txt') | Out-Null
    Run $SignTool @('verify', '/pa', '/v', $msi) (Join-Path $logs 'verify-msi.txt') | Out-Null
}

Step 'SBOM (CycloneDX 1.5)'
$sbomName = "SecureTerminal-$($version.version).cdx.json"
Run python @('-I', 'tools/sbom/make_sbom.py', '--stage', $stage, '--version-json', (Join-Path $BuildDir 'securet-version.json'),
             '--qt-sbom', $qtSbom, '--out', (Join-Path $dist $sbomName), '--repo', $repo) (Join-Path $logs 'sbom.txt') | Out-Null

Step 'third-party sources (LGPL)'
# Phase 13: the exact libssh and mbedTLS archives the shipped ssh.dll was built from (checked against the SHA-256 values in
# build-libssh.bat, which THIRD-PARTY-NOTICES.txt must name too), the build script and its one extra header, and a README
# that says what the build changes. Qt is shipped unmodified from the official binaries; THIRD-PARTY-NOTICES.txt names
# its exact version and source.
$buildScript = Get-Content 'tools/libssh/build-libssh.bat' -Raw
$notices = Get-Content 'THIRD-PARTY-NOTICES.txt' -Raw
$srcName = "SecureTerminal-$($version.version)-third-party-sources.zip"
$srcDir = Join-Path $BuildDir "third-party-sources\SecureTerminal-$($version.version)-third-party-sources"
if (Test-Path (Split-Path $srcDir -Parent)) { Remove-Item (Split-Path $srcDir -Parent) -Recurse -Force }
New-Item -ItemType Directory -Force $srcDir | Out-Null
$archives = @()
foreach ($pair in @(@('LIBSSH_ARCHIVE', 'LIBSSH_SHA256'), @('MBED_ARCHIVE', 'MBED_SHA256'))) {
    $name = [regex]::Match($buildScript, "set $($pair[0])=(\S+)").Groups[1].Value
    $want = [regex]::Match($buildScript, "set $($pair[1])=([0-9a-f]{64})").Groups[1].Value
    if (-not $name -or -not $want) { throw "build-libssh.bat does not name $($pair[0]) / $($pair[1])" }
    if ($notices -notmatch $want) { throw "THIRD-PARTY-NOTICES.txt does not name the SHA-256 of $name ($want)" }
    $file = Join-Path $DepsArchives $name
    if (-not (Test-Path $file)) { throw "$file not found: pass -DepsArchives (the folder build-libssh.bat built LIBSSH_ROOT from)" }
    $got = (Get-FileHash $file -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($got -ne $want) { throw "SHA-256 of $file is $got, expected $want" }
    Copy-Item $file (Join-Path $srcDir $name)
    $archives += "$name  SHA-256 $got"
}
Copy-Item 'tools/libssh/build-libssh.bat', 'tools/libssh/threading_alt.h' $srcDir
Copy-Item 'THIRD-PARTY-NOTICES.txt' $srcDir
@(
    "Corresponding source for the LGPL libraries in SecureTerminal $($version.version) (commit $($version.commit))",
    '',
    'ssh.dll is libssh 0.11.1 (LGPL-2.1-or-later) with mbedTLS 3.6.2 (Apache-2.0) linked statically into it, built by',
    'build-libssh.bat (in this archive; also tools/libssh in the SecureTerminal source repository) from these unmodified',
    'release archives:',
    ''
) + ($archives | ForEach-Object { "  $_" }) + @(
    '',
    'Patches: none. No source file of libssh or mbedTLS is changed. The build changes only mbedTLS''s configuration header',
    '(include/mbedtls/mbedtls_config.h) with mbedTLS''s own scripts/config.py: "set MBEDTLS_THREADING_C" and',
    '"set MBEDTLS_THREADING_ALT", and adds threading_alt.h (in this archive) to the include path. Every compiler and',
    'linker option is in build-libssh.bat. To rebuild, run from an MSVC x64 prompt (it checks and unpacks the archives',
    'itself and leaves them unchanged):',
    '  build-libssh.bat <folder with the two archives> <output folder>',
    'and replace ssh.dll in the SecureTerminal folder with <output folder>\install\bin\ssh.dll.',
    '',
    'Qt 6.8.3 (LGPL-3.0-only) is shipped unmodified from the official Qt binaries; THIRD-PARTY-NOTICES.txt names the exact',
    'version and where its source is published. SecureTerminal itself is MIT-licensed; its source is in the project''s',
    'public repository.'
) | Set-Content (Join-Path $srcDir 'README.txt') -Encoding utf8
$srcZip = Join-Path $dist $srcName
if (Test-Path $srcZip) { Remove-Item $srcZip -Force }
Add-Type -AssemblyName System.IO.Compression.FileSystem
[IO.Compression.ZipFile]::CreateFromDirectory($srcDir, $srcZip, [IO.Compression.CompressionLevel]::Optimal, $true)
$log.Add("third-party sources: $srcName ($(($archives) -join '; '))")

Step 'SHA-256'
. (Join-Path $PSScriptRoot 'sha-list.ps1')  # Write-ShaList, Test-ShaList
$sums = foreach ($n in $zipName, $msiName, $sbomName, $srcName) { "{0}  {1}" -f (Get-FileHash (Join-Path $dist $n) -Algorithm SHA256).Hash.ToLowerInvariant(), $n }
Write-ShaList (Join-Path $dist 'SHA256SUMS.txt') $sums
$stageRoot = (Resolve-Path $stage).Path
Write-ShaList (Join-Path $dist 'stage-files.sha256') @($stageFiles | Sort-Object FullName | ForEach-Object {
    "{0}  {1}" -f (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant(), $_.FullName.Substring($stageRoot.Length + 1).Replace('\', '/')
})
$checked = (Test-ShaList (Join-Path $dist 'SHA256SUMS.txt') $dist) + (Test-ShaList (Join-Path $dist 'stage-files.sha256') $stageRoot)
$log.Add("SHA256SUMS.txt and stage-files.sha256: LF, no BOM, $checked hashes re-checked")
# Also with GNU sha256sum when one is installed (Git for Windows ships it); optional, the check above is authoritative.
$gnu = @((Get-Command sha256sum -ErrorAction SilentlyContinue).Source, 'C:\Program Files\Git\usr\bin\sha256sum.exe') | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if ($gnu) {
    Push-Location $dist; try { $o = & $gnu -c --strict SHA256SUMS.txt 2>&1; if ($LASTEXITCODE -ne 0) { throw "sha256sum -c SHA256SUMS.txt failed: $o" } } finally { Pop-Location }
    Push-Location $stageRoot; try { $o = & $gnu -c --strict --quiet (Join-Path $dist 'stage-files.sha256') 2>&1; if ($LASTEXITCODE -ne 0) { throw "sha256sum -c stage-files.sha256 failed: $o" } } finally { Pop-Location }
    $log.Add("sha256sum -c --strict passes on both lists ($gnu)")
} else { $log.Add('GNU sha256sum not found: only the built-in check ran') }

$log.Add("signing: $(if ($signed) { "signed with certificate $CertThumbprint (time stamp $TimestampUrl)" } else { 'UNSIGNED (no -CertThumbprint given)' })")
foreach ($n in $zipName, $msiName, $sbomName, $srcName) { $log.Add(("{0,-48} {1,12} bytes" -f $n, (Get-Item (Join-Path $dist $n)).Length)) }
$log.Add("done in $([int]((Get-Date) - $started).TotalSeconds) s; outputs in $dist")
$log | Set-Content (Join-Path $dist 'summary.txt') -Encoding utf8
$log
$sums
