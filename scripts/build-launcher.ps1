<#
.SYNOPSIS
  Build the launcher (HaloCEVRLauncher.exe), its inject helper (HaloCEVRInject.exe) and their tests.

.DESCRIPTION
  Plain cl.exe, like build.ps1: x64, /MT (no CRT redistributable), /O2, C++20. No UEVR SDK needed.
  Output goes to build\launcher\. -Test also runs the unit tests (no game, no network).

  The launcher must import nothing that writes into another process: antivirus scores a program that
  installs files AND injects as a trojan, which is why injection lives in HaloCEVRInject.exe. This
  script checks the launcher's import table and fails the build if WriteProcessMemory,
  CreateRemoteThread or VirtualAllocEx appears in it.
#>
[CmdletBinding()]
param(
    [switch]$Test,
    [switch]$InjectOnly,
    [switch]$TestsOnly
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

if ($TestsOnly) {
    $tests = Invoke-Cl 'launcher_tests' @('tests\launcher_tests.cpp', 'src\profile.cpp', 'src\sha256.cpp') @('/DCONSOLE') @('/SUBSYSTEM:CONSOLE', 'bcrypt.lib', 'shlwapi.lib', 'advapi32.lib')
    & $tests
    exit $LASTEXITCODE
}

$inject = Invoke-Cl 'HaloCEVRInject' @('inject\inject.cpp') @('/DCONSOLE') @('/SUBSYSTEM:CONSOLE', 'kernel32.lib')

if (-not $InjectOnly) {
    $launcherSources = @('src\launcher.cpp', 'src\profile.cpp', 'src\game.cpp', 'src\sha256.cpp')
    $launcher = Invoke-Cl 'HaloCEVRLauncher' $launcherSources @("/DHALOCEVR_LAUNCHER_VERSION=`"\`"$(git -C $repo rev-parse --short HEAD)\`"`"") @(
        '/SUBSYSTEM:WINDOWS', '/MANIFEST:EMBED', "/MANIFESTINPUT:`"$(Join-Path $src 'HaloCEVRLauncher.manifest')`"",
        'user32.lib', 'gdi32.lib', 'shell32.lib', 'ole32.lib', 'advapi32.lib', 'comctl32.lib', 'bcrypt.lib', 'shlwapi.lib', 'runtimeobject.lib')

    # THE SPLIT, ENFORCED: the launcher may not import process-writing APIs.
    $imports = cmd /c "`"$vcvars`" >nul 2>&1 && dumpbin /nologo /imports `"$launcher`"" 2>&1
    $bad = @('WriteProcessMemory', 'CreateRemoteThread', 'CreateRemoteThreadEx', 'VirtualAllocEx', 'NtWriteVirtualMemory') |
        Where-Object { $name = $_; $imports | Where-Object { $_ -match "\b$name\b" } }
    if ($bad) { Write-Host "SPLIT BROKEN: HaloCEVRLauncher.exe imports $($bad -join ', ')" -ForegroundColor Red; exit 1 }
    Write-Host 'split OK: the launcher imports no process-writing API' -ForegroundColor Green

    if ($Test) {
        $tests = Invoke-Cl 'launcher_tests' @('tests\launcher_tests.cpp', 'src\profile.cpp', 'src\sha256.cpp') @('/DCONSOLE') @('/SUBSYSTEM:CONSOLE', 'bcrypt.lib', 'shlwapi.lib', 'advapi32.lib')
        & $tests
        if ($LASTEXITCODE -ne 0) { Write-Host "TESTS FAILED ($LASTEXITCODE)" -ForegroundColor Red; exit 1 }
    }
}
exit 0
