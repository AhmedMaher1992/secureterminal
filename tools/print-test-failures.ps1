<#
.SYNOPSIS
  Prints the output of every failed test of a ctest run (Phase 14): a CI failure is readable in the log itself, without
  downloading the test-logs artifact.

.DESCRIPTION
  Reads the failed tests' names from ctest's own log ("The following tests FAILED:") and prints, for each one, what
  tests/run_test.cmake kept: the QtTest result <name>.txt and, when that file is missing or ends without a "Totals:" line
  (a crash or a hang), the console output <name>.console.txt as well. A long file is shortened to the failure, warning,
  fatal and skip lines with their context plus its last lines; the complete file stays in the artifact.

.PARAMETER CtestLog  The saved console output of ctest.
.PARAMETER QtestDir  The run's log folder (build\Testing\qtest or a copy of it).
.PARAMETER MaxLines  Longest file that is printed complete.
#>
param(
    [Parameter(Mandatory = $true)][string]$CtestLog,
    [Parameter(Mandatory = $true)][string]$QtestDir,
    [int]$MaxLines = 250
)
$ErrorActionPreference = 'Stop'

$names = [System.Collections.Generic.List[string]]::new()
$inList = $false
foreach ($line in Get-Content -LiteralPath $CtestLog -Encoding UTF8) {
    if ($line -match '^The following tests FAILED:') { $inList = $true; continue }
    if ($inList -and $line -match '^\s+\d+ - (\S+) \((.+)\)') { $names.Add("$($Matches[1])|$($Matches[2])") }
}
if ($names.Count -eq 0) {
    Write-Host "ctest named no failed test in $CtestLog"
    return
}

function Show-File([string]$path) {
    $lines = @(Get-Content -LiteralPath $path -Encoding UTF8)
    Write-Host "----- $(Split-Path $path -Leaf) ($($lines.Count) lines)"
    if ($lines.Count -le $MaxLines) {
        $lines | Write-Host
        return
    }
    # The lines that explain a failure, with the lines after them (QtTest prints actual/expected/location there).
    $keep = [System.Collections.Generic.SortedSet[int]]::new()
    for ($i = 0; $i -lt $lines.Count; ++$i) {
        if ($lines[$i] -match '^(FAIL!|XPASS|QFATAL|QWARN|QCRITICAL|QSYSTEM|SKIP)|ERROR: AddressSanitizer|\[run_test\]') {
            for ($k = [Math]::Max(0, $i - 2); $k -le [Math]::Min($lines.Count - 1, $i + 6); ++$k) { [void]$keep.Add($k) }
        }
    }
    for ($k = [Math]::Max(0, $lines.Count - 60); $k -lt $lines.Count; ++$k) { [void]$keep.Add($k) }
    $last = -1
    foreach ($k in $keep) {
        if ($k -ne $last + 1) { Write-Host "  ... ($($k - $last - 1) lines left out)" }
        Write-Host $lines[$k]
        $last = $k
    }
}

foreach ($entry in $names) {
    $name, $reason = $entry -split '\|', 2
    Write-Host ''
    Write-Host "===== failed test: $name ($reason)"
    $result = Join-Path $QtestDir "$name.txt"
    $console = Join-Path $QtestDir "$name.console.txt"
    $complete = $false
    if (Test-Path -LiteralPath $result) {
        Show-File $result
        $complete = [bool](Select-String -LiteralPath $result -Pattern '^Totals: ' -Quiet)
    }
    if (-not $complete) {
        if (Test-Path -LiteralPath $console) { Show-File $console } else { Write-Host "no output of $name in $QtestDir" }
    }
}
