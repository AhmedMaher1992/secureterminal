<#
.SYNOPSIS
  Lists the binary hardening of every .exe and .dll under a folder (Phase 11), from dumpbin.

.DESCRIPTION
  For each PE file: ASLR (DYNAMICBASE), 64-bit high-entropy ASLR (HIGHENTROPYVA), DEP (NX_COMPAT), Control Flow Guard
  (CF Instrumented in the load configuration), CET shadow-stack compatibility (Extended DLL characteristics), and
  whether an Authenticode signature is present. Writes a Markdown table to stdout (and to -Out when given).
  dumpbin must be on PATH (a vcvars64 environment).

.EXAMPLE
  powershell -File tools\hardening-report.ps1 -Root build\stage -Out build\p11\hardening.md
#>
param(
    [Parameter(Mandatory = $true)][string]$Root,
    [string]$Out
)
$ErrorActionPreference = 'Stop'
$files = Get-ChildItem -Path $Root -Recurse -File -Include *.exe, *.dll | Sort-Object FullName
$rows = @('| File | ASLR | High-entropy VA | DEP (NX) | CFG | CET compatible | Signed |', '|---|---|---|---|---|---|---|')
foreach ($f in $files) {
    $headers = (& dumpbin /nologo /headers $f.FullName) -join "`n"
    $load = (& dumpbin /nologo /loadconfig $f.FullName) -join "`n"
    $yes = { param($b) if ($b) { 'yes' } else { '**no**' } }
    $aslr = $headers -match 'Dynamic base'
    $hev = $headers -match 'High Entropy Virtual Addresses'
    $nx = $headers -match 'NX compatible'
    $cfg = $load -match 'CF Instrumented'
    $cet = $headers -match 'CET compatible'
    $sig = (Get-AuthenticodeSignature -FilePath $f.FullName).Status
    $signed = if ($sig -eq 'Valid') { 'yes' } elseif ($sig -eq 'NotSigned') { 'no' } else { "$sig" }
    $rel = $f.FullName.Substring((Resolve-Path $Root).Path.Length).TrimStart('\')
    $rows += "| $rel | $(& $yes $aslr) | $(& $yes $hev) | $(& $yes $nx) | $(& $yes $cfg) | $(& $yes $cet) | $signed |"
}
$text = $rows -join "`n"
if ($Out) { Set-Content -Path $Out -Value $text -Encoding utf8 }
$text
