[CmdletBinding()]
param(
    [string]$BuildDir = "build\windows-ucrt64-clang-release",
    [string]$OutputDir = "build\package-dev",
    [string]$MsysBinDir = "C:\msys64\ucrt64\bin",
    # Also writes the release zip (Zebes-x64-v<version>-Windows.zip) to dist\ (not in git),
    # with Zebes-Launcher.exe and recomplauncher.json at its top, as RecompLauncher installs it.
    [switch]$Zip,
    # Bundles the compiler the build runs on the player's PC (tools\toolchain), so a release
    # needs no MSYS2 install. Needs MSYS2 with clang on this PC.
    [switch]$Toolchain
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

# Runtime DLLs: every DLL the tools load from MSYS2, and the ones those load (SDL3.dll needs
# libiconv-2.dll), so the release runs on a PC without MSYS2. The game links against the same set:
# zebes-build copies these DLLs beside Zebes.exe when it builds into another folder.
# libopenxr_loader.dll: VR mode (Zebes.exe --vr, docs/VR.md) loads it at run time, not at startup.
$runtimeDlls = @('SDL3.dll', 'libzstd.dll', 'libstdc++-6.dll', 'libgcc_s_seh-1.dll', 'libwinpthread-1.dll',
    'libopenxr_loader.dll')
$objdumpExe = Join-Path $MsysBinDir 'objdump.exe'
$dllQueue = New-Object 'System.Collections.Generic.Queue[string]'
foreach ($n in @('Zebes-Launcher.exe', 'zebes-build.exe', 'zebes-recomp.exe', 'zebes-shaderprep.exe')) {
    $dllQueue.Enqueue((Join-Path $out $n))
}
foreach ($dll in $runtimeDlls) { $dllQueue.Enqueue((Join-Path $MsysBinDir $dll)) }
$dllSeen = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
while ($dllQueue.Count -gt 0) {
    $bin = $dllQueue.Dequeue()
    if (-not (Test-Path -LiteralPath $bin -PathType Leaf)) { continue }
    if ($bin.StartsWith($MsysBinDir, [StringComparison]::OrdinalIgnoreCase)) {
        $name = Split-Path -Leaf $bin
        if (-not $dllSeen.Add($name)) { continue }
        Copy-Item -LiteralPath $bin -Destination (Join-Path $out $name) -Force
    }
    if (-not (Test-Path -LiteralPath $objdumpExe -PathType Leaf)) { continue }
    foreach ($line in (& $objdumpExe -p $bin)) {
        if ($line -match 'DLL Name:\s*(\S+)') {
            $dep = Join-Path $MsysBinDir $Matches[1]
            # vulkan-1.dll is the system's Vulkan loader, installed with the graphics driver: never ship it.
            if ($Matches[1] -ieq 'vulkan-1.dll') { continue }
            if ((Test-Path -LiteralPath $dep -PathType Leaf) -and -not $dllSeen.Contains($Matches[1])) {
                $dllQueue.Enqueue($dep)
            }
        }
    }
}

if ($Toolchain) {
    # The compiler zebes-build runs on the player's PC (tools\toolchain\ucrt64, which zebes-build
    # looks for first): MSYS2 UCRT64 clang++ and GNU ld, with only the headers, libraries and DLLs
    # a build uses, taken from the MSYS2 packages' own file lists, and their license files.
    $msysRoot = Split-Path -Parent (Split-Path -Parent $MsysBinDir)   # C:\msys64
    $ucrt = Join-Path $msysRoot 'ucrt64'
    $pacman = Join-Path $msysRoot 'usr\bin\pacman.exe'
    $objdump = Join-Path $ucrt 'bin\objdump.exe'
    Require-File $pacman 'pacman.exe (MSYS2)'
    Require-File $objdump 'objdump.exe (MSYS2 binutils)'
    $tc = Join-Path $out 'tools\toolchain\ucrt64'

    $files = New-Object 'System.Collections.Generic.HashSet[string]' ([StringComparer]::OrdinalIgnoreCase)
    $packages = New-Object 'System.Collections.Generic.HashSet[string]'
    function Add-PackageFiles([string]$Package, [scriptblock]$Keep) {
        [void]$packages.Add($Package)
        foreach ($p in (& $pacman -Qlq $Package)) {
            if (-not $p.StartsWith('/ucrt64/') -or $p.EndsWith('/')) { continue }
            $rel = $p.Substring(8)
            if (& $Keep $rel) { [void]$files.Add($rel) }
        }
    }
    Add-PackageFiles 'mingw-w64-ucrt-x86_64-headers' { param($r) $r.StartsWith('include/') }
    Add-PackageFiles 'mingw-w64-ucrt-x86_64-crt' { param($r) $r.StartsWith('lib/') }
    Add-PackageFiles 'mingw-w64-ucrt-x86_64-winpthreads' { param($r) $r.StartsWith('include/') -or $r.StartsWith('lib/') }
    Add-PackageFiles 'mingw-w64-ucrt-x86_64-gcc' {
        param($r)
        $r.StartsWith('include/c++/') -or
            ($r.StartsWith('lib/') -and -not $r.EndsWith('.exe') -and $r -notlike 'lib/gcc/*/plugin/*' -and
             $r -notlike 'lib/gcc/*/install-tools/*' -and $r -notlike 'lib/bfd-plugins/*')
    }
    Add-PackageFiles 'mingw-w64-ucrt-x86_64-clang' { param($r) $r -like 'lib/clang/*/include/*' }

    # The two programs and every DLL they load from ucrt64\bin.
    $queue = New-Object 'System.Collections.Generic.Queue[string]'
    foreach ($exe in @('clang++.exe', 'ld.exe')) { $queue.Enqueue($exe) }
    while ($queue.Count -gt 0) {
        $name = $queue.Dequeue()
        $rel = 'bin/' + $name
        if (-not $files.Add($rel)) { continue }
        $owner = (& $pacman -Qoq ('/ucrt64/' + $rel)) 2>$null
        if ($owner) { [void]$packages.Add($owner.Trim()) }
        foreach ($line in (& $objdump -p (Join-Path $ucrt ('bin\' + $name)))) {
            if ($line -match 'DLL Name:\s*(\S+)') {
                $dll = $Matches[1]
                if (Test-Path -LiteralPath (Join-Path $ucrt ('bin\' + $dll)) -PathType Leaf) { $queue.Enqueue($dll) }
            }
        }
    }
    foreach ($pkg in $packages) {
        $short = $pkg -replace '^mingw-w64-ucrt-x86_64-', ''
        $lic = Join-Path $ucrt ('share\licenses\' + $short)
        if (Test-Path -LiteralPath $lic) {
            foreach ($f in Get-ChildItem -LiteralPath $lic -Recurse -File) {
                [void]$files.Add($f.FullName.Substring($ucrt.Length + 1).Replace('\', '/'))
            }
        }
    }

    foreach ($rel in $files) {
        $src = Join-Path $ucrt $rel
        if (-not (Test-Path -LiteralPath $src -PathType Leaf)) { continue }
        $dst = Join-Path $tc $rel
        $dir = Split-Path -Parent $dst
        if (-not (Test-Path -LiteralPath $dir)) { New-Item -ItemType Directory -Force -Path $dir | Out-Null }
        Copy-Item -LiteralPath $src -Destination $dst -Force
    }
    Set-Content -LiteralPath (Join-Path $out 'tools\toolchain\README.txt') -Encoding utf8 -Value @(
        'The compiler Zebes-Launcher uses to build the game from your disc on this PC:',
        'clang++ (LLVM), GNU ld (binutils), the GCC C++ library and the mingw-w64 headers and libraries,',
        'from MSYS2 UCRT64 (https://www.msys2.org). Their licenses are in ucrt64\share\licenses.',
        ('Packages: ' + (($packages | Sort-Object) -join ', ')))
    $mb = [math]::Round(((Get-ChildItem -LiteralPath $tc -Recurse -File | Measure-Object Length -Sum).Sum / 1MB), 1)
    Write-Host ("Toolchain: {0} files, {1} MB, from {2} packages" -f $files.Count, $mb, $packages.Count)
}

# The OpenXR loader's license (Apache-2.0) beside it.
$openxrLicense = Join-Path (Split-Path -Parent $MsysBinDir) 'share\licenses\openxr-sdk\LICENSE'
if (Test-Path -LiteralPath $openxrLicense -PathType Leaf) {
    Copy-Item -LiteralPath $openxrLicense -Destination (Join-Path $out 'LICENSE-openxr-loader.txt') -Force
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
    $dist = Join-Path $root 'dist'
    New-Item -ItemType Directory -Force -Path $dist | Out-Null
    $zipPath = Join-Path $dist ("Zebes-x64-v{0}-Windows.zip" -f $Matches[1])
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
