# Technical Decisions (Architecture Decision Records)

## ADR-001: Clean-Room MIT Static Recompiler (`mpt_recomp`) over Forking GPL Recompilers
- **Status**: Accepted (Milestone 0)
- **Context**: Three existing GC/Wii static recompilers were inspected: `DolRecomp` (GPL-3.0), `OpenGP` (GPL-3.0), and `NWiiRecomp` (Custom Modified MIT with Commercial Restrictions). Meanwhile, `XenonRecomp` and `N64Recomp` are MIT-licensed.
- **Decision**: Build a clean-room MIT-licensed C++23 Broadway PowerPC static recompiler (`tools/mpt_recomp`) in Milestone 2, adopting structural patterns from MIT `XenonRecomp`/`N64Recomp`/`TriRod` without incorporating any GPL or restricted code.
- **Consequences**: Preserves clean MIT licensing across the entire repository, allows tailoring specifically to Broadway 750CL + Paired Singles + Wii DOL/REL/RSO modules, and avoids carrying Xbox 360 VMX128 or N64 MIPS baggage.

## ADR-002: Shared Native Runtime + Loadable Per-DOL Game Modules
- **Status**: Accepted (Milestone 0)
- **Context**: *Metroid Prime Trilogy* consists of 4 distinct DOLs (`rs5fe_p.dol`, `rs5mp1_p.dol`, `rs5mp2_p.dol`, `rs5mp3_p.dol`) plus dynamic `.rso`/`.rel` modules.
- **Decision**: Compile each DOL (and pre-extracted static modules) into a separate native dynamic module (`mpt_fe`, `mpt_mp1`, `mpt_mp2`, `mpt_mp3`) loaded by one shared `MetroidPrimeTrilogy` runtime executable. `OSExec` transitions cleanly swap the active module and reset MEM1/MEM2/GX while preserving shared Trilogy NAND/save state.
- **Consequences**: Zero duplication of Wii OS, GX, Vulkan, audio, input, or UI subsystems across the four binaries; clean separation between generated code and manually maintained runtime code.

## ADR-003: Direct Native Vulkan 1.3 Backend Instead of Aurora/Dawn WebGPU
- **Status**: Accepted (Milestone 0)
- **Context**: `encounter/aurora` (MIT) implements GX over Chromium's Dawn (WebGPU). Project requirements specify Vulkan as the primary graphics API with validation layers, RenderDoc captures, GPU markers, and persistent Vulkan pipeline caching.
- **Decision**: Implement `mpt_gx` + `mpt_vk` directly on Vulkan 1.3 + VMA + `shaderc`, using Aurora's MIT GX state/TEV/XF specifications as a mathematical reference rather than embedding Dawn.
- **Consequences**: Avoids Dawn's build complexity and WebGPU indirection; unlocks direct `VkPipelineCache`, `VK_EXT_graphics_pipeline_library`, dual-source blending control, and RenderDoc debugging.

## ADR-004: CMake + Ninja + C++23 + Portable Presets (MSYS2 UCRT64 Clang Primary on Windows)
- **Status**: Accepted (Milestone 0)
- **Context**: Local machine toolchain provides MSYS2 UCRT64 `clang`/`clang++` 23.1.5, `cmake` 3.31.0, `ninja` 1.13.2, `SDL3`, `zstd`, `shaderc`, and Vulkan SDK `1.4.363.1`.
- **Decision**: Standardize on CMake 3.25+, Ninja, C++23, and `CMakePresets.json` with verified `windows-ucrt64-clang-debug/release` presets plus portable `windows-msvc-*` and `linux-clang-*` presets.
- **Consequences**: Command-line reproducible builds without requiring an IDE, zero Windows-specific build scripts blocking future Linux/Steam Deck support.

## ADR-005: Native C++23 Disc/RVZ Parser (`mpt_disc`) Using `zstd`
- **Status**: Accepted (Milestone 0)
- **Context**: `encounter/nod` is a Rust crate; no Rust/Cargo toolchain is installed in the baseline environment. Meanwhile `zstd` is already installed natively in MSYS2 UCRT64.
- **Decision**: Implement a clean-room C++23 `RvzReader`, `DolImage`, and `RelImage` parser in `src/disc/` using the documented WIA/RVZ v1 layout and `libzstd`.
- **Consequences**: Zero Rust toolchain dependency to build `mpt_inspect` or the main runtime; fast, testable disc/executable validation from Milestone 1 onward.

## ADR-006: TriRod Two-Pane F1 Menu Adapted to Pure C++23 with Metroid Visor Theme
- **Status**: Accepted (Milestone 0)
- **Context**: TriRod's Dear ImGui F1 overlay (`option_rows` + `menu`) works seamlessly with both controllers and mouse/keyboard, though its original implementation used `.mm` files and Zelda/Switch styling.
- **Decision**: Port the two-pane `option_rows` architecture into pure cross-platform C++23 (`src/ui/`) with a Metroid Prime Visor visual theme (dark translucent slate, visor cyan `#38D9F5`, Chozo amber `#F59E2D`, controller-specific footer prompts) and strictly expose only implemented settings.
- **Consequences**: Portable across Windows and Linux/Steam Deck with full controller-only usability from Milestone 1.

## ADR-007: Portable Copyright-Free GX Shader-Key Catalog for Pipeline Warmup
- **Status**: Accepted (Milestone 0)
- **Context**: Wii GX games do not ship GPU SPIR-V shaders; instead, shaders are synthesized dynamically from GX TEV/XF/TexGen register states.
- **Decision**: Represent observed GX shader configurations as compact, portable `GxShaderKey` / `GxPipelineRecipe` descriptors (pure integer/enum register configurations containing zero Nintendo code or assets) that can be collected during gameplay, distributed cleanly, and precompiled locally into SPIR-V and `VkPipelineCache` by an offline `ShaderPrep` step.
- **Consequences**: Eliminates shader compilation stutter while keeping distributed catalogs 100% free of proprietary game data.
