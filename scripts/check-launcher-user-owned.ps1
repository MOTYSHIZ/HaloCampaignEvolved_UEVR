<#
.SYNOPSIS
  Cross-check the launcher's list of player-owned files against package.ps1's forbidden list.

.DESCRIPTION
  Two lists name the player's own files: package.ps1's $forbidden (never shipped) and
  launcher\app\Core\UserOwned.cs (never overwritten; carried across on request). They must agree:
    * every file the launcher treats as the player's must be one package.ps1 refuses to ship,
      or a release could ship a file the launcher then refuses to install;
    * every player settings file package.ps1 refuses (halo_vr_*.cfg/.json/.txt, temp files aside)
      must be one the launcher knows, or "keep my settings" would silently leave it behind.
  Exit 0 = they agree. No build, no game.
#>
[CmdletBinding()]
param()
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot

$pkg = Get-Content -Raw (Join-Path $repo 'scripts\package.ps1')
$block = [regex]::Match($pkg, '\$forbidden\s*=\s*@\((?<body>.*?)\)\s*\|', 'Singleline')
if (-not $block.Success) { Write-Host 'FAIL: could not find $forbidden in package.ps1' -ForegroundColor Red; exit 1 }
$body = ($block.Groups['body'].Value -split "`n" | ForEach-Object { ($_ -replace '#.*$', '') }) -join "`n"
$forbidden = [regex]::Matches($body, "'([^']+)'") | ForEach-Object { $_.Groups[1].Value.ToLowerInvariant() }

$source = Get-Content -Raw (Join-Path $repo 'launcher\app\Core\UserOwned.cs')
$list = [regex]::Match($source, 'string\[\] Files\s*=\s*\{(?<body>.*?)\};', 'Singleline')
if (-not $list.Success) { Write-Host 'FAIL: could not find Files in UserOwned.cs' -ForegroundColor Red; exit 1 }
$owned = [regex]::Matches($list.Groups['body'].Value, '"([^"]+)"') | ForEach-Object { $_.Groups[1].Value.ToLowerInvariant() }

$fail = 0
foreach ($f in $owned) {
    if ($forbidden -notcontains $f) {
        Write-Host "FAIL: UserOwned.cs names $f, but package.ps1 does not refuse to ship it" -ForegroundColor Red; $fail++
    }
}
$settings = $forbidden | Where-Object { $_ -match '^halo_vr_[^\\]+\.(cfg|json|txt)$' }
foreach ($f in $settings) {
    if ($owned -notcontains $f) {
        Write-Host "FAIL: package.ps1 refuses $f as the player's, but the launcher would not carry it across" -ForegroundColor Red; $fail++
    }
}
if ($fail) { exit 1 }
Write-Host ("OK: {0} player files, both lists agree" -f $owned.Count) -ForegroundColor Green
exit 0
