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

```powershell
# Configure (Debug)
cmake --preset windows-ucrt64-clang-debug

# Build all targets (library modules, MetroidPrimeTrilogy, mpt_inspect, mpt_tests)
cmake --build --preset windows-ucrt64-clang-debug

# Run automated unit tests
ctest --preset windows-ucrt64-clang-debug --output-on-failure
```

Release build:
```powershell
cmake --preset windows-ucrt64-clang-release
cmake --build --preset windows-ucrt64-clang-release
ctest --preset windows-ucrt64-clang-release --output-on-failure
```

## 4. Runtime Diagnostics & CLI Flags

- `--console`: Attach/open diagnostic console on Windows
- `--verbose`: Enable `Trace`/`Debug` log output
- `--vk-validation`: Enable `VK_LAYER_KHRONOS_validation` and debug messenger
- `--smoke-test`: Initialize SDL3 + Vulkan 1.3 + Visor UI, render validation frames, and exit 0 (for automated CI/health checks)

## 5. Future Linux / Steam Deck Notes

On Linux distributions (including SteamOS), install `clang`, `ninja`, `cmake`, `sdl3`, `vulkan-headers`, `vulkan-loader`, `vulkan-memory-allocator`, `shaderc`, and `zstd`, then configure with:
```sh
cmake --preset linux-clang-release
cmake --build --preset linux-clang-release
ctest --preset linux-clang-release --output-on-failure
```
