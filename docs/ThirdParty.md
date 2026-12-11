# Third-Party Dependencies & Reference Inventory

## 1. Build & Runtime Dependencies (Integrated / Linked)

| Component | Version / Pin | License | Purpose | Location / Source |
|---|---|---|---|---|
| **SDL3** | System (`MSYS2 UCRT64` / Vulkan SDK) | **zlib** | Windowing, Vulkan surface, Gamepad/Gyro/Rumble input, Audio | `find_package(SDL3)` |
| **Vulkan Loader & Headers** | `1.4.363.1` (`VULKAN_SDK` / MSYS2) | **Apache-2.0** | Vulkan 1.3 graphics API | `find_package(Vulkan)` |
| **Vulkan Memory Allocator (VMA)** | Vulkan SDK `1.4.363.1` | **MIT** | GPU memory & buffer/image allocation (`vk_mem_alloc.h`) | `${VULKAN_SDK}/Include/vma` |
| **shaderc** | System (`MSYS2 UCRT64`) | **Apache-2.0** | Runtime & ShaderPrep GLSL -> SPIR-V compilation | `shaderc_shared` |
| **zstd** | System (`MSYS2 UCRT64`) | **BSD-3-Clause** | Decompression for RVZ disc chunks & caches | `zstd` |
| **libpng** | System (`MSYS2 UCRT64`, static) | **libpng License (PNG Reference Library License v2)** | Texture pack PNGs and texture dumps | `src/gfx/texpack` |
| **zlib** | System (`MSYS2 UCRT64`, static) | **zlib** | Used by libpng | `src/gfx/texpack` |
| **xxHash** | System (`MSYS2 UCRT64`, header-only) | **BSD-2-Clause** | XXH64 texture hashes matching Dolphin's texture pack names | `src/gfx/texpack` |
| **Venomalia HD texture packs** (not bundled) | 2024-02-23 (MediaFire) | **CC0-1.0** | Optional HD textures the launcher installs from archives the user downloads | `tools/mpt_launcher/texture_packs.cpp` (URLs and sizes only) |
| **stb_truetype** (`imstb_truetype.h` bundled with Dear ImGui) | ImGui `v1.91.9` copy | **MIT / Public Domain** | Rasterizes button prompt labels from the system font | `src/gfx/texpack/src/button_prompts.cpp` |
| **Dear ImGui** | `v1.91.9` (`97428e8ac99e339ce05eee531cf55b77b29ea709`) | **MIT** | F1 Visor configuration menu & diagnostic overlays | `third_party/imgui/` |

## 2. Reference Repositories (External, Read-Only in `C:\Projects\MPT\references\`)

| Repository | Commit SHA | License | Usage Policy |
|---|---|---|---|
| `encounter/aurora` | `f77492f` | MIT | Reuse allowed. GX/TEV/XF/WPAD reference (Stage 3K: CP/XF register, `LOAD_INDX` and projection/viewport layouts checked against it; no code copied) |
| `hedge-dev/XenonRecomp` | `ddd128b` | MIT | Static PPC recompiler design reference |
| `N64Recomp/N64Recomp` | `598ce20` | MIT | Static recompiler pipeline & TOML patching reference |
| `encounter/nod` | `ebd80ca` | MIT / Apache-2.0 | RVZ/WIA/Wii disc specification reference |
| `encounter/decomp-toolkit` | `3eb7314` | MIT / Apache-2.0 | DOL/REL relocation reference |
| `aldelaro5/ghidra-gekko-broadway-lang` | `48228fb` | Apache-2.0 / GPL | Broadway 750CL & Paired-Singles ISA reference |
| `gminustwo/primerecomp` | `c17c8c6` | MIT | Build/runtime layout reference |
| `Azrapha3l/trirod` (`C:\Projects\EoW\EoW-Recomp`) | Local | MIT | F1 menu UX, `LOG_FIRST`, GPU UUID, `VkPipelineCache`, `ShaderPrep` reference |
| `shiiion/dolphin` (PrimeHack) | `53f53e0` | GPL-2.0-or-later | Reuse allowed (GPL-3.0-or-later project); facts used so far: camera/control/motion puzzle addresses, launcher cursor location for IR pointer calibration; Stage 3T: MP1-MP3 first-person controls ported from `Core/PrimeHack/Mods/FpsControls.cpp` (`run_mod_mp1`/`run_mod_mp2`/`run_mod_mp3`, `mp3_handle_lasso`, `init_mod_mp1`/`init_mod_mp2`/`init_mod_mp3` patch sites and words, `add_beam_change_code_mp1`/`_mp2`, `add_grapple_lasso_code_mp3`, `add_grapple_slide_code_mp3`, `add_control_state_hook_mp3`, MP3 motion puzzles / combination locks / DNA scanners from `Mods/ContextSensitiveControls.cpp` (`run_mod`, `init_mod` patch sites), `wiimote_shake_override`, `in_ridley_fight`, pitch/yaw updates, beam/visor switching), `PrimeUtils.cpp`/`.h` (turn rate ratio, beam/visor switch), `Transform.cpp` (`build_rotation`), relative menu cursor behaviour from `PrimeUtils.cpp` (`handle_cursor`) and `AddressDBInit.cpp` (Prime 1, 2 and 3 Trilogy NTSC-U addresses) into `src/runtime/src/prime_controls.cpp` and `tools/mpt_recomp/src/patches.cpp` |
| `dolphin-emu/dolphin` | `d15875a` | GPL-2.0-or-later | Reuse allowed (GPL-3.0-or-later project); facts used so far: RVZ & HD texture naming specs, EFB copy behaviour; Stage 3T: EFB-copy reuse rules from `VideoCommon/TextureCacheBase.cpp` (size/format match, memory hash at copy time, overlap invalidation) reimplemented in `gx_fifo.cpp`; EFB copy format conversion and depth split from `VideoCommon/TextureConverterShaderGen.cpp` adapted in `shaders/blit.frag`; viewport depth mapping and `-w <= z <= 0` clipping (clip distances + depth clamp) from `VideoCommon/VertexShaderGen.cpp`; scissor with offset from `VideoCommon/BPFunctions.cpp`; gather-pipe burst storage and wrap from `Core/HW/GPFifo.cpp`; Wii physical FIFO address mask from `VideoCommon/CommandProcessor.h`; specular lighting from `VideoCommon/LightingShaderGen.cpp` and texture coordinate generation from `VideoCommon/VertexShaderGen.cpp` ported into `gx_fifo.cpp` (`gx_transform_vertex`) and `shaders/gx.vert`; mip level count from `VideoCommon/TextureCacheBase.cpp` and sampler mapping from `VideoCommon/SamplerCommon.h`; WiiConnect24 config defaults (`nwc24msg.cfg` layout, URLs and checksum) from `Core/IOS/Network/KD/NWC24Config.cpp` reimplemented in `wii_mmio.cpp`; WiiConnect24 storage file layouts (mail lists, friend list, download list, VFF header) from `Core/IOS/Network/KD/Mail/WC24Send.h`, `Mail/WC24FriendList.h`, `NWC24DL.h` and `VFF/VFFUtil.h` reimplemented in `wii_mmio.cpp`; HD texture pack naming (XXH64 texture hash, used-palette-range hash, `_m`, wildcards) from `VideoCommon/TextureInfo.cpp` and pack scanning/lookup from `VideoCommon/HiresTextures.cpp`, ported into `src/gfx/texpack`; disc images: WBFS layout (sector table, split `.wbf1` parts) from `DiscIO/WbfsBlob.cpp`, CISO block map from `DiscIO/CISOBlob.cpp`, Wii partition table, ticket title-key decryption and cluster decryption from `DiscIO/VolumeWii.cpp` and `Core/IOS/ES/Formats.h`, reimplemented in `src/disc/src/disc_image.cpp` (AES-128 in `src/disc/src/aes128.cpp` is written from FIPS-197) |
| `ExpansionPak/DolRecomp` | `02e27ac` | GPL-3.0 | Reuse allowed (GPL-3.0-or-later project) |
| `OpenGP-dev/OpenGP` | `95417f5` | GPL-3.0 | Reuse allowed (GPL-3.0-or-later project) |
| `ethannicholas/prime-recomp` | `aee55ab` | MIT | Reuse allowed. Metroid Prime (GameCube) recompilation reference |
| `ethannicholas/gcn-recomp` | `9e93f1b` | MIT | Reuse allowed. GameCube recompiler/GX renderer reference (cross-checked: GX clipping with clip distances) |
| `frozencactus/echoes` | `d385ffc` | CC0-1.0 | Reuse allowed. Metroid Prime 2 decompilation reference (material colour channel handling read to explain black unlit geometry; no code copied) |
| `chrissotraidis/RecompCore` (BlueWake) | `c54b044` | GPL-3.0-compatible (Dolphin-derived, SPDX per file) | Reuse allowed (GPL-3.0-or-later project); Smooth Motion: the in-between-frame approach (redraw the newest frame with each draw's transform blended toward its counterpart in the frame before, matched by vertex stream and occurrence, camera-cut detection) and the bounds of `plausible_matrix` / `plausible_projection` from `GXRuntime/graphics/aurora/lib/gfx/frame_interp.cpp`, adapted in `src/gfx/gx/src/gx_smooth_motion.cpp` |
| `BlackLineInteractive/NWiiRecomp` | `595f176` | Modified MIT (Non-Commercial) | **Study-only** (zero code copied) |
