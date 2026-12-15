<#
.SYNOPSIS
  Build the launcher (HaloCEVRLauncher.exe), its inject helper (HaloCEVRInject.exe) and their tests.

.DESCRIPTION
  The launcher (launcher\app) is a .NET 6 WPF program, published as one exe that uses the player's
  .NET desktop runtime. The helper (launcher\inject) is plain cl.exe, /MT. Output goes to
  build\launcher\. No UEVR SDK needed.

  -Test        also runs the offline tests (no game, no network, temporary folders only)
  -Dev         also builds build\launcher\dev\HaloCEVRLauncher.exe with the screenshot switch
               (launcher\app\DevTools.cs); never ship that one
  -NoRestore   use only NuGet packages already on this machine

  The launcher must never write into another process: antivirus scores a program that installs files
  AND injects as a trojan, which is why injection lives in HaloCEVRInject.exe. This script fails the
  build if the launcher's own code names a process-writing API.
#>
[CmdletBinding()]
param(
    [switch]$Test,
    [switch]$Dev,
    [switch]$NoRestore
)

$ErrorActionPreference = 'Stop'
$repo   = Split-Path -Parent $PSScriptRoot
$src    = Join-Path $repo 'launcher'
$outDir = Join-Path $repo 'build\launcher'
if (-not (Test-Path $outDir)) { New-Item -ItemType Directory -Path $outDir -Force | Out-Null }

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath  = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) {
    # Same fallback as build.ps1: some Build Tools installs answer nothing to the component query.
    $vsPath = & $vswhere -all -latest -products * -property installationPath
    if ($vsPath -and -not (Test-Path (Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'))) { $vsPath = $null }
}
if (-not $vsPath) { throw 'No Visual Studio C++ toolchain found (install VS Build Tools with the C++ workload).' }
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'

# One cl run per target, every argument in a UTF-16 response file (see build.ps1 for why).
function Invoke-Cl([string]$name, [string[]]$sources, [string[]]$extra, [string[]]$libs) {
    $exe = Join-Path $outDir "$name.exe"
    $obj = Join-Path $outDir "obj_$name"
    if (-not (Test-Path $obj)) { New-Item -ItemType Directory -Path $obj | Out-Null }
    $rsp = Join-Path $outDir "$name.cl.rsp"
    $lines = @('/nologo', '/MT', '/O2', '/EHsc', '/std:c++20', '/W4', '/WX', '/utf-8',
               '/DUNICODE', '/D_UNICODE', '/DWIN32_LEAN_AND_MEAN', '/DNOMINMAX', "/I`"$src`"")
    $lines += $extra
    $lines += ($sources | ForEach-Object { "`"$(Join-Path $src $_)`"" })
    $lines += @("/Fe:`"$exe`"", "/Fo:`"$obj/`"")
    Set-Content -LiteralPath $rsp -Value $lines -Encoding Unicode
    # cl does not hand a /link section inside a response file to the linker (D9002), so the linker
    # options go on the command line after the response file.
    $linkArgs = ($libs | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }) -join ' '
    Write-Host "Compiling $name..." -ForegroundColor Cyan
    $out = cmd /c "`"$vcvars`" >nul 2>&1 && cl `"@$rsp`" /link $linkArgs 2>&1"
    $rc = $LASTEXITCODE
    $out | Where-Object { $_ -match 'error|warning' } | ForEach-Object { Write-Host "  $_" }
    if ($rc -ne 0 -or -not (Test-Path $exe)) { Write-Host "BUILD FAILED: $name (cl exit $rc)" -ForegroundColor Red; exit 1 }
    Write-Host ("BUILD OK  {0}  ({1:N0} bytes)" -f $exe, (Get-Item $exe).Length) -ForegroundColor Green
    return $exe
}

# Everything dotnet writes stays under build\launcher\, so the source folders stay clean.
function Invoke-DotNet([string]$what, [string[]]$arguments) {
    Write-Host "Building $what..." -ForegroundColor Cyan
    if ($NoRestore) { $arguments += "-p:RestoreSources=$(Join-Path $env:USERPROFILE '.nuget\packages')" }
    $out = & dotnet @arguments -nologo -v:minimal "-p:NuGetAudit=false"
    $rc = $LASTEXITCODE
    $out | Where-Object { $_ -match 'error|warning' } | Select-Object -Unique | ForEach-Object { Write-Host "  $_" }
    if ($rc -ne 0) { Write-Host "BUILD FAILED: $what (dotnet exit $rc)" -ForegroundColor Red; exit 1 }
}

$null = Invoke-Cl 'HaloCEVRInject' @('inject\inject.cpp') @('/DCONSOLE') @('/SUBSYSTEM:CONSOLE', 'kernel32.lib')

$project = Join-Path $src 'app\HaloCEVRLauncher.csproj'
$publish = Join-Path $outDir 'publish'
Invoke-DotNet 'HaloCEVRLauncher' @('publish', $project, '-c', 'Release', '-o', $publish, "-p:IntermediateOutputPath=$outDir\obj_app\", "-p:OutputPath=$outDir\bin_app\")
$launcher = Join-Path $outDir 'HaloCEVRLauncher.exe'
Copy-Item (Join-Path $publish 'HaloCEVRLauncher.exe') $launcher -Force

# THE SPLIT, ENFORCED: the launcher's own code may not name a process-writing API. (Its assembly is
# checked before it goes into the single file, whose bundled libraries are not ours.)
$assembly = [IO.File]::ReadAllBytes((Get-ChildItem (Join-Path $outDir 'obj_app') -Filter HaloCEVRLauncher.dll -Recurse | Select-Object -First 1).FullName)
$text = [Text.Encoding]::ASCII.GetString($assembly) + [Text.Encoding]::Unicode.GetString($assembly)
$bad = 'WriteProcessMemory', 'CreateRemoteThread', 'VirtualAllocEx', 'NtWriteVirtualMemory', 'SetWindowsHookEx' | Where-Object { $text.Contains($_) }
if ($bad) { Write-Host "SPLIT BROKEN: the launcher names $($bad -join ', ')" -ForegroundColor Red; exit 1 }
if (-not $text.Contains('QueryFullProcessImageName')) { Write-Host 'The split check read the wrong file.' -ForegroundColor Red; exit 1 }
Write-Host 'split OK: the launcher names no process-writing API' -ForegroundColor Green
Write-Host ("BUILD OK  {0}  ({1:N0} bytes)" -f $launcher, (Get-Item $launcher).Length) -ForegroundColor Green

if ($Dev) {
    Invoke-DotNet 'HaloCEVRLauncher (dev)' @('publish', $project, '-c', 'Release', '-o', (Join-Path $outDir 'dev'), '-p:LauncherDev=true', "-p:IntermediateOutputPath=$outDir\obj_dev\", "-p:OutputPath=$outDir\bin_dev\")
}

if ($Test) {
    & (Invoke-Cl 'inject_policy_tests' @('tests\inject_policy_tests.cpp') @('/DCONSOLE') @('/SUBSYSTEM:CONSOLE'))
    if ($LASTEXITCODE -ne 0) { Write-Host "TESTS FAILED ($LASTEXITCODE)" -ForegroundColor Red; exit 1 }
    Invoke-DotNet 'LauncherTests' @('build', (Join-Path $src 'tests\LauncherTests.csproj'), '-c', 'Release', '-o', (Join-Path $outDir 'tests'), "-p:IntermediateOutputPath=$outDir\obj_tests\")
    & (Join-Path $outDir 'tests\LauncherTests.exe')
    if ($LASTEXITCODE -ne 0) { Write-Host "TESTS FAILED ($LASTEXITCODE)" -ForegroundColor Red; exit 1 }
}
exit 0
