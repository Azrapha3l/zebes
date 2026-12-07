# Project Status — Metroid Prime Trilogy Native Recompilation

> [!NOTE]
> **AI / Developer Handoff Checkpoint**: This file is updated at the completion of every stage. Read this file first before continuing work.

**Last Updated**: 2026-12-07 (Milestone 2 Complete — Stages 2A–2D Verified)
**Active Milestone**: Milestone 2 Complete -> Ready for Milestone 3 (Initial Game Boot)

## 1. Completed Work (Verified)

### Stage 2D — End-to-End Real Binary PoC, Dol BSS Fix & Milestone Verification (Verified)
- **DOL Loading Fix (`src/disc/src/dol_image.cpp`)**: Discovered via real-binary PoC execution that Metrowerks/Wii DOLs pack `.sdata` and `.sdata2` *inside* the contiguous `bss` header span (`0x80572100..0x80625824` in `rs5fe_p.dol`). Fixed `DolImage::load_into` to zero BSS *before* loading text/data sections, with regression test `dol_bss_overlapping_sdata_preservation`.
- **Full DOL Emission & Clean Chunk Compile**: Emitted all `21,861` functions of `rs5fe_p.dol` into `44` C++23 chunks in `C:\Projects\MPT\extracted\recomp_fe\` (`14` fallback words from `.text0` data only); verified `rs5fe_000.cpp` compiles with `clang++ -std=c++23 -Wall -Wextra -Wpedantic -O2 -c` with zero warnings and zero errors.
- **Native Execution of Real Trilogy Functions (`C:\Projects\MPT\extracted\poc_recomp\poc_runner.cpp`)**: Extracted, statically recompiled, compiled, linked, and executed three real functions from `rs5fe_p.dol` (`0x80006210` `__init_registers`, `0x803A4E90` `CTransform4f(CMatrix3f, CVector3f)`, and `0x80390248` `CTransform4f::operator*(CVector3f)`) against `DolImage::load_into` + `RuntimeDispatcher` + `WiiOsRuntime`. Output: `__init_registers -> r1=0x8063B828 r2=0x80628580 r13=0x80622220`, `fn_803A4E90` verified all 12 floats, `fn_80390248` computed `(2.000, -2.000, -3.500)` matching expected `(2.000, -2.000, -3.500)` (`POC_ALL_PASSED`).
- **Opcode Census Verified on All 4 `R3ME01` DOLs** (`mpt_recomp --census --analyze`):
  - `rs5fe_p.dol`: `1,344,409` / `1,344,423` non-zero words (`99.9990%`), `21,861` functions
  - `rs5mp1_p.dol`: `1,154,006` / `1,154,020` non-zero words (`99.9988%`), `17,288` functions
  - `rs5mp2_p.dol`: `1,206,094` / `1,206,108` non-zero words (`99.9988%`), `18,547` functions
  - `rs5mp3_p.dol`: `1,426,038` / `1,426,052` non-zero words (`99.9990%`), `22,996` functions
- **Unit Test Suite (`tests/test_runtime_recomp.cpp` + `tests/test_disc.cpp`)**: Added 7 new tests (`ppc_rotate_and_shift_helpers`, `ppc_cr_helpers`, `ppc_psq_quantize_roundtrips`, `runtime_dispatcher_and_os_hle`, `ppc_decoder_representative_insns`, `recomp_analyze_and_emit_synthetic_dol`, `dol_bss_overlapping_sdata_preservation`).
- **Debug & Release Builds + CTest Verified**: Built all targets in both `windows-ucrt64-clang-debug` and `windows-ucrt64-clang-release` with zero warnings/errors; `ctest --output-on-failure` passed `1/1` (`mpt_unit_tests`: `20 passed, 0 failed`) in both Debug and Release.

### Stage 2C — Broadway PowerPC 750CL Static Recompiler (`tools/mpt_recomp/`)
- Implemented `ppc_decode.hpp/.cpp` covering integer, branch, CR, SPR, FPU, cache/system, and Broadway Paired Singles (`op4` + `psq_l*`/`psq_st*`).
- Implemented `analyzer.hpp/.cpp` (opcode `--census`, function discovery via entry point + `bl` targets + prologue heuristics + `.data` pointer tables, internal branch target analysis, and CodeWarrior fallthrough detection).
- Implemented `emitter.hpp/.cpp` + `main.cpp` emitting chunked C++23 modules with `MPT_WEAK_FUNC` HLE override support.

### Stage 2B — Broadway Runtime Core (`src/runtime/` -> `mpt_runtime`)
- Implemented `PpcContext` & `PpcFpr` (`ppc_context.hpp`) modeling 32 GPRs, 32 dual-lane 64-bit FPRs (`ps0`/`ps1`), CR, XER, LR, CTR, FPSCR, GQR0..7, HID2, MSR, SPRs, and `lwarx`/`stwcx.` reservation.
- Implemented `ppc_helpers.hpp` (CR updates, XER carry/overflow, `rlwinm`/`rlwimi`, `sraw`, `mulhw`/`mulhwu`, `divw`/`divwu`, `cntlzw`, `fsel`/`frsp`/`fctiw`/`fres`/`frsqrte`, and quantized `psq_load`/`psq_store` across `F32/U8/U16/S8/S16` with 6-bit signed GQR scale exponents).
- Implemented `RuntimeDispatcher` (`dispatch.hpp/.cpp`) with O(1) MEM1 slot table + MEM2/RSO map + HLE override precedence and `MPT_LOG_FIRST` missing-target reporting.
- Implemented `WiiOsRuntime` (`os_hle.hpp/.cpp`) with Wii low-memory boot globals (`0x80000000–0x80003140`), `R3ME01` identity, MEM1 bump allocator, and tick conversion.

### Stage 2A — Full RVZ Partition 1 Reader, Wii FST, RSO Parser & Extractor (Verified)
- Implemented `LaggedFibonacci` (`lfg.hpp/.cpp`), full RVZ Partition 1 reader (`read_partition_data` with exception-list stripping, Zstd, RVZPack, LRU group cache), `WiiFst` (`wii_fst.hpp/.cpp`), and `RsoImage` (`rso_image.hpp/.cpp`) in `src/disc/`.
- Extended `tools/mpt_inspect/main.cpp` with `--list-dols`, `--list-rsos`, `--extract`, and `.rso` inspection.
- Added unit tests in `tests/test_disc.cpp` (`lfg_determinism_and_advance`, `wii_fst_synthetic_tree`, `rso_parse_synthetic_header`); `ctest` passed `13/13`.
- Verified **RVZ stores Wii Partition 1 decrypted (zero Wii Common Key needed)** and extracted all 4 DOLs + `RSO_rhbm.rso` from `Metroid Prime Trilogy (USA).rvz` into `C:\Projects\MPT\extracted\R3ME01\` (outside `source/`).
- Recorded exact DOL section tables and RSO inventory (`167` total RSOs across FE/MP1/MP2/MP3) in `docs/GameVersions.md`.

### Stage 1E — Automated Tests, Build & Runtime Verification (Verified)
- **Debug Build (`windows-ucrt64-clang-debug`)**: Built all 45 Ninja targets with Clang 23.1.5 (`-Wall -Wextra -Wpedantic`), zero warnings, zero errors.
- **Release Build (`windows-ucrt64-clang-release`)**: Built all 45 Ninja targets (`RelWithDebInfo`), zero warnings, zero errors.
- **Automated Unit Tests (`ctest` / `mpt_tests.exe`)**: `10 passed, 0 failed` (`input_deadzone_and_prompt_resolution`, `diagnostics_log_first_and_timer`, `sha1_known_vector`, `dol_parse_and_load`, `rel_parse_header`, `disc_header_identification_and_invalid_rvz`, `config_save_and_load_roundtrip`, `config_clamps_invalid_values`, `endian_roundtrip`, `guest_memory_regions_and_mmio`).
- **`mpt_inspect.exe` on `Metroid Prime Trilogy (USA).rvz`**: Exited 0; verified `R3ME01` (`Metroid Prime Trilogy`), `RVZ v0x01000000`, `Header1=OK Header2=OK Partitions=OK`, `2` partitions, `5` raw data entries, `64,937` group entries.
- **`MetroidPrimeTrilogy.exe --smoke-test --vk-validation --console`**: Exited 0 on `NVIDIA GeForce RTX 4060` (`UUID=d686895e12a0b52780f914f91f667dd9`); Vulkan 1.3 dynamic rendering + ImGui Visor F1 menu rendered `Frames=8` with `VulkanValidationErrors=0`; persisted `cache/vk_pipelines.bin` (16,324 bytes) and `mpt.ini` (444 bytes).

### Stage 1D — Input, Vulkan 1.3 Backend, Metroid Prime Visor F1 Menu & App Shell
- Implemented `src/input/` (`mpt_input`), `src/gfx/gx/` (`mpt_gx`), `src/gfx/vulkan/` (`mpt_vk`), `src/ui/` (`mpt_ui` with Metroid Prime Visor cyan/amber theme and TriRod-adapted two-pane `option_rows`), and `src/app/main.cpp`.

### Stage 1C — Disc / RVZ / DOL / REL Inspector (`mpt_disc` + `mpt_inspect`)
- Implemented `src/disc/` (`sha1`, `rvz_reader`, `dol_image`, `rel_image`, `game_identifier`) and `tools/mpt_inspect/main.cpp`.

### Stage 1B — Core Subsystems (`mpt_platform`, `mpt_diagnostics`, `mpt_config`, `mpt_memory`)
- Implemented `src/platform/` (`win32` + `posix`), `src/diagnostics/`, `src/config/`, and `src/memory/`.

### Stage 1A — Repository Scaffolding & Dependencies
- Created `.gitignore`, `CMakeLists.txt`, `CMakePresets.json`, `cmake/CompilerWarnings.cmake`, and vendored **Dear ImGui `v1.91.9`** (`97428e8ac99e339ce05eee531cf55b77b29ea709`, MIT) in `third_party/imgui/`.

### Milestone 0 (Stages 0A–0C) — Research & Architecture
- Cloned and catalogued reference projects in `C:\Projects\MPT\references\` (`aurora`, `XenonRecomp`, `N64Recomp`, `nod`, `decomp-toolkit`, `ghidra-gekko-broadway-lang`, `primerecomp`, `primehack`, `dolphin`, `DolRecomp`, `OpenGP`, `NWiiRecomp`).
- Inspected TriRod (`C:\Projects\EoW\EoW-Recomp`, unmodified) and `Metroid Prime Trilogy (USA).rvz` (`R3ME01`).
- Authored complete 15-file documentation suite and committed Milestone 0 (`1c81f47`).

## 2. Next Milestone Handoff Plan (Milestone 3 — Initial Game Boot)

**Target**: Boot `rs5fe_p.dol` (Metroid Prime Trilogy launcher) through Revolution OS initialization to initial GX/VI frames inside `MetroidPrimeTrilogy.exe` (or a dedicated linked Trilogy runtime harness).

1. **Stage 3A — Static Module Library Build & Runtime Wiring**:
   - Build the generated `rs5fe` C++23 chunks (`C:\Projects\MPT\extracted\recomp_fe\`) as an out-of-tree CMake library / game module linked against `mpt_runtime` and inspect all unresolved calls from `rs5fe_p.dol`'s `__start` -> `main` path.
2. **Stage 3B — Core Revolution OS / SDK HLE**:
   - Identify key OS symbols via pattern/SDK fingerprinting and implement HLE hooks (`MPT_WEAK_FUNC` overrides / `RuntimeDispatcher::register_hle_override`) for: `OSInit`, `OSArena`, `OSAlloc`, `OSThread` / `OSCreateThread` / `OSYieldThread`, `OSMutex`, `OSAlarm`, `OSTime` / `OSGetTime`, `OSInterrupt`, `OSSetErrorHandler`, `DC*`/`IC*`, `OSReport`, and `SCInit` (`SYSCONF`).
3. **Stage 3C — `DVD`, `IOS` IPC (`/dev/fs`, `/dev/es`, `/dev/stm`, `/dev/usb/hid`), and `RSO` Dynamic Loading**:
   - Hook `DVDInit`/`DVDReadPrio` directly to `WiiFst` + `RvzReader` streaming `Metroid Prime Trilogy (USA).rvz`, plus `RsoImage` runtime relocation + symbol resolution (`RSOLink`) for the frontend `.rso` modules.
4. **Stage 3D — GX FIFO (`0xCC008000`) -> Vulkan 1.3 Initial Frame**:
   - Wire CPU Write Gather Pipe FIFO writes (`GX*`) into `mpt_gx` -> `mpt_vk` swapchain presentation alongside the F1 Visor overlay, plus basic `AI`/`DSP` SDL3 audio silence/init and `WPAD`/`PAD` input polling.

## 3. Open Blockers / Notes
- **Generated Game Code Kept External**: All extracted binaries (`C:\Projects\MPT\extracted\R3ME01\`) and generated C++ (`C:\Projects\MPT\extracted\recomp_fe\`, `poc_recomp\`) remain strictly outside `C:\Projects\MPT\source\`.
- **MSVC & Linux CI**: Presets `windows-msvc-*` and `linux-clang-*` are defined in `CMakePresets.json` but untested locally (`cl.exe` and Linux host are not present on this build machine).
