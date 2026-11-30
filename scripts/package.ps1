# Builds Opal in Release and packs it into dist/Opal-<version>-win64.zip (portable, no installer).
# Usage: powershell -ExecutionPolicy Bypass -File scripts/package.ps1 [-SkipBuild]
# The version comes from project(Opal VERSION x.y.z) in CMakeLists.txt (the app compares it for updates).
param([string]$Version = "", [switch]$SkipBuild)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$cmakeVersion = [regex]::Match((Get-Content (Join-Path $root 'CMakeLists.txt') -Raw), 'project\(Opal VERSION ([0-9.]+)').Groups[1].Value
if (-not $Version) { $Version = $cmakeVersion }
if ($Version -ne $cmakeVersion) { throw "Version $Version doesn't match CMakeLists.txt ($cmakeVersion): the app would keep offering itself as an update." }
$out = Join-Path $root 'build\Release'

if (-not $SkipBuild) {
    cmake --build (Join-Path $root 'build') --config Release
    if ($LASTEXITCODE -ne 0) { throw "Build failed" }
}

$stage = Join-Path $root "dist\Opal"
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force $stage | Out-Null

# Only what Opal needs at runtime
Copy-Item (Join-Path $out 'Opal.exe'), (Join-Path $out 'libvlc.dll'), (Join-Path $out 'libvlccore.dll'), (Join-Path $out 'config.example.json') $stage
Copy-Item (Join-Path $out 'plugins') (Join-Path $stage 'plugins') -Recurse

# libVLC validates plugins.dat against each plugin's timestamp, and .zip keeps timestamps
# only to 2 seconds. Round them first, then rebuild the cache, so it is still valid once unzipped.
$plugins = Join-Path $stage 'plugins'
Get-ChildItem $plugins -Recurse -File | ForEach-Object {
    $t = $_.LastWriteTime
    $_.LastWriteTime = $t.AddTicks(-($t.Ticks % ([TimeSpan]::TicksPerSecond * 2)))
}
Remove-Item (Join-Path $plugins 'plugins.dat') -ErrorAction SilentlyContinue
$cacheGen = Join-Path $root 'build\vlc-tools\vlc-cache-gen.exe'
Copy-Item $cacheGen $stage
& (Join-Path $stage 'vlc-cache-gen.exe') $plugins
if ($LASTEXITCODE -ne 0) { throw "vlc-cache-gen failed" }
Remove-Item (Join-Path $stage 'vlc-cache-gen.exe')
$dat = Get-Item (Join-Path $plugins 'plugins.dat')
$dat.LastWriteTime = $dat.LastWriteTime.AddTicks(-($dat.LastWriteTime.Ticks % ([TimeSpan]::TicksPerSecond * 2)))
Copy-Item (Join-Path $root 'LICENSE') (Join-Path $stage 'LICENSE.txt')
Copy-Item (Join-Path $root 'assets\fonts\OFL.txt') (Join-Path $stage 'FONT-LICENSE.txt')
@"
Opal $Version - lecteur de musique pour Windows 10 et 11 (64 bits)

1. Decompresse ce dossier ou tu veux.
2. Lance Opal.exe. Aucune installation.

Spotify (optionnel) : renomme config.example.json en config.json et mets-y ton
Client ID, ou colle-le directement dans les reglages d'Opal.

Tes donnees (playlists, reglages) : %AppData%\Opal
Licence : GPL-3.0 (LICENSE.txt). Base sur GlassPlayer de Jonzu00.
Inclut libVLC (LGPL-2.1) et la police Manrope (SIL OFL 1.1).
"@ | Set-Content -Encoding utf8 (Join-Path $stage 'LISEZMOI.txt')

$zip = Join-Path $root "dist\Opal-$Version-win64.zip"
if (Test-Path $zip) { Remove-Item $zip -Force }
Compress-Archive -Path $stage -DestinationPath $zip -CompressionLevel Optimal
Remove-Item $stage -Recurse -Force

# Local copy for the website (git-ignored): lets the site's button work before the first GitHub release.
$siteDl = Join-Path $root 'site\downloads'
New-Item -ItemType Directory -Force $siteDl | Out-Null
Copy-Item $zip (Join-Path $siteDl 'Opal-win64.zip') -Force
@{ version = $Version; size = (Get-Item $zip).Length; date = (Get-Date -Format 'yyyy-MM-dd') } | ConvertTo-Json | Set-Content -Encoding utf8 (Join-Path $siteDl 'latest.json')

"{0}  ({1:N1} MB)" -f $zip, ((Get-Item $zip).Length / 1MB)
