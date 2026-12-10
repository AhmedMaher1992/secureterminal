<#
.SYNOPSIS
  Proves an install tree is complete (Phase 11 part 4): every DLL that a binary in the tree imports is either in the
  tree (next to the importing file or next to securet.exe) or part of Windows (in System32, or an API set
  api-ms-win-* / ext-ms-win-*). Exits 1 and lists what is missing otherwise. dumpbin must be on PATH (vcvars64).

.EXAMPLE
  powershell -File tools\check-install.ps1 -Root build\stage
#>
param([Parameter(Mandatory = $true)][string]$Root)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path $Root).Path
$system = Join-Path $env:SystemRoot 'System32'
$inTree = @{}
Get-ChildItem $root -Recurse -File -Include *.dll, *.exe | ForEach-Object { $inTree[$_.Name.ToLowerInvariant()] = $_.FullName }
$missing = @()
$report = @()
foreach ($file in Get-ChildItem $root -Recurse -File -Include *.dll, *.exe | Sort-Object FullName) {
    $deps = & dumpbin /nologo /dependents $file.FullName | Where-Object { $_ -match '^\s+\S+\.(dll|DLL)\s*$' } | ForEach-Object { $_.Trim() }
    foreach ($d in $deps) {
        $name = $d.ToLowerInvariant()
        $where = if ($inTree.ContainsKey($name)) { 'tree' }
                 elseif ($name -like 'api-ms-win-*' -or $name -like 'ext-ms-win-*') { 'api set' }
                 elseif (Test-Path (Join-Path $system $d)) { 'System32' }
                 else { $null }
        if (-not $where) { $missing += "$($file.Name) -> $d" }
        $report += [pscustomobject]@{ File = $file.FullName.Substring($root.Length + 1); Imports = $d; Found = if ($where) { $where } else { 'MISSING' } }
    }
}
$report | Group-Object Found | ForEach-Object { "{0,-9} {1,4} imports" -f $_.Name, $_.Count }
"tree DLLs imported: " + (($report | Where-Object Found -eq 'tree' | Select-Object -ExpandProperty Imports -Unique | Sort-Object) -join ', ')
if ($missing.Count -gt 0) {
    "MISSING:"
    $missing
    exit 1
}
"complete: every import of the $((Get-ChildItem $root -Recurse -File -Include *.dll, *.exe).Count) binaries resolves to the tree or to Windows"
exit 0
