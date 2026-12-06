# Builds the public release: dist\release\CrimsonDesertMultiplayer-v<version>.zip
# with the ASI loader, the mod, the host's and the guest's configs, the
# instructions (Spanish and English), the GPL licence, the third-party licenses,
# CREDITS, PRIVACY and SOURCE.txt (where the source of exactly this build is); plus a
# separate zip with the debug symbols (cdmp.pdb), to keep and NOT to publish.
# The version is the one in CMakeLists.txt. Build first (.\scripts\build.ps1).
#
#   .\scripts\package_release.ps1

param(
    [ValidateSet('Debug', 'Release', 'RelWithDebInfo')]
    [string]$Config = 'RelWithDebInfo'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$bin = Join-Path $root "build\bin\$Config"
foreach ($f in 'cdmp.asi', 'cdmp.pdb') {
    if (-not (Test-Path (Join-Path $bin $f))) { throw "Build first: $f not found in $bin" }
}
$cmake = Get-Content (Join-Path $root 'CMakeLists.txt') -Raw
if ($cmake -notmatch 'project\(\w+ VERSION ([0-9.]+)') { throw 'No VERSION in CMakeLists.txt' }
$version = $Matches[1]

$name = "CrimsonDesertMultiplayer-v$version"
$out = Join-Path $root 'dist\release'
$staging = Join-Path $out $name
if (Test-Path $staging) { Remove-Item -Recurse -Force $staging }
New-Item -ItemType Directory -Force $staging | Out-Null

$public = Join-Path $root 'kit\public'
Copy-Item (Join-Path $root 'third_party\ultimate-asi-loader\v9.7.4\dinput8.dll') (Join-Path $staging 'winmm.dll')
Copy-Item (Join-Path $bin 'cdmp.asi') $staging
# Two profiles; cdmp.ini starts as the guest's (the host renames theirs).
foreach ($f in 'cdmp.ini.anfitrion', 'cdmp.ini.invitado', 'LEEME.txt', 'README.txt', 'THIRD-PARTY-NOTICES.txt') {
    Copy-Item (Join-Path $public $f) $staging
}
Copy-Item (Join-Path $public 'cdmp.ini.invitado') (Join-Path $staging 'cdmp.ini')
Copy-Item (Join-Path $root 'LICENSE') (Join-Path $staging 'LICENSE.txt')
Copy-Item (Join-Path $root 'CREDITS.md') (Join-Path $staging 'CREDITS.txt')
Copy-Item (Join-Path $root 'PRIVACY.md') (Join-Path $staging 'PRIVACY.txt')
# GPL-3 section 6: say where the Corresponding Source of exactly this build is.
$commit = (& git -C $root rev-parse HEAD 2>$null)
if (-not $commit) { $commit = 'unknown (not built from a git checkout)' }
@(
    "Crimson Desert Multiplayer (CDMP) $version - source code",
    '',
    'CDMP is free software under the GNU GPL version 3 (LICENSE.txt). The complete source code of',
    'this build, with the scripts to build it, is at:',
    '',
    '  https://github.com/itschaoticdev/cdmp',
    "  commit $commit",
    '',
    'If that link ever stops working, ask in the CDMP Discord (https://discord.gg/wv3TCdW7b4) and',
    'you will get the source of this exact build, at no charge beyond the cost of sending it.',
    '',
    'Based on Crimson Desert Multiplayer by ByJunter (GPL-3.0): https://github.com/ByJunter/CrimsonDesertMultiplayer',
    'Not affiliated with or endorsed by Pearl Abyss.'
) | Set-Content -Encoding utf8 (Join-Path $staging 'SOURCE.txt')

Get-ChildItem $staging -File | Where-Object Name -ne 'SHA256.txt' | ForEach-Object {
    '{0}  {1}' -f (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower(), $_.Name
} | Set-Content -Encoding ascii (Join-Path $staging 'SHA256.txt')

$zip = Join-Path $out "$name.zip"
if (Test-Path $zip) { Remove-Item $zip }
Compress-Archive -Path (Join-Path $staging '*') -DestinationPath $zip

# Mod-manager zip (Vortex / MO2 / by hand): one bin64 folder that goes onto the GAME folder, so the files land
# next to CrimsonDesert.exe. Same files as the manual zip, minus the two profiles (cdmp.ini is the guest's;
# the launcher or the readme explains switching to host). Readme / licence files keep a CDMP- prefix so they
# can't collide with another mod's README.txt in bin64.
$mmName = "$name-mod-manager"
$mmStaging = Join-Path $out $mmName
if (Test-Path $mmStaging) { Remove-Item -Recurse -Force $mmStaging }
$mmBin = Join-Path $mmStaging 'bin64'
New-Item -ItemType Directory -Force $mmBin | Out-Null
foreach ($f in 'winmm.dll', 'cdmp.asi', 'cdmp.ini') { Copy-Item (Join-Path $staging $f) $mmBin }
Copy-Item (Join-Path $staging 'README.txt') (Join-Path $mmBin 'CDMP-README.txt')
Copy-Item (Join-Path $staging 'LICENSE.txt') (Join-Path $mmBin 'CDMP-LICENSE.txt')
Copy-Item (Join-Path $staging 'THIRD-PARTY-NOTICES.txt') (Join-Path $mmBin 'CDMP-THIRD-PARTY-NOTICES.txt')
Get-ChildItem $mmBin -File | ForEach-Object {
    '{0}  bin64/{1}' -f (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLower(), $_.Name
} | Set-Content -Encoding ascii (Join-Path $mmStaging 'SHA256.txt')
$mmZip = Join-Path $out "$mmName.zip"
if (Test-Path $mmZip) { Remove-Item $mmZip }
# Not Compress-Archive: on Windows PowerShell 5.1 it writes "bin64\cdmp.asi" with a backslash, which mod managers
# and unzip read as one odd file name instead of a folder. .NET's ZipFile writes "bin64/cdmp.asi".
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$archive = [IO.Compression.ZipFile]::Open($mmZip, [IO.Compression.ZipArchiveMode]::Create)
try {
    Get-ChildItem $mmStaging -Recurse -File | ForEach-Object {
        $entry = $_.FullName.Substring($mmStaging.Length + 1).Replace('\', '/')
        [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, $_.FullName, $entry, [IO.Compression.CompressionLevel]::Optimal)
    }
} finally { $archive.Dispose() }

# Symbols of exactly this cdmp.asi: needed to read a crash dump later.
$symbols = Join-Path $out "$name-symbols-NO-PUBLICAR.zip"
if (Test-Path $symbols) { Remove-Item $symbols }
Compress-Archive -Path (Join-Path $bin 'cdmp.pdb'), (Join-Path $bin 'cdmp.asi') -DestinationPath $symbols

Write-Host "Release: $zip ($([math]::Round((Get-Item $zip).Length / 1KB)) KB)"
Write-Host "Mod-manager zip: $mmZip ($([math]::Round((Get-Item $mmZip).Length / 1KB)) KB)"
Write-Host "Symbols (keep, do not publish): $symbols"
