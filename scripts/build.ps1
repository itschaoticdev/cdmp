# Configures and builds the project with the installed Visual Studio Build
# Tools, then runs the unit tests.
#
#   .\scripts\build.ps1                    # RelWithDebInfo + tests
#   .\scripts\build.ps1 -Config Debug
#   .\scripts\build.ps1 -SkipTests

param(
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')]
    [string]$Config = 'RelWithDebInfo',
    [switch]$SkipTests,
    # Visual Studio 2026 (MSVC 14.51) is refused unless this is given: its optimizer miscompiles inlined
    # code (CrimsonDesertTogether docs/research/msvc-14.51-miscompila.md, 2026-11-14: wrong offset in the
    # second inlined copy of a function, /O2; 14.44 correct). Releases are built with VS 2022 / 14.44.
    [switch]$AllowVs2026
)
# Native tools write warnings to stderr; with 'Stop' PowerShell 5.1 would turn
# those into terminating errors. Failures are detected via $LASTEXITCODE.
$ErrorActionPreference = 'Continue'
$root = Split-Path $PSScriptRoot -Parent

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$range = if ($AllowVs2026) { '[17.0,19.0)' } else { '[17.0,18.0)' }
$vs = & $vswhere -latest -products * -version $range -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "Visual Studio 2022 / Build Tools with the C++ x64 toolset not found (VS 2026 is refused: -AllowVs2026)" }
$cmakeBin = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
$cmake = Join-Path $cmakeBin 'cmake.exe'
$ctest = Join-Path $cmakeBin 'ctest.exe'

$vsVer = & $vswhere -latest -products * -version $range -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion
$generator = if ($vsVer -like '18.*') { 'Visual Studio 18 2026' } else { 'Visual Studio 17 2022' }
& $cmake -S $root -B "$root\build" -G $generator -A x64 -Wno-dev -Wno-deprecated
if ($LASTEXITCODE) { throw "CMake configure failed ($LASTEXITCODE)" }

& $cmake --build "$root\build" --config $Config --parallel
if ($LASTEXITCODE) { throw "Build failed ($LASTEXITCODE)" }

if (-not $SkipTests) {
    & $ctest --test-dir "$root\build" -C $Config --output-on-failure
    if ($LASTEXITCODE) { throw "Tests failed ($LASTEXITCODE)" }
}

Write-Host "Build OK: $root\build\bin\$Config"
