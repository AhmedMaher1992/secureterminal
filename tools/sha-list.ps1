<#
.SYNOPSIS
  SHA-256 list helpers for tools/release.ps1 (Phase 12): write and check lists in the exact format `sha256sum -c` reads.
.EXAMPLE
  . tools\sha-list.ps1; Test-ShaList build-release\dist\SHA256SUMS.txt build-release\dist
#>
# Both lists are in the format `sha256sum -c` reads: "<64 lowercase hex>  <name>", LF line ends, no BOM. Set-Content
# would write CRLF (rc1 did), which makes GNU sha256sum look for "name\r".
function Write-ShaList([string]$path, [string[]]$lines) {
    [IO.File]::WriteAllBytes($path, [Text.Encoding]::ASCII.GetBytes((($lines | ForEach-Object { "$_`n" }) -join '')))
}
# Checks a list exactly as published: byte format first, then every hash, relative to $root. Throws on any problem.
function Test-ShaList([string]$path, [string]$root) {
    $bytes = [IO.File]::ReadAllBytes($path)
    if ($bytes.Length -ge 3 -and $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF) { throw "$path starts with a BOM" }
    if ($bytes -contains 13) { throw "$path contains a carriage return" }
    if ($bytes.Length -eq 0 -or $bytes[-1] -ne 10) { throw "$path does not end with a line feed" }
    $text = [Text.Encoding]::ASCII.GetString($bytes)
    $n = 0
    foreach ($line in $text.Substring(0, $text.Length - 1).Split("`n")) {
        if ($line -cnotmatch '^([0-9a-f]{64})  ([^\s].*)$') { throw "$path line $($n + 1) is not '<sha256>  <name>': $line" }
        $file = Join-Path $root $Matches[2]
        if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "$path names a missing file: $($Matches[2])" }
        if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant() -cne $Matches[1]) { throw "${path}: hash mismatch for $($Matches[2])" }
        $n++
    }
    return $n
}
