# Architecture — Metroid Prime Trilogy Native Recompilation

## 1. High-Level Overview

*Metroid Prime Trilogy* (`R3ME01`) is structured on Wii as a **multi-DOL compilation** rather than a single monolithic binary:
- `rs5fe_p.dol`: Trilogy Frontend Launcher (menu, profile selection, galleries, game launch)
- `rs5mp1_p.dol`: *Metroid Prime* (Wii port)
- `rs5mp2_p.dol`: *Metroid Prime 2: Echoes* (Wii port)
- `rs5mp3_p.dol`: *Metroid Prime 3: Corruption* (plus `.rso`/`.rel` dynamic modules)

To avoid duplicating Wii hardware, GX graphics, audio, input, and UI code four times, this project uses a **Shared Runtime + Loadable Native Game Module** architecture (informed by TriRod's `Trirod.exe` + `Trirod.dll` split):

```
+-------------------------------------------------------------------+
| MetroidPrimeTrilogy.exe (Host Runtime & Launcher Shell)           |
|  - Platform Abstraction (mpt_platform: Win32 / POSIX)             |
|  - Diagnostics & Crash Handler (mpt_diagnostics)                  |
|  - Guest Memory & MMIO Bus (mpt_memory: MEM1, MEM2, LC, HW regs)  |
|  - Wii OS / Revolution SDK HLE (OS, DVD, NAND/FS, IPC, VI, PAD)   |
|  - GX FIFO -> Vulkan 1.3 Renderer (mpt_gx + mpt_vk)               |
|  - DSP / Audio Streaming & Mixing (SDL3 Audio)                    |
|  - SDL3 Controller & Motion Replacement Engine (mpt_input)        |
|  - Metroid Prime Visor F1 Menu (mpt_ui / Dear ImGui)              |
+-------------------------------+-----------------------------------+
                                | Loads one active module at a time
                                v
+-------------------------------------------------------------------+
| Native Recompiled Game Modules (DLL / .so)                        |
|  - mpt_fe.dll   (from rs5fe_p.dol)                                |
|  - mpt_mp1.dll  (from rs5mp1_p.dol)                               |
|  - mpt_mp2.dll  (from rs5mp2_p.dol)                               |
|  - mpt_mp3.dll  (from rs5mp3_p.dol + RSO/REL handling)            |
+-------------------------------------------------------------------+
```

## 2. Repository Module Layout (`src/` & `tools/`)

| Module | CMake Target | Responsibility |
|---|---|---|
| `src/platform/` | `mpt_platform` | OS timing, virtual memory reserve/commit/protect, stack traces, crash handler, atomic file writes, user data/exe paths (`win32/` and `posix/`). |
| `src/diagnostics/` | `mpt_diagnostics` | Categorized structured logging, `LOG_FIRST` deduplication, ring buffer for UI overlay, frame timer stats, guest symbol/address registry. |
| `src/config/` | `mpt_config` | Typed `AppConfig` struct, INI persistence with atomic writes and schema versioning. |
| `src/memory/` | `mpt_memory` | Big-endian primitives (`read_be*`/`write_be*`), Wii MEM1 (24 MiB `0x80000000`), MEM2 (64 MiB `0x90000000`), Locked Cache (16 KiB `0xE0000000`), MMIO hook dispatch (`0xCC000000`). |
| `src/disc/` | `mpt_disc` | Native RVZ/WIA/ISO reader (`zstd`-backed), DOL executable parser, REL header parser, Trilogy version/region identification. |
| `src/input/` | `mpt_input` | SDL3 Gamepad manager, hotplug, controller-type detection, deadzone/curve filtering, rumble, gyro capability tracking, motion replacement bindings. |
| `src/gfx/vulkan/` | `mpt_vk` | Vulkan 1.3 instance/device/swapchain, GPU UUID selection, validation & `VK_EXT_debug_utils` markers, VMA allocator, persistent `VkPipelineCache`, dynamic rendering. |
| `src/gfx/gx/` | `mpt_gx` | (M1: shared GX register/shader-key types; M3+: GX FIFO / WGP command processor, TEV/XF/BP state machine, GLSL->SPIR-V shader generator, EFB/XFB management). |
| `src/ui/` | `mpt_ui` | Metroid Prime Visor F1 menu adapted from TriRod `option_rows`, Dear ImGui Vulkan/SDL3 integration, controller-only navigation & dynamic glyph prompts. |
| `src/app/` | `MetroidPrimeTrilogy` | Main entry point, CLI flags (`--smoke-test`, `--console`, `--verbose`, `--vk-validation`), window/frame loop, module lifecycle. |
| `tools/mpt_inspect/` | `mpt_inspect` | CLI diagnostic tool for validating RVZ/ISO/DOL/REL headers and disc metadata. |
| `tools/mpt_recomp/` | *(Planned M2)* | Static Broadway PowerPC -> C++23 recompiler (paired singles, GQR, jump-table recovery, chunked C++ emitter). |
| `tools/mpt_shaderprep/` | *(Planned M6)* | Headless Vulkan shader/pipeline precompilation tool consuming portable GX shader-key catalogs. |

## 3. Recompilation Execution Model (Milestone 2 Design)

### 3.1 CPU State & Calling Convention
Each recompiled PowerPC function has signature:
```cpp
using GuestFn = void(*)(PpcContext& ctx, uint8_t* mem_base);
```
`PpcContext` stores:
- `gpr[32]` (`uint32_t`), `fpr[32]` (`double` / paired-single `ps0`, `ps1` union/struct)
- `cr` (8x 4-bit condition fields), `xer`, `lr`, `ctr`, `fpscr`, `gqr[8]`, `hid2`
- `pc` (`uint32_t`) for indirect dispatch / mid-function entry fallbacks
- `msr`, `tbu`/`tbl` (timebase)

### 3.2 Big-Endian Guest Memory & Endianness
- Wii Broadway is **big-endian**; x64/ARM64 hosts are **little-endian**.
- Guest memory buffers store raw big-endian bytes so DMA, GX vertex buffers, and file I/O match Wii hardware layouts identically without struct-by-struct swizzling.
- Generated load/store helpers use `std::byteswap` (`read_be16/32/64`, `write_be16/32/64`) and `volatile`/atomic barriers where MMIO or thread synchronization requires ordering.

### 3.3 Indirect Branches, Jump Tables & Dynamic Code
- Direct `bl` calls emit direct C++ calls (with weak-symbol / `HLE` override hooks so Revolution SDK functions like `OSInit`, `GX*`, `DVDReadPrio`, `WPADRead` can be intercepted cleanly at symbol or address level).
- Tail calls (`b` outside function bounds) use `[[clang::musttail]]` where eligible or return-trampoline dispatch.
- Switch/jump tables (`mtctr` + `bctr` or `blr` patterns) are statically recovered into C++ `switch` statements during analysis.
- Function pointers (`bctrl` / `bctr`) resolve through a flat 2-level or direct address-mapped `GuestFn` lookup table (`0x80000000`–`0x817FFFFF` MEM1, `0x90000000`–`0x93FFFFFF` MEM2).
- Dynamically loaded `.rel` / `.rso` code (used notably by MP3 and dynamic overlays) will be handled via ahead-of-time static recompilation of extracted modules where possible, backed by an isolated, documented **Broadway PPC interpreter fallback** only for runtime-generated stubs or unanalyzed dynamic trampolines (such as OS arena-clear helpers or exception trampolines).

### 3.4 Multi-DOL Transitions (`OSExec`)
When `rs5fe_p.dol` launches a game (`rs5mp1_p.dol`, `rs5mp2_p.dol`, `rs5mp3_p.dol`) or a game returns to the Trilogy menu:
1. Guest threads synchronize and unwind cleanly at safe HLE yield points (analogous to TriRod's in-process reboot unwind).
2. The runtime saves/flushes virtual NAND (`/title/...` Trilogy shared save + per-game save), resets MEM1/MEM2/GX state, unloads the active game DLL, loads the target game DLL, initializes Wii low-memory boot globals (`0x80000000–0x80003100`), and enters `__start`.

## 4. Graphics Pipeline (Milestone 3+ Design)

- Guest GX calls (`GXBegin`, `GXLoadPosMtxImm`, `GXSetTevOp`, etc.) write to the Write Gather Pipe (`0xCC008000`) or are HLE-intercepted into a clean command stream.
- A dedicated GX state tracker (`src/gfx/gx/`) maintains XF (transform/lighting/texgen), BP (TEV stages, blend, Z-mode, alpha compare, fog, EFB copy), and CP (vertex descriptors `VAT`/`VCD`) state.
- `ShaderConfig` + `PipelineConfig` structs with unique object representations are hashed with `xxHash64` to look up cached GLSL->SPIR-V shaders and Vulkan 1.3 `VkPipeline` objects (accelerated by `VK_EXT_graphics_pipeline_library` when supported and persisted in `cache/vk_pipelines.bin`).
- EFB copies (`GXCopyTex`, `GXCopyDisp`) stay GPU-resident on Vulkan `VkImage` targets wherever possible, avoiding GPU->CPU readbacks unless a game explicitly reads EFB pixels on CPU (e.g., thermal visor / depth-read heuristics, which will be batched or async-staged if required).

## 5. Portability Strategy

- Windows x64 is the primary verified target in M1–M4.
- Linux / Steam Deck readiness is enforced structurally from Day 1:
  - CMake + Ninja + C++23 with zero MSVC-only extensions
  - SDL3 for windowing, Vulkan surface creation, gamepad, and audio
  - Vulkan 1.3 as sole graphics backend
  - `src/platform/posix/` alongside `src/platform/win32/`
  - Relative/XDG-compatible data paths (`paths`) without hardcoded Windows drive letters in runtime logic
