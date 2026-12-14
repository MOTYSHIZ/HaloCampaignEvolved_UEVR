<#
.SYNOPSIS
  Assemble the launcher package: one zip a player unzips anywhere and double-clicks.

.DESCRIPTION
  Inputs, all built or downloaded beforehand (this script compiles nothing):
    -ModZip   the mod zip package.ps1 produced (its root is the profile's contents)
    -UevrDir  the UEVR add-on, extracted (UEVRBackend.dll, openxr_loader.dll, SHA256SUMS.txt, ...)
    build\launcher\HaloCEVRLauncher.exe and HaloCEVRInject.exe (scripts\build-launcher.ps1)

  Output (-Out, default build\HaloCEVR-Launcher.zip), one folder "HaloCEVR" holding:
    HaloCEVRLauncher.exe
    PACKAGE-MANIFEST.sha256   every other file, which is what the launcher checks at start and updates by
    ModFiles\   the mod zip's contents + INSTALL-MANIFEST.sha256 + BUILD-IDENTITY.txt
    UEVR\       the add-on's contents + HaloCEVRInject.exe, without UEVRInjector.exe: the launcher replaces it
    DIAGNOSTIC-BUILD.txt      only with -Diagnostic

  The launcher's updater finds a release's package by its name: upload it as HaloCEVR-Launcher.zip or
  HaloCEVR-Launcher-<version>.zip, one per release.

  -Diagnostic "<name>" -Note "<what it is for>" makes a diagnostic build: the launcher shows the note
  under "What this build is for" (several lines are fine: say what to do and what to send back) and
  has no updates, so the files in it stay the ones that were sent. Never upload one to a release.

  The add-on is checked against its own SHA256SUMS.txt first, and the mod payload is refused if it
  holds a player's own file. Nothing is published.
#>
[CmdletBinding()]
param(
    [string]$ModZip,
    [Parameter(Mandatory)][string]$UevrDir,
    [string]$ReleaseTag = '',
    [string]$ModCommit = '',      # the commit the mod zip was built from, when it is not this checkout's
    [string]$Diagnostic = '',
    [string]$Note = '',
    [ValidateSet('release', 'dev')][string]$BuildKind = 'release',
    [string]$Out
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
if (-not $ModZip) { $ModZip = Join-Path $repo 'build\HaloCampaignEvolved.zip' }
if (-not $Out) { $Out = Join-Path $repo $(if ($Diagnostic) { 'build\HaloCEVR-Launcher-diagnostic.zip' } else { 'build\HaloCEVR-Launcher.zip' }) }
if ($Diagnostic -and -not $Note.Trim()) { throw 'A diagnostic build needs -Note: what it is for, shown to the player.' }
$bin = Join-Path $repo 'build\launcher'
foreach ($need in @($ModZip, (Join-Path $UevrDir 'SHA256SUMS.txt'), (Join-Path $bin 'HaloCEVRLauncher.exe'), (Join-Path $bin 'HaloCEVRInject.exe'))) {
    if (-not (Test-Path -LiteralPath $need)) { throw "Missing input: $need" }
}

& (Join-Path $PSScriptRoot 'check-launcher-user-owned.ps1')
if ($LASTEXITCODE -ne 0) { throw 'The player-file lists disagree; fix them before packaging.' }

$stage = Join-Path $repo 'build\launcher-stage'
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
$root = Join-Path $stage 'HaloCEVR'
$mod = Join-Path $root 'ModFiles'
$uevr = Join-Path $root 'UEVR'
New-Item -ItemType Directory -Force -Path $mod, $uevr | Out-Null

# UEVR: the add-on as shipped, checked against its own list, plus our inject helper.
Copy-Item (Join-Path $UevrDir '*') $uevr -Recurse -Force
$bad = 0
foreach ($line in Get-Content (Join-Path $uevr 'SHA256SUMS.txt')) {
    if ($line -notmatch '^([0-9A-Fa-f]{64})  (.+)$') { continue }
    $file = Join-Path $uevr ($Matches[2] -replace '/', '\')
    if (-not (Test-Path -LiteralPath $file) -or (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne $Matches[1].ToUpperInvariant()) {
        Write-Host "UEVR add-on file does not match its SHA256SUMS.txt: $($Matches[2])" -ForegroundColor Red; $bad++
    }
}
if ($bad) { throw 'The UEVR add-on is not intact.' }
$injector = Join-Path $uevr 'UEVRInjector.exe'
if (Test-Path -LiteralPath $injector) {
    Remove-Item -LiteralPath $injector
    $sums = Get-Content (Join-Path $uevr 'SHA256SUMS.txt') | Where-Object { $_ -notmatch '  UEVRInjector\.exe$' }
    [IO.File]::WriteAllText((Join-Path $uevr 'SHA256SUMS.txt'), (($sums -join "`n") + "`n"))
}
Copy-Item (Join-Path $bin 'HaloCEVRInject.exe') $uevr -Force
Copy-Item (Join-Path $bin 'HaloCEVRLauncher.exe') $root -Force

# ModFiles: the mod zip's contents, then the manifest of exactly those files.
Expand-Archive -LiteralPath $ModZip -DestinationPath $mod -Force
$owned = 'halo_vr_user.cfg', 'halo_vr_calib.cfg', 'halo_vr_calib_left.cfg', 'halo_vr_weapons.cfg', 'halo_vr_handposes.json',
         'halo_vr_palette_calib.cfg', 'halo_vr_vehcams.json', 'halo_vr_vehcams_last.txt', 'halo_vr_reloads.json', 'halo_vr_restposes.txt'
$files = Get-ChildItem -LiteralPath $mod -Recurse -File | Sort-Object FullName
$lines = foreach ($f in $files) {
    $rel = $f.FullName.Substring($mod.Length + 1)
    $leaf = $f.Name.ToLowerInvariant()
    if ($rel -notmatch '\\' -and ($owned -contains $leaf -or $leaf -like 'halo_vr_calib_*.cfg')) { throw "The mod zip holds a player's own file: $rel" }
    if ($rel -like 'data\Controls Presets\*') { throw "The mod zip holds a player's own file: $rel" }
    '{0}  {1}' -f (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash.ToLowerInvariant(), ($rel -replace '\\', '/')
}
[IO.File]::WriteAllText((Join-Path $mod 'INSTALL-MANIFEST.sha256'), (($lines -join "`n") + "`n"))
$commit = (git -C $repo rev-parse HEAD).Trim()
if (-not $ModCommit) { $ModCommit = $commit }
$identity = "source_commit=$ModCommit`nlauncher_commit=$commit`nbuild_kind=$BuildKind`nrelease_tag=$ReleaseTag`n"
[IO.File]::WriteAllText((Join-Path $mod 'BUILD-IDENTITY.txt'), $identity)

if ($Diagnostic) {
    [IO.File]::WriteAllText((Join-Path $root 'DIAGNOSTIC-BUILD.txt'), "build=$Diagnostic`n$((($Note.Trim() -split '\r?\n') | ForEach-Object { "note=$($_.Trim())" }) -join "`n")`n")
}

# The package's own list, last: everything in it but the list itself.
$all = Get-ChildItem -LiteralPath $root -Recurse -File | Sort-Object FullName | ForEach-Object {
    '{0}  {1}' -f (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant(), ($_.FullName.Substring($root.Length + 1) -replace '\\', '/')
}
[IO.File]::WriteAllText((Join-Path $root 'PACKAGE-MANIFEST.sha256'), (($all -join "`n") + "`n"))

if (Test-Path $Out) { Remove-Item -Force $Out }
Compress-Archive -Path $root -DestinationPath $Out
$hash = (Get-FileHash $Out -Algorithm SHA256).Hash
Write-Host ("PACKAGED {0}  ({1:N0} bytes, {2} mod files)  SHA-256 {3}" -f $Out, (Get-Item $Out).Length, $files.Count, $hash) -ForegroundColor Green
