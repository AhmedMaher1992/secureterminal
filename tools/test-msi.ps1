<#
.SYNOPSIS
  Installs, upgrades and uninstalls SecureTerminal's per-user MSI on this machine and checks every step (Phase 11).

.DESCRIPTION
  1. Builds a lower test version (0.9.0, with one extra marker file) from the same staged tree.
  2. Installs it (per user, no elevation), checks the files, the Start menu entry, the Apps entry and the installer's
     registry value, and runs the installed securet.exe --smoke-test with a temporary SECURETERMINAL_HOME.
  3. Installs the release MSI over it: an upgrade in place (one Apps entry, the marker of the old version gone).
  4. Tries to install the lower version again: refused (no downgrade).
  With -PreviousMsi (Phase 12; several, Phase 13): before step 5, each previous release in turn is installed on its own
     and the release MSI is installed over it (upgrade from a real earlier release: one Apps entry, the new version's registry value, the
     installed tree equals the staged tree); a release with a lower number is then refused over the new one (Phase 15).
  5. Uninstalls: every installed file, the folder, the shortcut, the Apps entry and the registry value are gone; the
     user data (the temporary home, and %APPDATA%/%LOCALAPPDATA%\SecureTerminal if present) is unchanged.
  Leaves nothing installed (uninstalls in a finally block). Only SecureTerminal's own MSI is installed.

.EXAMPLE
  powershell -File tools\test-msi.ps1 -Msi build\packages\SecureTerminal-1.0.0-rc1-x64.msi -Stage build\stage -Wix build\tools\wix\wix.exe -Out build\p11\msi
#>
param(
    [Parameter(Mandatory = $true)][string]$Msi,
    [Parameter(Mandatory = $true)][string]$Stage,
    [Parameter(Mandatory = $true)][string]$Wix,
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$Wxs = 'packaging\wix\SecureTerminal.wxs',
    # The release's display version (default: from the MSI's file name, SecureTerminal-<version>-x64.msi).
    [string]$DisplayVersion = '',
    # Earlier release MSIs to upgrade from, each in turn (Phase 12: rc1 -> rc2; Phase 13: rc1 and rc2 -> rc3; Phase 14: rc1,
    # rc2 and rc3 -> 1.0.0).
    [string[]]$PreviousMsi = @(),
    [string]$Icon = 'src\app\resources\securet.ico'
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$Msi = (Resolve-Path $Msi).Path
if (-not $DisplayVersion) {
    if ((Split-Path $Msi -Leaf) -match '^SecureTerminal-(.+)-x64\.msi$') { $DisplayVersion = $Matches[1] } else { throw 'pass -DisplayVersion' }
}
$numericVersion = ($DisplayVersion -split '-')[0]  # what Windows Installer compares: 1.1.0 for 1.1.0-rc1
$installDir = Join-Path $env:LOCALAPPDATA 'Programs\SecureTerminal'
$shortcut = Join-Path $env:APPDATA 'Microsoft\Windows\Start Menu\Programs\SecureTerminal.lnk'
$regKey = 'HKCU:\Software\SecureTerminal\Installer'
$results = [System.Collections.Generic.List[string]]::new()
$failed = $false
function Check([string]$what, [bool]$ok) {
    $script:results.Add(("{0}  {1}" -f ($(if ($ok) { 'ok  ' } else { 'FAIL' })), $what))
    if (-not $ok) { $script:failed = $true }
}
function ArpEntries {
    # Installed products with SecureTerminal's UpgradeCode, as Windows Installer (and Apps) knows them. A per-user MSI
    # is registered with Windows Installer, not under HKCU\...\Uninstall.
    $installer = New-Object -ComObject WindowsInstaller.Installer
    foreach ($code in @($installer.RelatedProducts('{D9C06A5E-4D11-4C5F-934F-38665F44CBBC}'))) {
        [pscustomobject]@{
            ProductCode    = $code
            DisplayName    = $installer.ProductInfo($code, 'ProductName')
            DisplayVersion = $installer.ProductInfo($code, 'VersionString')
            Location       = $installer.ProductInfo($code, 'InstallLocation')
        }
    }
}
function Snapshot([string]$dir) {
    if (-not (Test-Path $dir)) { return '(absent)' }
    (Get-ChildItem $dir -Recurse -File | ForEach-Object { "$($_.FullName)|$($_.Length)|$($_.LastWriteTimeUtc.Ticks)" }) -join "`n"
}
function RunMsi([string[]]$arguments, [string]$log) {
    $p = Start-Process msiexec.exe -ArgumentList ($arguments + @('/qn', '/l*v', "`"$log`"")) -Wait -PassThru
    return $p.ExitCode
}

if ((Test-Path $installDir) -or (ArpEntries)) { throw "SecureTerminal is already installed for this user ($installDir); uninstall it first." }

# 1. Lower test version from the same tree plus a marker file.
$oldStage = Join-Path $Out 'stage-0.9.0'
if (Test-Path $oldStage) { Remove-Item $oldStage -Recurse -Force }
Copy-Item $Stage $oldStage -Recurse
Set-Content (Join-Path $oldStage 'upgrade-test-0.9.0.txt') 'only in the 0.9.0 test package' -Encoding ascii
$oldMsi = Join-Path $Out 'SecureTerminal-0.9.0-test-x64.msi'
& $Wix build $Wxs -arch x64 -d Version=0.9.0 -d DisplayVersion=0.9.0-test -d "StageDir=$oldStage" -d "IconFile=$((Resolve-Path $Icon).Path)" -o $oldMsi
if ($LASTEXITCODE -ne 0) { throw 'building the 0.9.0 test MSI failed' }

$testHome = Join-Path $Out 'home'
if (Test-Path $testHome) { Remove-Item $testHome -Recurse -Force }
New-Item -ItemType Directory $testHome | Out-Null
Set-Content (Join-Path $testHome 'user-data-marker.txt') 'user data that uninstall must keep' -Encoding ascii
$userData = @((Join-Path $env:APPDATA 'SecureTerminal'), (Join-Path $env:LOCALAPPDATA 'SecureTerminal'))
$before = $userData | ForEach-Object { Snapshot $_ }

try {
    # 2. Install the old version.
    $rc = RunMsi @('/i', "`"$oldMsi`"") (Join-Path $Out 'install-0.9.0.log')
    Check "install 0.9.0-test: msiexec exit $rc" ($rc -eq 0)
    Check "files in $installDir" ((Test-Path (Join-Path $installDir 'securet.exe')) -and (Test-Path (Join-Path $installDir 'platforms\qwindows.dll')))
    Check 'marker of 0.9.0 installed' (Test-Path (Join-Path $installDir 'upgrade-test-0.9.0.txt'))
    Check "Start menu entry $shortcut" (Test-Path $shortcut)
    Check 'Apps entry 0.9.0 (one)' ((@(ArpEntries).Count -eq 1) -and ((ArpEntries).DisplayVersion -eq '0.9.0'))
    Check 'installer registry value 0.9.0-test' ((Get-ItemProperty $regKey -ErrorAction SilentlyContinue).Version -eq '0.9.0-test')
    $env:SECURETERMINAL_HOME = $testHome
    $p = Start-Process (Join-Path $installDir 'securet.exe') -ArgumentList '--smoke-test' -Wait -PassThru
    Remove-Item Env:SECURETERMINAL_HOME
    Check "installed securet --smoke-test exit $($p.ExitCode)" ($p.ExitCode -eq 0)
    $installedFiles = (Get-ChildItem $installDir -Recurse -File).Count

    # 3. Upgrade in place.
    $rc = RunMsi @('/i', "`"$Msi`"") (Join-Path $Out "upgrade-$DisplayVersion.log")
    Check "upgrade to the release MSI: msiexec exit $rc" ($rc -eq 0)
    Check "Apps entry $numericVersion (one, the old one removed)" ((@(ArpEntries).Count -eq 1) -and ((ArpEntries).DisplayVersion -eq $numericVersion))
    Check 'marker of 0.9.0 removed by the upgrade' (-not (Test-Path (Join-Path $installDir 'upgrade-test-0.9.0.txt')))
    Check "installer registry value $DisplayVersion" ((Get-ItemProperty $regKey -ErrorAction SilentlyContinue).Version -eq $DisplayVersion)
    $stageFiles = Get-ChildItem $Stage -Recurse -File
    $same = $true
    foreach ($f in $stageFiles) {
        $rel = $f.FullName.Substring((Resolve-Path $Stage).Path.Length + 1)
        $inst = Join-Path $installDir $rel
        if (-not (Test-Path $inst) -or (Get-FileHash $inst).Hash -ne (Get-FileHash $f.FullName).Hash) { $same = $false; $results.Add("     differs: $rel") }
    }
    Check "installed tree equals the staged tree ($($stageFiles.Count) files, hashes)" ($same -and ((Get-ChildItem $installDir -Recurse -File).Count -eq $stageFiles.Count))
    $env:SECURETERMINAL_HOME = $testHome
    $p = Start-Process (Join-Path $installDir 'securet.exe') -ArgumentList '--smoke-test' -Wait -PassThru
    Remove-Item Env:SECURETERMINAL_HOME
    Check "upgraded securet --smoke-test exit $($p.ExitCode)" ($p.ExitCode -eq 0)

    # 4. No downgrade.
    $rc = RunMsi @('/i', "`"$oldMsi`"") (Join-Path $Out 'downgrade-0.9.0.log')
    Check "downgrade to 0.9.0 refused: msiexec exit $rc (1603 expected)" ($rc -ne 0)
    Check "still $numericVersion after the refused downgrade" ((ArpEntries).DisplayVersion -eq $numericVersion)

    foreach ($previous in $PreviousMsi) {
        # 4b. Upgrade from a real earlier release: remove the current one, install the previous release, then this one.
        $prevPath = (Resolve-Path $previous).Path
        $tag = [IO.Path]::GetFileNameWithoutExtension($prevPath)
        $rc = RunMsi @('/x', "`"$Msi`"") (Join-Path $Out "uninstall-before-$tag.log")
        Check "uninstall before installing the previous release: msiexec exit $rc" ($rc -eq 0)
        $rc = RunMsi @('/i', "`"$prevPath`"") (Join-Path $Out "install-$tag.log")
        Check "install the previous release $(Split-Path $prevPath -Leaf): msiexec exit $rc" ($rc -eq 0)
        $previousVersion = (Get-ItemProperty $regKey -ErrorAction SilentlyContinue).Version
        Check "previous release installed (registry value $previousVersion, one Apps entry)" (($previousVersion -ne $DisplayVersion) -and (@(ArpEntries).Count -eq 1))
        $env:SECURETERMINAL_HOME = $testHome
        $p = Start-Process (Join-Path $installDir 'securet.exe') -ArgumentList '--smoke-test' -Wait -PassThru
        Remove-Item Env:SECURETERMINAL_HOME
        Check "previous release --smoke-test exit $($p.ExitCode)" ($p.ExitCode -eq 0)
        $rc = RunMsi @('/i', "`"$Msi`"") (Join-Path $Out "upgrade-from-$tag.log")
        Check "upgrade from $previousVersion to ${DisplayVersion}: msiexec exit $rc" ($rc -eq 0)
        Check 'one Apps entry after the upgrade' (@(ArpEntries).Count -eq 1)
        Check "installer registry value $DisplayVersion after the upgrade" ((Get-ItemProperty $regKey -ErrorAction SilentlyContinue).Version -eq $DisplayVersion)
        $same = $true
        foreach ($f in $stageFiles) {
            $rel = $f.FullName.Substring((Resolve-Path $Stage).Path.Length + 1)
            $inst = Join-Path $installDir $rel
            if (-not (Test-Path $inst) -or (Get-FileHash $inst).Hash -ne (Get-FileHash $f.FullName).Hash) { $same = $false; $results.Add("     differs after the upgrade: $rel") }
        }
        Check "installed tree equals the staged tree after the upgrade from $previousVersion ($($stageFiles.Count) files)" ($same -and ((Get-ChildItem $installDir -Recurse -File).Count -eq $stageFiles.Count))
        $env:SECURETERMINAL_HOME = $testHome
        $p = Start-Process (Join-Path $installDir 'securet.exe') -ArgumentList '--smoke-test' -Wait -PassThru
        Remove-Item Env:SECURETERMINAL_HOME
        Check "upgraded (from $previousVersion) securet --smoke-test exit $($p.ExitCode)" ($p.ExitCode -eq 0)
        if ([version](($previousVersion -split '-')[0]) -lt [version]$numericVersion) {
            $rc = RunMsi @('/i', "`"$prevPath`"") (Join-Path $Out "downgrade-to-$tag.log")
            Check "downgrade to $previousVersion refused: msiexec exit $rc (1603 expected)" ($rc -ne 0)
            Check "still $DisplayVersion after that" (((ArpEntries).DisplayVersion -eq $numericVersion) -and ((Get-ItemProperty $regKey -ErrorAction SilentlyContinue).Version -eq $DisplayVersion))
        }
    }
} finally {
    # 5. Uninstall (always, so nothing stays installed).
    $rc = RunMsi @('/x', "`"$Msi`"") (Join-Path $Out 'uninstall.log')
    Check "uninstall: msiexec exit $rc" ($rc -eq 0)
}
Check "install folder removed ($installDir)" (-not (Test-Path $installDir))
Check 'Start menu entry removed' (-not (Test-Path $shortcut))
Check 'Apps entry removed' (@(ArpEntries).Count -eq 0)
Check 'installer registry key removed' (-not (Test-Path $regKey))
Check 'user data in the test home kept' ((Test-Path (Join-Path $testHome 'user-data-marker.txt')) -and (Test-Path (Join-Path $testHome 'logs')))
$after = $userData | ForEach-Object { Snapshot $_ }
Check "%APPDATA% / %LOCALAPPDATA% SecureTerminal folders unchanged ($($userData -join ', '))" (($before -join '|') -eq ($after -join '|'))
$results | Set-Content (Join-Path $Out 'results.txt') -Encoding utf8
$results
if ($failed) { exit 1 }
