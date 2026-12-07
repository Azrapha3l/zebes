# Project Status — Metroid Prime Trilogy Native Recompilation

> [!NOTE]
> **AI / Developer Handoff Checkpoint**: This file is updated at the completion of every stage. Read this file first before continuing work.

**Last Updated**: 2026-12-07 (Milestone 1 Complete & Verified)
**Active Milestone**: Milestone 1 Complete -> Ready for Milestone 2 (Recompilation Proof of Concept)

## 1. Completed Work (Verified)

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

## 2. Next Milestone Handoff: Milestone 2 — Recompilation Proof of Concept

To continue cleanly from this checkpoint:
1. **Partition Extraction & Key Handling (`src/disc/` + `tools/mpt_setup/`)**:
   - Implement Wii partition Ticket/TMD/FST parsing and AES-128-CBC decryption accepting a user-supplied key file (never stored in `source/`) or user-extracted game directory into `C:\Projects\MPT\extracted\`.
   - Extract and inspect `rs5fe_p.dol`, `rs5mp1_p.dol`, `rs5mp2_p.dol`, `rs5mp3_p.dol`, and any `.rel`/`.rso` modules; update `docs/GameVersions.md` with exact section counts, sizes, and entry points.
2. **Broadway Static Recompiler (`tools/mpt_recomp/`)**:
   - Implement PowerPC 750CL decoder (integer, branch, CR, SPR, FPU, Paired Singles `ps_*`, `psq_l*`, `psq_st*`, `GQR0..7`).
   - Implement function boundary & jump-table discovery and chunked C++23 code emitter targeting `mpt_runtime`.
3. **Runtime & OS HLE (`src/runtime/`)**:
   - Define `PpcContext`, indirect dispatch table, `GuestFn` module loader (`mpt_fe`, `mpt_mp1`, `mpt_mp2`, `mpt_mp3`), and core Revolution OS HLE (`OSInit`, `OSAlloc`, `OSThread`, `OSMutex`, `OSTime`, `DVD`, `IOS`).
   - Execute verified recompiled functions and validate register/memory state against unit tests and reference traces.

## 3. Open Blockers / Notes
- **Partition 1 Wii Encryption**: User-supplied key or pre-extracted partition data is needed in M2 to extract `rs5fe_p.dol`, `rs5mp1_p.dol`, `rs5mp2_p.dol`, and `rs5mp3_p.dol` from `Metroid Prime Trilogy (USA).rvz`.
- **MSVC & Linux CI**: Presets `windows-msvc-*` and `linux-clang-*` are defined in `CMakePresets.json` but untested locally (`cl.exe` and Linux host are not present on this build machine).
