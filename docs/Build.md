# Build Instructions

## 1. Supported Toolchains & Target Platforms

| Platform | Preset | Compiler | Status |
|---|---|---|---|
| Windows x64 (Primary) | `windows-ucrt64-clang-debug` / `windows-ucrt64-clang-release` | MSYS2 UCRT64 Clang (`clang++` >= 18, tested on 23.1.5) + Ninja | Active / Verified target in M1 |
| Windows x64 (MSVC) | `windows-msvc-debug` / `windows-msvc-release` | Visual Studio 2022+ (`cl.exe` / `clang-cl`) + Ninja | Defined in presets (untested locally — `cl.exe` not installed on build host) |
| Linux x64 / Steam Deck | `linux-clang-debug` / `linux-clang-release` | Clang 18+ + Ninja | Defined in presets (future M7 verification) |

## 2. Windows x64 Setup (MSYS2 UCRT64 + Vulkan SDK)

### Prerequisites
1. **Git** (`>= 2.40`)
2. **CMake** (`>= 3.25`, tested with `3.31.0`)
3. **Vulkan SDK** (`>= 1.3`, tested with `1.4.363.1` at `C:\VulkanSDK\1.4.363.1`) — provides `vma/vk_mem_alloc.h`
4. **MSYS2 UCRT64** packages:
   ```sh
   pacman -S --needed \
     mingw-w64-ucrt-x86_64-clang \
     mingw-w64-ucrt-x86_64-lld \
     mingw-w64-ucrt-x86_64-ninja \
     mingw-w64-ucrt-x86_64-cmake \
     mingw-w64-ucrt-x86_64-sdl3 \
     mingw-w64-ucrt-x86_64-vulkan-loader \
     mingw-w64-ucrt-x86_64-vulkan-headers \
     mingw-w64-ucrt-x86_64-vulkan-validation-layers \
     mingw-w64-ucrt-x86_64-shaderc \
     mingw-w64-ucrt-x86_64-zstd
   ```
   Ensure `C:\msys64\ucrt64\bin` is on `PATH`.

## 3. Configure, Build, and Test (Command Line)

CMake builds only runtime libraries, `link-kit/`, and tools (`Zebes-Launcher`, `zebes-build`, `mpt_recomp`, `zebes-shaderprep`, `mpt_inspect`, `mpt_tests`). **CMake never builds the final `Zebes` game executable** — that is linked on the user's machine by `zebes-build` / `Zebes-Launcher` from the user's disc image.

```powershell
# Configure (Debug)
cmake --preset windows-ucrt64-clang-debug

# Build all tools, runtime link-kit, and tests
cmake --build --preset windows-ucrt64-clang-debug

# Run automated unit tests
ctest --preset windows-ucrt64-clang-debug --output-on-failure
```

Release build and staging:
```powershell
cmake --preset windows-ucrt64-clang-release
cmake --build --preset windows-ucrt64-clang-release
ctest --preset windows-ucrt64-clang-release --output-on-failure

# Optional: stage redistributable tools + link-kit (zero game data/binaries)
powershell -ExecutionPolicy Bypass -File setup\pack_tools.ps1
```

## 4. Launcher & Preparer Workflow (`Zebes-Launcher`)

Launch `Zebes-Launcher.exe` (or run headless CLI mode) to select a `Metroid Prime Trilogy` disc image (`.rvz`, `.wia`, or `.iso` / `.wbfs` / `.ciso` with your Wii common key file, see `GameVersions.md` section 4), extract game files, recompile game modules (`mpt_<mod>.dll`), link `Zebes.exe` from `link-kit/`, and prepare Vulkan pipeline caches:

```powershell
Zebes-Launcher.exe --prepare --data <install-dir> --game=<path-to-rvz> --target fe
Zebes-Launcher.exe --prepare --data <install-dir> --game=<path-to-wbfs> --wii-key <keys.bin> --target all
Zebes-Launcher.exe --play --data <install-dir> --game fe
```

Runtime CLI flags supported by the generated `Zebes` executable:

- `--data <dir>`: Override user data / install directory holding `extracted/` and `cache/`
- `--game <fe|mp1|mp2|mp3>`: Select initial module DLL (`mpt_<game>.dll`, default `fe`)
- `--console`: Attach/open diagnostic console on Windows
- `--verbose`: Enable `Trace`/`Debug` log output
- `--vk-validation`: Enable `VK_LAYER_KHRONOS_validation` and debug messenger
- `--smoke-test`: Initialize runtime + SDL3 + Vulkan 1.3 + Visor UI, render validation frames, and exit 0

### Release package (`setup/deploy.ps1`)

```powershell
powershell -ExecutionPolicy Bypass -File setup\deploy.ps1            # build, then package
powershell -ExecutionPolicy Bypass -File setup\deploy.ps1 -NoBuild   # package what is built
powershell -ExecutionPolicy Bypass -File setup\deploy.ps1 -Bump Revision   # 0.1.0 -> 0.1.1, then build and package
```

`-Bump Major|Minor|Revision` raises the version in `CMakeLists.txt` (the only place it is kept) before the
build: `Major` resets minor and revision to 0, `Minor` resets revision. It cannot be combined with `-NoBuild`,
since the tools carry the version. Commit the `CMakeLists.txt` change with the release.

Writes `dist\Zebes-x64-v<version>-Windows.zip` (`dist\` is ignored by git) (the version from `CMakeLists.txt`), the zip players and
RecompLauncher install: `Zebes-Launcher.exe`, `zebes-build`, `zebes-recomp`, `zebes-shaderprep`,
`recomplauncher.json`, `tools\link-kit`, every runtime DLL the tools load (walked from the MSYS2 DLLs;
`vulkan-1.dll` is left to the graphics driver) and `tools\toolchain\ucrt64`: the MSYS2 UCRT64 `clang++` and GNU
`ld` with only the headers, libraries and DLLs a build uses, taken from the MSYS2 packages' file lists, with their
license files (`share\licenses`). `zebes-build` uses that compiler first, so players need no MSYS2 install, and
copies the runtime DLLs beside `Zebes.exe` when the game is built into another folder (RecompLauncher's
`recompdata`). Packaging needs MSYS2 with clang on the developer's PC. No game files are ever packaged.

## 5. Future Linux / Steam Deck Notes

On Linux distributions (including SteamOS), install `clang`, `ninja`, `cmake`, `sdl3`, `vulkan-headers`, `vulkan-loader`, `vulkan-memory-allocator`, `shaderc`, and `zstd`, then configure with:
```sh
cmake --preset linux-clang-release
cmake --build --preset linux-clang-release
ctest --preset linux-clang-release --output-on-failure
```
