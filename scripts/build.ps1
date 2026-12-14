<#
.SYNOPSIS
  Build halo_vr.dll from every .cpp under src/ against the UEVR plugin SDK.

.DESCRIPTION
  One translation unit, MSVC x64, no other dependencies. The UEVR SDK headers are consumed from a
  praydog/UEVR checkout (they are not vendored here; UEVR's license is all-rights-reserved).

.PARAMETER SdkPath
  Path to a praydog/UEVR checkout (the folder containing include\uevr). Defaults to $env:UEVR_SDK.

.PARAMETER Deploy
  Also copy the built DLL into %APPDATA%\UnrealVRMod\HaloCampaignEvolved\plugins\.
#>
[CmdletBinding()]
param(
    [string]$SdkPath = $env:UEVR_SDK,
    [switch]$Deploy
)

$ErrorActionPreference = 'Stop'

$repo   = Split-Path -Parent $PSScriptRoot
$srcDir = Join-Path $repo 'src'
$outDir = Join-Path $repo 'build'
$dll    = Join-Path $outDir 'halo_vr.dll'

# Every .cpp under src\ is compiled - add a file, it builds, no script edit needed.
# (UEVR's own plugin targets glob the same way; see cmake.toml in a praydog/UEVR checkout.)
#
# THIS IS WHY THE OPENXR API LAYER LIVES IN apilayer\ AND NOT UNDER src\. The layer is a SECOND,
# SEPARATE DLL: it is loaded by the OpenXR loader rather than by UEVR, it has its own DllMain and
# its own required export, and it runs in processes where halo_vr.dll is not present at all. A
# recursive glob would quietly compile it into the plugin, where its DllMain and exports would be
# merged into ours - which builds fine and produces a layer that no loader can ever load, and a
# plugin carrying code that has no business in it. Build it with scripts\build-apilayer.ps1.
$srcFiles = @(Get-ChildItem $srcDir -Filter *.cpp -Recurse -File -ErrorAction SilentlyContinue | Sort-Object FullName)

# The structural rule above is invisible the moment someone moves a file, so assert it rather than
# trusting the folder layout. This catches the layer being relocated under src\ - by a merge, a
# refactor, or someone tidying - at build time, in one line, instead of at the far end of a release.
$layerSrc = @($srcFiles | Where-Object {
    Select-String -LiteralPath $_.FullName -Pattern 'xrNegotiateLoaderApiLayerInterface' -Quiet
})
if ($layerSrc.Count -gt 0) {
    throw ("OpenXR API LAYER source found under src\ and would be compiled into halo_vr.dll: {0}`n" -f
              (($layerSrc | ForEach-Object { $_.FullName.Replace("$repo\", '') }) -join ', ')) +
          'The layer is a separate DLL. Move it back under apilayer\src\ and build it with scripts\build-apilayer.ps1.'
}

if (-not $SdkPath) { throw 'Set -SdkPath or $env:UEVR_SDK to a praydog/UEVR checkout (see COMPILING.md).' }
$incDir = Join-Path $SdkPath 'include'
if (-not (Test-Path (Join-Path $incDir 'uevr\API.hpp'))) { throw "UEVR SDK headers not found under: $incDir" }
if ($srcFiles.Count -eq 0) { throw "No .cpp files found under: $srcDir" }
if (-not (Test-Path $outDir)) { New-Item -ItemType Directory -Path $outDir | Out-Null }

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath  = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsPath) {
    # The component query answers nothing on some Build Tools installs whose instance is flagged
    # incomplete even though a working x64 cl.exe is present (scripts\build-local.ps1 exists for
    # the same reason). -all lists those instances too; vcvars64.bat is the real test.
    # WITHOUT THIS, PACKAGING CANNOT RUN AT ALL on such a machine: package.ps1 calls this script
    # first, so the fallbacks in the two layer scripts do not help -- the release stops here.
    $vsPath = & $vswhere -all -latest -products * -property installationPath
    if ($vsPath -and -not (Test-Path (Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'))) { $vsPath = $null }
}
if (-not $vsPath) { throw 'No Visual Studio C++ toolchain found (install VS Build Tools with the C++ workload).' }
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'

# x64 toolchain: the DLL is loaded into an x64 game. /MT so no CRT redistributable is needed.
#
# EVERY ARGUMENT GOES IN A RESPONSE FILE, NOT ON THE COMMAND LINE. Passing the sources inline is
# what this script used to do, and it broke the moment the tree grew: `cmd /c` caps a command line
# at 8191 characters, and with ~100 absolute source paths the build died with
#
#     The command line is too long.
#     BUILD FAILED (cl exit 1)
#
# before compiling a single file. It failed on CI for three consecutive pushes to `development`
# while still building locally, because the dev-loop script invokes cl differently -- so the only
# people who saw it were contributors and CI, which is the worst possible audience for it. The file
# count only ever grows, so an inline command line is a limit the tree walks into again later.
#
# UTF-16LE with a BOM is deliberate: cl reads a response file in the current ANSI codepage unless
# it finds a Unicode BOM, so a contributor whose checkout path contains non-ASCII characters would
# otherwise get mojibake'd paths and a "cannot open source file" that names the file correctly in
# the error text. Set-Content -Encoding Unicode writes UTF-16LE with the BOM cl looks for.
#
# One argument per line: response files are whitespace-separated, and a line each keeps the file
# readable when a build has to be diagnosed from CI output alone. It is left on disk next to the
# objects on purpose, so a failed build can be reproduced exactly with `cl @build\halo_vr.cl.rsp`.
$rsp = Join-Path $outDir 'halo_vr.cl.rsp'
$rspLines = @(
    '/nologo', '/LD', '/MT', '/O2', '/EHsc', '/std:c++20',
    "/I`"$incDir`"",
    "/I`"$srcDir`""
)
# A build CI makes from a release tag is the only one that knows which release it is, so it alone shows its version
# in the menu's title (HALO_VR_TAGGED_BUILD, Plugin.cpp). GitHub sets GITHUB_REF_TYPE for every workflow run.
if ($env:GITHUB_REF_TYPE -eq 'tag') { $rspLines += '/DHALO_VR_TAGGED_BUILD=1' }
$rspLines += ($srcFiles | ForEach-Object { "`"$($_.FullName)`"" })
$rspLines += @(
    "/Fe:`"$dll`"",
    "/Fo:`"$outDir/`"",
    '/link', 'user32.lib', 'gdi32.lib'
)
Set-Content -LiteralPath $rsp -Value $rspLines -Encoding Unicode

Write-Host ("Compiling halo_vr ({0} source file{1})..." -f $srcFiles.Count, $(if($srcFiles.Count -eq 1){''}else{'s'})) -ForegroundColor Cyan
$srcFiles | ForEach-Object { Write-Host "  $($_.FullName.Replace("$repo\",''))" -ForegroundColor DarkGray }
$out = cmd /c "`"$vcvars`" >nul 2>&1 && cl `"@$rsp`" 2>&1"
$rc  = $LASTEXITCODE
$out | Where-Object { $_ -match 'error|warning C|Plugin\.cpp' } | ForEach-Object { Write-Host "  $_" }

if ($rc -ne 0 -or -not (Test-Path $dll)) {
    Write-Host "BUILD FAILED (cl exit $rc)" -ForegroundColor Red
    exit 1
}
Write-Host ("BUILD OK  ({0:N0} bytes)  -> {1}" -f (Get-Item $dll).Length, $dll) -ForegroundColor Green

if ($Deploy) {
    $live = Join-Path $env:APPDATA 'UnrealVRMod\HaloCampaignEvolved\plugins\halo_vr.dll'
    $liveDir = Split-Path -Parent $live
    if (-not (Test-Path $liveDir)) { New-Item -ItemType Directory -Path $liveDir -Force | Out-Null }
    try {
        Copy-Item -Path $dll -Destination $live -Force
        Write-Host "DEPLOYED -> $live" -ForegroundColor Green
    } catch {
        Write-Host 'DEPLOY FAILED - the DLL is locked. Close the game first.' -ForegroundColor Red
        exit 2
    }
}
