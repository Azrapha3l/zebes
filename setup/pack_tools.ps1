[CmdletBinding()]
param(
    [string]$BuildDir = "build\windows-ucrt64-clang-release",
    [string]$OutputDir = "build\package-dev",
    [string]$MsysBinDir = "C:\msys64\ucrt64\bin"
)

# Stages a redistributable MPT tools package (launcher, headless builder, recompiler,
# shaderprep, link-kit, and runtime DLLs). NEVER includes MetroidPrimeTrilogy.exe,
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

$launcherExe = Join-Path $build 'tools\mpt_launcher\MPT-Launcher.exe'
$buildExe    = Join-Path $build 'tools\mpt_build\mpt-build.exe'
$recompExe   = Join-Path $build 'tools\mpt_recomp\mpt_recomp.exe'
$shaderExe   = Join-Path $build 'tools\mpt_shaderprep\mpt-shaderprep.exe'
$buildJson   = Join-Path $build 'mpt-build.json'
$linkKit     = Join-Path $build 'link-kit'

Require-File $launcherExe 'MPT-Launcher.exe'
Require-File $buildExe    'mpt-build.exe'
Require-File $recompExe   'mpt_recomp.exe'
Require-File $shaderExe   'mpt-shaderprep.exe'
Require-File $buildJson   'mpt-build.json'
Require-File (Join-Path $linkKit 'link.args') 'link-kit\link.args'

if (Test-Path -LiteralPath $out) { Remove-Item -LiteralPath $out -Recurse -Force }
$outTools = Join-Path $out 'tools'
New-Item -ItemType Directory -Force -Path $outTools | Out-Null

Copy-Item -LiteralPath $launcherExe -Destination (Join-Path $out 'MPT-Launcher.exe') -Force
Copy-Item -LiteralPath $buildExe    -Destination (Join-Path $out 'mpt-build.exe') -Force
Copy-Item -LiteralPath $recompExe   -Destination (Join-Path $out 'mpt_recomp.exe') -Force
Copy-Item -LiteralPath $shaderExe   -Destination (Join-Path $out 'mpt-shaderprep.exe') -Force
Copy-Item -LiteralPath $buildJson   -Destination (Join-Path $outTools 'mpt-build.json') -Force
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
$forbidden = @('MetroidPrimeTrilogy.exe', '*.dol', '*.rso', '*.rvz', '*.iso', 'mpt_fe.dll', 'mpt_mp1.dll', 'mpt_mp2.dll', 'mpt_mp3.dll')
foreach ($pat in $forbidden) {
    $hits = Get-ChildItem -LiteralPath $out -Filter $pat -Recurse -ErrorAction SilentlyContinue
    if ($hits) {
        throw "Forbidden game artifact staged in package: $($hits[0].FullName)"
    }
}

Write-Host "Staged redistributable MPT package in: $out"
