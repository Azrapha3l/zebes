[CmdletBinding()]
param(
    [string]$BuildDir = "build\windows-ucrt64-clang-release",
    [string]$OutputDir = "build\package-dev",
    [string]$MsysBinDir = "C:\msys64\ucrt64\bin",
    # Also writes the release zip (Zebes-v<version>-Windows-x64.zip) beside the staged folder,
    # with Zebes-Launcher.exe and recomplauncher.json at its top, as RecompLauncher installs it.
    [switch]$Zip
)

# Stages a redistributable MPT tools package (launcher, headless builder, recompiler,
# shaderprep, link-kit, and runtime DLLs). NEVER includes Zebes.exe,
# recompiled game DLLs, ROMs, DOLs, RSOs, or extracted assets.

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$build = Join-Path $root $BuildDir
$out = Join-Path $root $OutputDir

$resolvedOut = [IO.Path]::GetFullPath($out)
$resolvedBuild = [IO.Path]::GetFullPath((Join-Path $root 'build'))
if (-not $resolvedOut.StartsWith($resolvedBuild + [IO.Path]::DirectorySeparatorChar,
        [StringComparison]::OrdinalIgnoreCase)) {
    throw "OutputDir must remain inside '$resolvedBuild'."
}

function Require-File([string]$Path, [string]$Label) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "Missing $Label at '$Path'."
    }
}

$launcherExe = Join-Path $build 'tools\mpt_launcher\Zebes-Launcher.exe'
$buildExe    = Join-Path $build 'tools\mpt_build\zebes-build.exe'
$recompExe   = Join-Path $build 'tools\mpt_recomp\zebes-recomp.exe'
$shaderExe   = Join-Path $build 'tools\mpt_shaderprep\zebes-shaderprep.exe'
$buildJson   = Join-Path $build 'zebes-build.json'
$linkKit     = Join-Path $build 'link-kit'

Require-File $launcherExe 'Zebes-Launcher.exe'
Require-File $buildExe    'zebes-build.exe'
Require-File $recompExe   'zebes-recomp.exe'
Require-File $shaderExe   'zebes-shaderprep.exe'
Require-File $buildJson   'zebes-build.json'
Require-File (Join-Path $linkKit 'link.args') 'link-kit\link.args'

if (Test-Path -LiteralPath $out) { Remove-Item -LiteralPath $out -Recurse -Force }
$outTools = Join-Path $out 'tools'
New-Item -ItemType Directory -Force -Path $outTools | Out-Null

Copy-Item -LiteralPath $launcherExe -Destination (Join-Path $out 'Zebes-Launcher.exe') -Force
Copy-Item -LiteralPath $buildExe    -Destination (Join-Path $out 'zebes-build.exe') -Force
Copy-Item -LiteralPath $recompExe   -Destination (Join-Path $out 'zebes-recomp.exe') -Force
Copy-Item -LiteralPath $shaderExe   -Destination (Join-Path $out 'zebes-shaderprep.exe') -Force
Copy-Item -LiteralPath $buildJson   -Destination (Join-Path $outTools 'zebes-build.json') -Force
Copy-Item -LiteralPath $linkKit     -Destination (Join-Path $outTools 'link-kit') -Recurse -Force
Copy-Item -LiteralPath (Join-Path $root 'recomplauncher.json') -Destination (Join-Path $out 'recomplauncher.json') -Force

$runtimeDlls = @('SDL3.dll', 'libzstd.dll', 'libstdc++-6.dll', 'libgcc_s_seh-1.dll', 'libwinpthread-1.dll')
foreach ($dll in $runtimeDlls) {
    $src = Join-Path $MsysBinDir $dll
    if (Test-Path -LiteralPath $src -PathType Leaf) {
        Copy-Item -LiteralPath $src -Destination (Join-Path $out $dll) -Force
    }
}

# Safety invariant check: refuse any proprietary/game artifacts in the staged package.
$forbidden = @('Zebes.exe', '*.dol', '*.rso', '*.rvz', '*.iso', 'mpt_fe.dll', 'mpt_mp1.dll', 'mpt_mp2.dll', 'mpt_mp3.dll')
foreach ($pat in $forbidden) {
    $hits = Get-ChildItem -LiteralPath $out -Filter $pat -Recurse -ErrorAction SilentlyContinue
    if ($hits) {
        throw "Forbidden game artifact staged in package: $($hits[0].FullName)"
    }
}

Write-Host "Staged redistributable MPT package in: $out"

if ($Zip) {
    $cmake = Get-Content -LiteralPath (Join-Path $root 'CMakeLists.txt') -Raw
    if ($cmake -notmatch 'project\(Zebes\s+VERSION\s+([0-9.]+)') {
        throw "Could not read the project version from CMakeLists.txt."
    }
    $zipPath = Join-Path (Split-Path -Parent $out) ("Zebes-v{0}-Windows-x64.zip" -f $Matches[1])
    if (Test-Path -LiteralPath $zipPath) { Remove-Item -LiteralPath $zipPath -Force }
    # Entries are named with '/' (Windows PowerShell's Compress-Archive and .NET Framework's
    # CreateFromDirectory store '\', which other unzip tools take as part of the file name).
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::Open($zipPath, [IO.Compression.ZipArchiveMode]::Create)
    try {
        $base = [IO.Path]::GetFullPath($out).TrimEnd('\') + '\'
        foreach ($file in Get-ChildItem -LiteralPath $out -Recurse -File) {
            $name = $file.FullName.Substring($base.Length).Replace('\', '/')
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, $file.FullName, $name, [IO.Compression.CompressionLevel]::Optimal)
        }
    } finally {
        $archive.Dispose()
    }
    Write-Host "Release zip: $zipPath"
}
