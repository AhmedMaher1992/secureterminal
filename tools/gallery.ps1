<#
.SYNOPSIS
  Screenshot gallery of the real application on the Windows platform (Phase 12 part 2, test-only).

.DESCRIPTION
  Runs st_gallery once per scale (100, 150, 200 %) and colour scheme (light, dark) with QT_QPA_PLATFORM=windows. Windows
  open on the desktop while it runs (one process at a time; each closes its windows and exits). The scale is reached on
  any monitor with QT_SCALE_FACTOR = target / the monitor's own scale. The colour scheme is requested from Qt
  (QStyleHints::setColorScheme); the Windows setting is not changed. Then one contact sheet per entry is composed.

  Output: <Out>\<theme>-<scale>\<entry>.png and index.txt, <Out>\sheets\<entry>.png, <Out>\summary.txt.

.PARAMETER Out     Output folder. Default: build\p12\gallery.
.PARAMETER Exe     st_gallery.exe. Default: build\tests\Debug\st_gallery.exe.
.PARAMETER Only    Comma-separated entry names (default: all).
.PARAMETER Scales  Default: 100,150,200.
.PARAMETER Themes  Default: light,dark.
#>
param(
    [string]$Out = 'build\p12\gallery',
    [string]$Exe = 'build\tests\Debug\st_gallery.exe',
    [string]$Only = '',
    [int[]]$Scales = @(100, 150, 200),
    [string[]]$Themes = @('light', 'dark')
)
$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)
if (-not (Test-Path $Exe)) { throw "$Exe not found: build the st_gallery target" }
if (-not $env:QT_ROOT) { throw 'QT_ROOT is not set.' }
$env:PATH = "$env:QT_ROOT\bin;$(if ($env:LIBSSH_ROOT) { "$env:LIBSSH_ROOT\bin;" })$env:PATH"
$env:QT_QPA_PLATFORM = 'windows'
Remove-Item Env:QT_SCALE_FACTOR -ErrorAction SilentlyContinue

# The monitor's own scale, from Windows (the primary screen's DPI).
Add-Type -Namespace Gallery -Name Dpi -MemberDefinition '[DllImport("user32.dll")] public static extern uint GetDpiForSystem(); [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(System.IntPtr v);'
[void][Gallery.Dpi]::SetProcessDpiAwarenessContext([IntPtr]::new(-4))  # per-monitor v2, so the real DPI is reported
$native = [Gallery.Dpi]::GetDpiForSystem() / 96.0
$summary = [System.Collections.Generic.List[string]]::new()
$summary.Add("monitor scale $([int]($native * 100)) %, $(Get-Date -Format s)")
$tags = @()
foreach ($theme in $Themes) {
    foreach ($scale in $Scales) {
        $tag = "$theme-$scale"
        $tags += $tag
        $dir = Join-Path $Out $tag
        New-Item -ItemType Directory -Force $dir | Out-Null
        $env:QT_SCALE_FACTOR = '{0:0.#####}' -f (($scale / 100.0) / $native)
        $gargs = @('--out', $dir, '--theme', $theme)
        if ($Only) { $gargs += @('--only', $Only) }
        Write-Host "== $tag (QT_SCALE_FACTOR=$env:QT_SCALE_FACTOR): windows open on the desktop until it ends" -ForegroundColor Cyan
        $t = Get-Date
        $p = Start-Process -FilePath $Exe -ArgumentList $gargs -NoNewWindow -PassThru -Wait
        $summary.Add(("{0,-10} exit {1}  {2,4} s  {3}" -f $tag, $p.ExitCode, [int]((Get-Date) - $t).TotalSeconds, ((Get-Content (Join-Path $dir 'index.txt') -TotalCount 1))))
    }
}
Remove-Item Env:QT_SCALE_FACTOR -ErrorAction SilentlyContinue
# The sheets are drawn on the windows platform (no window opens): the offscreen platform has no fonts for the labels.
& $Exe --sheet $Out --tags ($tags -join ',') | Out-Null
$summary | Set-Content (Join-Path $Out 'summary.txt') -Encoding utf8
$summary
# Nothing may be left running.
$left = Get-Process st_gallery -ErrorAction SilentlyContinue
if ($left) { throw "st_gallery processes left running: $($left.Id -join ', ')" }
