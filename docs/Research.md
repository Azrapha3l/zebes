# Research Report — Reference Projects & Platform Investigation (Milestone 0)

All reference repositories below were cloned into `C:\Projects\MPT\references\` (outside `C:\Projects\MPT\source\`) and inspected directly during Milestone 0.

## 1. Reference Repository Inventory

| Repository | Verified Commit | License | Verdict & Role in MPT |
|---|---|---|---|
| `https://github.com/encounter/aurora.git` | `f77492f` | **MIT** | **Primary GX & Revolution SDK reference (permissive reuse candidate).** Contains clean C++20 implementations of GX FIFO/command processor (`lib/gx/`), TEV/XF/Indirect shader generation (`lib/gx/shader.cpp`), dual-source/alpha-prepass pipeline handling (`lib/gx/pipeline.cpp`), GX texture decoding, and WPAD/KPAD/CARD abstractions. Uses Dawn/WebGPU directly; we adapt its GX state/math concepts directly onto native Vulkan 1.3. |
| `https://github.com/hedge-dev/XenonRecomp.git` | `ddd128b` | **MIT** | **Primary PowerPC static recompilation architecture reference.** Demonstrates big-endian volatile memory access, register-to-local-variable promotion, switch-table TOML configs, and weak/impl function aliasing (`PPC_FUNC` / `PPC_FUNC_IMPL`). Targets 64-bit PPC + VMX128 (Xbox 360), not 32-bit Broadway Paired Singles. |
| `https://github.com/N64Recomp/N64Recomp.git` | `598ce20` | **MIT** | **Recompiler pipeline & TOML patching reference.** Informative for function boundary analysis, patch/hook configuration, and clean generated/runtime separation. |
| `https://github.com/encounter/nod.git` | `ebd80ca` | **MIT / Apache-2.0** | **RVZ/WIA/Wii disc format reference.** Rust crate with C FFI supporting ISO, WIA/RVZ, WBFS, GCZ, TGC. Useful as specification reference and optional future tool benchmark; in M1 we implement a native C++23 RVZ/ISO/DOL/REL parser using `zstd` directly so no Rust toolchain is required to build `source/`. |
| `https://github.com/encounter/decomp-toolkit.git` | `3eb7314` | **MIT / Apache-2.0** | **GameCube/Wii REL/DOL symbol & analysis reference.** Useful for understanding DOL/REL relocations and Metrowerks CodeWarrior binary conventions. |
| `https://github.com/aldelaro5/ghidra-gekko-broadway-lang.git` | `48228fb` | **Apache-2.0 / GPL? (verify)** | **Instruction decoder reference.** Sleigh specification for PowerPC 750CL / Gekko / Broadway Paired Singles (`ps_*`, `psq_l*`, `psq_st*`, GQR SPRs). |
| `C:\Projects\EoW\EoW-Recomp` (TriRod) | Local (unmodified) | **MIT** | **F1 menu, Vulkan pipeline warmup & build workflow reference.** Inspires our two-pane `option_rows` F1 overlay, `LOG_FIRST` logging, Vulkan GPU UUID selection, persistent `VkPipelineCache` + GPL fast-link + portable shader catalog + `ShaderPrep`, and `GameDLL` + runtime EXE split. Switch/NVN/Maxwell/Metal/Objective-C parts excluded. |
| `https://github.com/gminustwo/primerecomp.git` | `c17c8c6` | **MIT** | **Switch-based Prime Remastered recompilation reference.** Lineage from LASRecomp/TriRod; ARM64/NVN (Switch), not Wii PowerPC/GX. |
| `https://github.com/shiiion/dolphin.git` (PrimeHack) | `53f53e0` | **GPL-2.0-or-later** | **Study-only (NO code reuse).** Inspected `Source/Core/Core/PrimeHack/AddressDBInit.cpp`, `HackManager.cpp`, `FpsControls.cpp`, `ContextSensitiveControls.cpp`, `SpringballButton.cpp` to document Trilogy executable structure, dual-stick camera mechanics, and MP3 motion puzzle behaviors. |
| `https://github.com/dolphin-emu/dolphin.git` | `d15875a` | **GPL-2.0-or-later** | **Study-only (NO code reuse).** Inspected `WIABlob.h/.cpp` (RVZ format specification) and `HiresTextures.cpp` / `TextureInfo.cpp` (HD texture hashing & naming specification). |
| `https://github.com/ExpansionPak/DolRecomp.git` | `02e27ac` | **GPL-3.0** | **Study-only (NO code reuse due to GPL-3.0).** Confirms viability of static DOL/REL PPC->C translation. |
| `https://github.com/OpenGP-dev/OpenGP.git` | `95417f5` | **GPL-3.0** | **Study-only (NO code reuse due to GPL-3.0).** Confirms paired-single NaN/GQR handling patterns. |
| `https://github.com/BlackLineInteractive/NWiiRecomp.git` | `595f176` | **Custom Modified MIT (Non-Commercial)** | **Study-only (incompatible license).** Confirms multi-module analyzer/recompiler/runtime split and runtime interpreter fallback for zeroed/dynamic low-memory stubs. |
| `https://github.com/AxioDL/metaforce.git` & `PrimeDecomp/prime` | N/A | N/A | Both repository URLs returned `Repository not found` during M0 clone attempts (public availability/mirrors changed). Not required as hard dependencies since static recompilation operates on the user's binary directly. |

## 2. Key Technical Findings

### 2.1 Wii Trilogy Executable & Module Structure (Verified via PrimeHack `HackManager.cpp` & `AddressDBInit.cpp`)
- *Metroid Prime Trilogy* (`R3ME01` USA) boots into a frontend menu DOL (`rs5fe_p.dol`) and switches into per-game DOLs (`rs5mp1_p.dol`, `rs5mp2_p.dol`, `rs5mp3_p.dol`) via Wii `OSExec`.
- PrimeHack identifies active game & region at runtime by inspecting guest memory instruction signatures at `0x8046d340` (and `0x80576ae8` for MP3 NTSC-U / `0x805795a4` for MP3 PAL).
- *Metroid Prime 3: Corruption* uses dynamic `.rso`/`.rel` modules (`rso_list_base` at `0x805c9a5c` in NTSC-U), meaning our recompiler and runtime **must** support relocatable modules in addition to static DOLs.
- GameCube `Metroid Prime` (`GM8E`) and `Metroid Prime 2` (`G2ME`) addresses/offsets differ substantially from Trilogy Wii (`rs5mp1_p`, `rs5mp2_p`) because Retro Studios ported Prime 1 and 2 onto the Prime 3 / Revolution SDK engine branch (`rs5`). GameCube assumptions must never be applied blindly to Trilogy.

### 2.2 RVZ Disc Format & Encryption Findings (Verified on `Metroid Prime Trilogy (USA).rvz`)
- The supplied ROM `C:\Projects\MPT\rom\Metroid Prime Trilogy (USA).rvz` was parsed directly:
  - Magic: `RVZ\x01` (`0x52565A01`), Version `0x01000000` (1.0), Compat `0x00030000`.
  - Uncompressed ISO size: `8,511,160,320` bytes (`7.927 GiB` dual-layer Wii disc).
  - RVZ file size: `7,877,354,268` bytes (`7.336 GiB`).
  - Game ID: `R3ME01`, Title: `Metroid Prime Trilogy`, Disc 0, Revision 0, Wii Magic `0x5D1C9EA3`.
  - Compression Type: `0` (`None`), Chunk Size: `131,072` bytes (`128 KiB`), Partitions: `2`, Raw Data Entries: `5`, Group Entries: `64,937`.
  - All header SHA-1 digests (`Header1`, `Header2`, `PartitionEntries`) passed verification.
- **RVZ Partition Decryption Reality (Verified in Milestone 2)**: While raw retail Wii `.iso` / `.wbfs` discs encrypt Partition 1 with AES-128-CBC (Title Key encrypted by the Wii Common Key), **RVZ/WIA stores Wii Partition 1 data already decrypted and hash-stripped (`0x7C00` bytes per `0x8000` sector)**. `mpt_inspect` extracted all four Trilogy DOLs and `.rso` modules directly from `Metroid Prime Trilogy (USA).rvz` using Zstd + RVZPack/LFG with **zero embedded or external Nintendo keys**. Raw retail `.iso` support in a future setup wizard will still accept a user-supplied external key file outside the repository.

### 2.3 Static Recompilation Feasibility (Broadway PowerPC 750CL)
- Wii's Broadway CPU is a 32-bit PowerPC 750CL with:
  - 32 GPRs (32-bit), 32 FPRs (64-bit / dual 32-bit **Paired Singles** `ps0`/`ps1`), CR, LR, CTR, XER, FPSCR, and 8 Graphics Quantization Registers (`GQR0–GQR7`) for `psq_l`/`psq_lx`/`psq_st`/`psq_stx`.
  - Big-endian memory layout across MEM1 (24 MiB `0x80000000`) and MEM2 (64 MiB `0x90000000`), plus Locked Cache (`0xE0000000`, often used for DMA/GX vertex streaming).
  - Standard CodeWarrior EABI calling conventions (`r1` stack, `r2`/`r13` Small Data Areas, `r3–r10` args, `f1–f8` FP args, predictable `savegpr`/`restgpr` and `savefpr`/`restfpr` prologues/epilogues).
- **Verdict (Verified in Milestone 2)**: Static recompilation into C++23 chunks is **proven viable and verified on the actual Trilogy executables**. Our clean-room MIT recompiler (`tools/mpt_recomp`) achieved `99.9988%–99.9990%` instruction decode coverage across all four `R3ME01` DOLs (over 5.1 million instruction words; only 14 embedded `.text0` ASCII/table data words remain undecodable in each DOL, zero unknown opcodes in `.text1`). Full C++23 emission of `rs5fe_p.dol` (`21,861` functions across `44` chunks) compiled cleanly with `-Wall -Wextra -Wpedantic`, and real extracted Broadway Paired-Single functions (`0x80006210`, `0x803A4E90`, `0x80390248`) executed natively in `mpt_runtime` with exact IEEE-754 single-precision transform results. Note: Metrowerks Wii DOLs place `.sdata` and `.sdata2` inside a single contiguous `bss` header span, so `DolImage::load_into` clears BSS *before* loading data sections to preserve `.sdata2` constants referenced via `r2`.

### 2.4 GX-to-Vulkan Feasibility
- Aurora (`MIT`) proves that GX's fixed-function-like configurable pipeline (XF vertex transform/lighting/texgen + 16-stage TEV pixel combiner + 3-stage Indirect texturing + Alpha compare + Blending + EFB copies) translates cleanly to modern GPU shaders + state objects.
- Translating directly to **Vulkan 1.3** (rather than Aurora's Dawn/WebGPU stack) eliminates a heavy browser engine dependency, grants direct access to `VK_EXT_graphics_pipeline_library`, RenderDoc markers, `VmaAllocator`, and `VkPipelineCache`, and aligns cleanly with TriRod's proven shader warmup pipeline.

### 2.5 TriRod Reference Analysis (Read-Only Inspection)
- **Adopt / Adapt**:
  - Two-pane `option_rows` F1 menu (`runtime/ui/option_rows.h/.mm`) and thread-safe SDL->render-thread event queue (`runtime/ui/menu.mm`).
  - `LOG_FIRST` one-shot diagnostic deduplication (`runtime/log.c`).
  - Vulkan device UUID enumeration & selection (`runtime/nvn/vulkan/device.c`).
  - `VK_EXT_graphics_pipeline_library` + persistent `VkPipelineCache` + headless `ShaderPrep` + portable shader-key catalog (`runtime/tools/shaderprep.c`, `docs/RELEASE-WORKFLOW.md`).
  - Separate `GameDLL` + runtime `EXE` build/packaging split.
- **Exclude (Switch-Specific)**:
  - `runtime/nvn/*` (NVN API), `runtime/nvn/maxwell/*` (Tegra Maxwell shader binary translator), `runtime/kernel.c` & `runtime/ipc.c` & `runtime/services/*` (Nintendo Switch Horizon OS SVCs/CMIF), `nxpkg`, Objective-C `.mm` / Metal backend, and `android/`.
