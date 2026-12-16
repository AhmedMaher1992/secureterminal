<#
.SYNOPSIS
  Runs the CI steps locally (Phase 11 part 6): the same steps .github/workflows/ci.yml runs on a Windows runner.

.DESCRIPTION
  1. configure the `default` and `werror` presets
  2. build Debug and Release (default) and Debug and Release with warnings as errors (werror)
  3. run the test suite in Debug and in Release without the Docker suites (they need a Linux OpenSSH container; on
     GitHub's Windows runners Docker cannot run Linux containers)
  4. run the fuzz corpus replays (fuzz_*_replay) once more on their own
  5. collect every test log (build\Testing\qtest, build\Testing\qtest-failures) into <LogDir>
  Exits non-zero at the first failing step; when a test step fails, the failed tests' own output is printed as well
  (tools\print-test-failures.ps1). Run from a shell with vcvars64, QT_ROOT and LIBSSH_ROOT.

.PARAMETER LogDir  Where the logs are collected. Default: build\ci-logs.
.PARAMETER Part  Only a part, so that CI can run the parts side by side (Phase 16): debug (build, tests, fuzz replays), release
  (build, tests) or werror (both configurations with warnings as errors). Default: all, one after the other.
.PARAMETER WithDocker  Also run the Docker suites (when Docker with the test images is available locally).
#>
param(
    [string]$LogDir = 'build\ci-logs',
    [ValidateSet('all', 'debug', 'release', 'werror')]
    [string]$Part = 'all',
    [switch]$WithDocker
)
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)
# The Docker suites (Linux OpenSSH / telnetd / lrzsz containers); test_ssh_realworld needs a real OpenSSH server too.
$dockerSuites = '(_docker$|^test_ssh_realworld$)'
$started = Get-Date
$steps = [System.Collections.Generic.List[string]]::new()
if (Test-Path $LogDir) { Remove-Item $LogDir -Recurse -Force }
New-Item -ItemType Directory -Force $LogDir | Out-Null

function Step([string]$name, [string]$exe, [string[]]$arguments) {
    $t = Get-Date
    Write-Host "== $name" -ForegroundColor Cyan
    $logFile = Join-Path $LogDir (($name -replace '[^A-Za-z0-9]+', '-').Trim('-') + '.txt')
    # Phase 13: native stderr must not stop the script (Windows PowerShell turns it into a NativeCommandError, which
    # 'Stop' made fatal before the step's summary was written), and the log is UTF-8 (`*>` wrote UTF-16).
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    & $exe @arguments 2>&1 | ForEach-Object { "$_" } | Out-File -FilePath $logFile -Encoding utf8
    $code = $LASTEXITCODE
    $ErrorActionPreference = $previous
    $secs = [int]((Get-Date) - $t).TotalSeconds
    $tail = (Get-Content $logFile -Tail 400 | Select-String -Pattern 'tests passed|tests failed|Total Test time' | ForEach-Object { $_.Line.Trim() }) -join '; '
    $script:steps.Add(("{0,-4} {1,-38} {2,5} s  {3}" -f ($(if ($code -eq 0) { 'ok' } else { 'FAIL' })), $name, $secs, $tail))
    if ($name -like 'test*') {
        # Keep this run's QtTest logs before the next ctest run clears them.
        $dest = Join-Path $LogDir ("qtest-" + ($name -replace '[^A-Za-z0-9]+', '-'))
        if (Test-Path 'build\Testing\qtest') { Copy-Item 'build\Testing\qtest' $dest -Recurse }
    }
    if ($code -ne 0) {
        Get-Content $logFile -Tail 40 | Write-Host
        if ($name -like 'test*') {
            # Phase 14: the failing tests' own output goes into the CI log, not only into the artifact.
            & "$PSScriptRoot\print-test-failures.ps1" -CtestLog $logFile -QtestDir 'build\Testing\qtest'
        }
        Finish 1
    }
}
function Finish([int]$code) {
    if (Test-Path 'build\Testing\qtest-failures') { Copy-Item 'build\Testing\qtest-failures' (Join-Path $LogDir 'qtest-failures') -Recurse -Force }
    $script:steps.Add("total $([int]((Get-Date) - $started).TotalSeconds) s, exit $code")
    $script:steps | Set-Content (Join-Path $LogDir 'summary.txt') -Encoding utf8
    $script:steps
    exit $code
}

$exclude = if ($WithDocker) { @() } else { @('-E', $dockerSuites) }
function Want([string]$name) { $Part -eq 'all' -or $Part -eq $name }
if ((Want 'debug') -or (Want 'release')) { Step 'configure default' cmake @('--preset', 'default') }
if (Want 'werror') { Step 'configure werror' cmake @('--preset', 'werror') }
if (Want 'debug') { Step 'build Debug' cmake @('--build', '--preset', 'debug') }
if (Want 'release') { Step 'build Release' cmake @('--build', '--preset', 'release') }
if (Want 'werror') {
    Step 'build werror Debug' cmake @('--build', '--preset', 'werror')
    Step 'build werror Release' cmake @('--build', '--preset', 'werror-release')
}
if (Want 'debug') { Step 'test Debug' ctest (@('--preset', 'debug') + $exclude) }
if (Want 'release') { Step 'test Release' ctest (@('--preset', 'release') + $exclude) }
if (Want 'debug') { Step 'test fuzz replays (Debug)' ctest @('--preset', 'debug', '-R', '^fuzz_.*_replay$') }
Finish 0
