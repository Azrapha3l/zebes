[CmdletBinding()]
param(
    [string]$Preset = "windows-ucrt64-clang-release",
    [string]$MsysBinDir = "C:\msys64\ucrt64\bin",
    # Package what is already built instead of building first.
    [switch]$NoBuild
)

# Builds the tools and writes the release zip players get (build\Zebes-v<version>-Windows-x64.zip):
# Zebes-Launcher.exe, zebes-build, zebes-recomp, zebes-shaderprep, the link kit, the runtime DLLs,
# recomplauncher.json and the compiler the build runs on the player's PC (tools\toolchain), so
# players need nothing installed but a Vulkan 1.3 driver. Never includes game files.

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

if (-not $NoBuild) {
    $env:PATH = "$MsysBinDir;$env:PATH"
    Push-Location $root
    try {
        & cmake --build --preset $Preset
        if ($LASTEXITCODE -ne 0) { throw "Build failed (cmake --build --preset $Preset)." }
    } finally {
        Pop-Location
    }
}

& (Join-Path $PSScriptRoot 'pack_tools.ps1') -BuildDir ("build\" + $Preset) -MsysBinDir $MsysBinDir -Toolchain -Zip
