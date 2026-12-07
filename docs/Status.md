# Project Status — Metroid Prime Trilogy Native Recompilation

> [!NOTE]
> **AI / Developer Handoff Checkpoint**: This file is updated at the completion of every stage. Read this file first before continuing work.

**Last Updated**: 2026-12-07 (Stage 0C Complete)
**Active Milestone**: Milestone 0 -> Milestone 1 transition

## 1. Completed Work (Verified)

### Stage 0A — Reference Acquisition
Cloned and catalogued reference repositories in `C:\Projects\MPT\references\` (outside `C:\Projects\MPT\source\`):
- `aurora` (`f77492f`, MIT)
- `XenonRecomp` (`ddd128b`, MIT)
- `N64Recomp` (`598ce20`, MIT)
- `nod` (`ebd80ca`, MIT/Apache-2.0)
- `decomp-toolkit` (`3eb7314`, MIT/Apache-2.0)
- `ghidra-gekko-broadway-lang` (`48228fb`)
- `primerecomp` (`c17c8c6`, MIT)
- `primehack` (`53f53e0`, GPL-2.0-or-later — reference only)
- `dolphin` (`d15875a`, GPL-2.0-or-later — reference only)
- `DolRecomp` (`02e27ac`, GPL-3.0 — reference only)
- `OpenGP` (`95417f5`, GPL-3.0 — reference only)
- `NWiiRecomp` (`595f176`, Custom Modified MIT Non-Commercial — reference only)
- Note: `AxioDL/metaforce.git` and `PrimeDecomp/prime.git` returned `Repository not found` during M0 cloning.

### Stage 0B — Technical & ROM Inspection
- Verified local toolchain:
  - `clang` / `clang++` 23.1.5 (`C:\msys64\ucrt64\bin`, target `x86_64-w64-windows-gnu`)
  - `cmake` 3.31.0, `ninja` 1.13.2, `python` 3.14.3, `git`
  - MSYS2 UCRT64 packages: `SDL3`, `VulkanLoader`, `shaderc`, `SPIRV-Tools`, `glslang`, `zstd`, `xxHash`, `OpenSSL`, `libjpeg-turbo`, `WebP`
  - `VULKAN_SDK=C:\VulkanSDK\1.4.363.1` (provides `vma/vk_mem_alloc.h`, `Volk`, `vulkan`)
  - Note: MSVC `cl.exe` is not installed on PATH; primary verified local preset will be `windows-ucrt64-clang-debug`.
- Inspected `C:\Projects\MPT\rom\Metroid Prime Trilogy (USA).rvz` (read-only):
  - Magic `RVZ\x01` (`0x52565A01`), Version `0x01000000`, Compat `0x00030000`
  - H1/H2/Partition SHA-1 hashes all verified `True`
  - Game ID `R3ME01`, Title `'Metroid Prime Trilogy'`, Wii Magic `0x5D1C9EA3`, Revision `0`, Disc `0`
  - ISO size `8,511,160,320` bytes (`7.927 GiB`), RVZ size `7,877,354,268` bytes (`7.336 GiB`)
  - Compression `0` (None), Chunk Size `131072` (`128 KiB`), `2` partitions, `5` raw data entries, `64,937` group entries
- Inspected TriRod (`C:\Projects\EoW\EoW-Recomp`, read-only) for F1 menu (`menu.mm`, `option_rows.h/.mm`), logging (`log.c`), Vulkan GPU UUID selection & `ShaderPrep` (`device.c`, `shaderprep.c`), and Windows platform layer (`windows.c`).

### Stage 0C — Milestone 0 Documentation Suite
Authored `README.md`, `AGENTS.md`, `LICENSE`, and all 14 `docs/*.md` files in `C:\Projects\MPT\source\`.

## 2. In Progress / Next Immediate Stage

**Next Stage**: **Stage 1A — Repository Scaffolding, Dependencies & CMake Build System**
1. Create `.gitignore`.
2. Vendor pinned Dear ImGui (MIT) into `third_party/imgui/` (clean upstream checkout/archive).
3. Create `CMakeLists.txt`, `CMakePresets.json`, and directory skeleton (`src/`, `tools/`, `tests/`, `cmake/`).
4. Update `docs/ThirdParty.md` with exact pinned Dear ImGui version/commit and update `docs/Status.md`.

## 3. Open Blockers / Risks
- **Partition 1 Wii Encryption**: `Metroid Prime Trilogy (USA).rvz` Partition 1 uses standard Wii AES-128-CBC encryption. No Nintendo Wii Common Key will be stored in this repository; Milestone 2 setup tooling will require user-supplied key input or user-decrypted partition data.
- **No `rs5*.dol` Binary Inspection Yet**: Executable section layouts and exact symbol counts of `rs5fe_p.dol`, `rs5mp1_p.dol`, `rs5mp2_p.dol`, `rs5mp3_p.dol` remain to be measured in Milestone 2 after partition extraction.
