[CmdletBinding()]
param(
    [string]$Preset = "windows-ucrt64-clang-release",
    [string]$MsysBinDir = "C:\msys64\ucrt64\bin",
    # Raises the version in CMakeLists.txt before building: Major (1.2.3 -> 2.0.0),
    # Minor (1.2.3 -> 1.3.0) or Revision (1.2.3 -> 1.2.4).
    [ValidateSet('Major', 'Minor', 'Revision')]
    [string]$Bump,
    # Package what is already built instead of building first.
    [switch]$NoBuild
)

# Builds the tools and writes the release zip players get (build\Zebes-x64-v<version>-Windows.zip):
# Zebes-Launcher.exe, zebes-build, zebes-recomp, zebes-shaderprep, the link kit, the runtime DLLs,
# recomplauncher.json and the compiler the build runs on the player's PC (tools\toolchain), so
# players need nothing installed but a Vulkan 1.3 driver. Never includes game files.

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path

if ($Bump) {
    if ($NoBuild) {
        throw "-Bump needs a build: the tools carry the version, so -NoBuild would package the old one."
    }
    $cmakePath = Join-Path $root 'CMakeLists.txt'
    $cmake = [IO.File]::ReadAllText($cmakePath)
    $pattern = '(project\(Zebes\s+VERSION\s+)(\d+)\.(\d+)\.(\d+)'
    $m = [regex]::Match($cmake, $pattern)
    if (-not $m.Success) { throw "Could not read the project version from CMakeLists.txt." }
    $major = [int]$m.Groups[2].Value
    $minor = [int]$m.Groups[3].Value
    $revision = [int]$m.Groups[4].Value
    $old = "$major.$minor.$revision"
    switch ($Bump) {
        'Major'    { $major++; $minor = 0; $revision = 0 }
        'Minor'    { $minor++; $revision = 0 }
        'Revision' { $revision++ }
    }
    $new = "$major.$minor.$revision"
    $cmake = $cmake.Substring(0, $m.Index) + $m.Groups[1].Value + $new + $cmake.Substring($m.Index + $m.Length)
    [IO.File]::WriteAllText($cmakePath, $cmake, (New-Object Text.UTF8Encoding($false)))
    Write-Host "Version $old -> $new (CMakeLists.txt)"
}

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
