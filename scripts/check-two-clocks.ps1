<#
.SYNOPSIS
  Fail if code places something the player sees without saying which frame it is rebuilt in.

.DESCRIPTION
  THE TWO CLOCKS. The game ticks at about 32 Hz; the headset draws at 90 Hz or more. Anything placed from
  a game-tick sample and shown at render rate is stale by up to a tick, and the error grows with how fast
  the thing moves: it hops or trails while the player walks, turns or moves a hand, and settles the
  instant they stop. A still test never shows it. The fix is always to publish an offset in a frame that
  the render path rebuilds fresh (the room, the head, a controller, the rig, the render pass itself), and
  choosing that frame is the design decision. This project shipped the same mistake eight times, each
  time in a first implementation that worked in a still test.

  So every call that places something visible must say, in a comment within 6 lines above it (or 2
  below), which frame it rides and why:

      // TWO-CLOCKS: room (marker_render_anchor below) -- the render pass re-places it every frame
      holster_marker_place(m, world);

  The calls checked: xrlayer_notice_quad, xrlayer_notice_reticule (compositor quads) and
  holster_marker_place / holster_marker_place_rot (in-scene markers). A site that really does publish a
  moving point from the tick is marked UNANCHORED with what moves it; those are listed on every run, as
  known debt, and never fail the check. Writing the marker is the point: it forces the frame to be
  decided when the placement is written, not after a player reports it hopping.

  The rule and its incidents: the repo CLAUDE.md "TWO CLOCKS" section; the general lesson and the three
  design questions: the vr-game-conversion skill, references/spaces-and-transforms.md section 2.

.PARAMETER SrcRoot
  The source tree to scan. Default: this repo's src (a worktree's build passes its own).

.PARAMETER Audit
  Also print every placement site with its marker. Exit code is unaffected.

.EXAMPLE
  scripts\check-two-clocks.ps1
  scripts\check-two-clocks.ps1 -Audit
#>
[CmdletBinding()]
param(
    [string]$SrcRoot = '',
    [switch]$Audit
)

$ErrorActionPreference = 'Stop'
if ($SrcRoot -eq '') { $SrcRoot = Join-Path (Split-Path -Parent $PSScriptRoot) 'src' }
$src = (Resolve-Path $SrcRoot).Path.TrimEnd('\')
# XrLayer defines the compositor calls; its own uses are the implementation, not placements.
$skip = @('XrLayer.cpp', 'XrLayer.hpp')
$call = 'xrlayer_notice_quad\s*\(|xrlayer_notice_reticule\s*\(|holster_marker_place(_rot)?\s*\('

$files = @(Get-ChildItem $src -Recurse -File -Include *.cpp, *.hpp, *.inl, *.h |
           Where-Object { $_.FullName -notmatch '\\thirdparty\\' } | Sort-Object FullName)

$violations = New-Object System.Collections.Generic.List[string]
$unanchored = New-Object System.Collections.Generic.List[string]
$sites = New-Object System.Collections.Generic.List[string]
foreach ($f in $files) {
    $rel = $f.FullName.Substring($src.Length + 1)
    if ($skip -contains $rel) { continue }
    $lines = [System.IO.File]::ReadAllLines($f.FullName)
    for ($i = 0; $i -lt $lines.Length; $i++) {
        $line = $lines[$i]
        # Code only: cut a trailing // comment, skip block-comment lines. (Naive about // inside a string.)
        $code = $line
        $cut = $code.IndexOf('//')
        if ($cut -ge 0) { $code = $code.Substring(0, $cut) }
        $lead = $code.TrimStart()
        if ($lead.StartsWith('*') -or $lead.StartsWith('/*')) { continue }
        $m = [regex]::Match($code, $call)
        if (-not $m.Success) { continue }
        # A definition or declaration is not a placement; neither is the name inside a string literal.
        # (Only where the name directly follows a return type: a call inside a one-line function body is still a call.)
        if ($lead -match '^(static\s+|inline\s+|extern\s+)*(void|bool|API::UObject\s*\*|uevr::API::UObject\s*\*)\s*(halo::)?(xrlayer_notice_quad|xrlayer_notice_reticule|holster_marker_place(_rot)?)\s*\(') { continue }
        $before = $code.Substring(0, $m.Index)
        if ((($before.ToCharArray() | Where-Object { $_ -eq '"' }).Count % 2) -eq 1) { continue }
        $lo = [Math]::Max(0, $i - 6); $hi = [Math]::Min($lines.Length - 1, $i + 2)
        $marker = $null
        for ($k = $lo; $k -le $hi; $k++) {
            $p = $lines[$k].IndexOf('TWO-CLOCKS:')
            if ($p -ge 0) { $marker = $lines[$k].Substring($p + 11).Trim(); break }
        }
        $where = 'src\{0}:{1}' -f $rel, ($i + 1)
        if ($null -eq $marker) {
            $violations.Add(('  {0}: {1}' -f $where, $line.Trim()))
        } else {
            $sites.Add(('  {0}: {1}' -f $where, $marker))
            if ($marker -match '^UNANCHORED') { $unanchored.Add(('  {0}: {1}' -f $where, $marker)) }
        }
    }
}

if ($Audit) {
    Write-Host ('AUDIT -- {0} placement sites and the frame each rides:' -f $sites.Count)
    $sites | ForEach-Object { Write-Host $_ }
}
if ($unanchored.Count -gt 0) {
    Write-Host ('two-clocks: {0} known UNANCHORED placement(s) -- they publish a moving point from the tick (debt, not a failure):' -f $unanchored.Count)
    $unanchored | ForEach-Object { Write-Host $_ }
}
if ($violations.Count -gt 0) {
    Write-Host ''
    Write-Host ('two-clocks: FAIL -- {0} placement(s) with no TWO-CLOCKS marker:' -f $violations.Count) -ForegroundColor Red
    $violations | ForEach-Object { Write-Host $_ }
    Write-Host ''
    Write-Host '  Before placing anything the player sees, decide: what moves it between game ticks (walking or'
    Write-Host '  turning, the head, a hand, the gun, a vehicle, nothing), and which frame the render path rebuilds'
    Write-Host '  from THAT mover (room/view-relative, head-relative, xrlayer_set_quad_device_relative for the hand,'
    Write-Host '  rig-relative, a render-pass re-place such as marker_render_anchor, or a fixed world point). Then'
    Write-Host '  write it within 6 lines above the call:  // TWO-CLOCKS: <frame> -- <what moves it / why>'
    Write-Host '  A tick-time point for something that moves is UNANCHORED: say so, and what moves it.'
    exit 1
}
Write-Host ('two-clocks: OK ({0} placement sites, every one names its frame)' -f $sites.Count)
exit 0
