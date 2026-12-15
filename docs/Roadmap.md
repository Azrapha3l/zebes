# Roadmap — Zebes

## Milestone 0 — Research and Architecture *(Complete)*
- [x] Clone and audit reference projects (`aurora`, `XenonRecomp`, `N64Recomp`, `nod`, `decomp-toolkit`, `ghidra-gekko-broadway-lang`, `primehack`, `dolphin`, `DolRecomp`, `OpenGP`, `NWiiRecomp`, `primerecomp`)
- [x] Inspect TriRod (`C:\Projects\EoW\EoW-Recomp`) F1 menu, Vulkan pipeline warmup, and packaging architecture
- [x] Inspect `Metroid Prime Trilogy (USA).rvz` header/partition metadata (`R3ME01`)
- [x] Produce complete Milestone 0 documentation suite and architectural decisions

## Milestone 1 — Foundation *(Complete)*
- [x] Repository layout, `.gitignore`, MIT `LICENSE`, pinned Dear ImGui vendor
- [x] CMake + Ninja + C++23 build system and `CMakePresets.json`
- [x] `mpt_platform` (Win32 + POSIX OS abstraction, crash handler, atomic file writes)
- [x] `mpt_diagnostics` (categorized logging, `LOG_FIRST`, ring buffer, frame timer, symbol registry)
- [x] `mpt_config` (INI settings persistence)
- [x] `mpt_memory` (big-endian helpers, Wii MEM1/MEM2/LC map, MMIO bus)
- [x] `mpt_disc` + `mpt_inspect` (RVZ/WIA, DOL, REL parsers + CLI inspector verified on `R3ME01`)
- [x] `mpt_input` (SDL3 gamepad detection, deadzones, prompt styles, rumble, hotplug)
- [x] `mpt_vk` (Vulkan 1.3 dynamic rendering, VMA, GPU UUID selection, validation/RenderDoc markers, persistent `VkPipelineCache`)
- [x] `mpt_ui` (Metroid Prime Visor F1 two-pane menu, controller-only nav, live status overlay)
- [x] `mpt_tests` CTest suite + `--smoke-test` verified green

## Milestone 2 — Recompilation Proof of Concept *(Complete)*
- [x] Full RVZ Partition 1 reader (`LaggedFibonacci` / RVZPack / Zstd), Wii FST, RSO header parser, and extractor (`mpt_inspect` verified with zero Nintendo keys)
- [x] Extract and analyze `rs5fe_p.dol`, `rs5mp1_p.dol`, `rs5mp2_p.dol`, `rs5mp3_p.dol` (`99.9988%–99.9990%` decode coverage across 5.1M+ words; 0 unknown instructions in `.text1`)
- [x] Build `tools/mpt_recomp` (Broadway PPC750CL decoder, function boundary & jump-table analyzer, paired-single + GQR lifter, chunked C++23 emitter)
- [x] Execute verified recompiled functions (`0x80006210`, `0x803A4E90`, `0x80390248`) from `rs5fe_p.dol` natively in `mpt_runtime` (`POC_ALL_PASSED`, plus 20/20 `mpt_unit_tests`)
- [x] Establish Revolution OS runtime foundation (`WiiOsRuntime` boot globals, MEM1/MEM2 dispatch, `PpcContext` / `PpcFpr`, GQR quantization helpers) — OS syscall/module HLE expansion continues in Milestone 3

## Milestone 3 — Initial Game Boot *(Stage 3S Complete; In Progress)*
- [x] **Stage 3A — Launcher / Preparer / Link-Kit Split**: `Zebes-Launcher` (SDLRenderer3 UI, zero Vulkan), `zebes-build` (`check`/`files`/`code`), `zebes-shaderprep` (headless Vulkan), `mpt_app_runtime` + `link-kit/` + `mpt_gamelib_tables` ABI (CMake never builds the game EXE)
- [x] **Stage 3B — Live Full-Binary Boot Bring-Up & Wii Hardware MMIO**: Full `rs5fe_p.dol` (`19,670` functions, 40 chunks) linked into `mpt_fe.dll` + `Zebes.exe`; `WiiHardwareMmio` (`0xCC00xxxx` / `0xCD00xxxx`), `SdkHleManager`, and `RuntimeDispatcher::run()` verified through `__start` -> `OSInit` -> `__init_cpp` -> game init (`TotalCalls=6201`, 53 MMIO registers, 26/26 unit tests)
- [x] **Stage 3C — Function/Switch Recovery & Hollywood IPC IRQ 27 (`DVDInit`/`SCInit`)**: Recovered `.ctors`/trampoline/`lis+addi` callbacks & `bctr` jump tables (`20,242` functions, 41 chunks), fixed `b .` UB, wired `mtmsr` IRQ 27 dispatch + `/dev/*` + `/shared2/sys/SYSCONF` (`TotalCalls=30001`, `MissingTargets=0`, `IpcRequests=30`, reached `VIGetRetraceCount`, 31/31 unit tests)
- [x] **Stage 3D — VI VBlank IRQ 24 & `GxFifoProcessor` (`0xCC008000`)**: Periodic VI VBlank IRQ 24 delivery (`VI_DI0..3`), `VI_VCOUNT` stability divisor, and `GxFifoProcessor` (`CP`/`XF`/`BP`/primitive parsing); `fe_boot` advanced past `VIGetRetraceCount` (`ViRetraces=54`, `TotalCalls=80001`, `MissingTargets=0`, 33/33 unit tests)
- [x] **Stage 3E — RVZ `/dev/di` + MEM1 FST, `PE_FINISH`/`PE_TOKEN` IRQs & Watchdog**: Wired Partition 1 FST (`0x817F8320`, 23,768 bytes), `/dev/di` Error #001 + `0x71` RVZ reads, USA `setting.txt`, backward-branch/timeout watchdog, `PE_TOKEN`/`PE_FINISH` IRQs 18/19, and Pass 2c/`mtctr r12; bctr` discovery (`20,514` functions, `MissingTargets=0`, cleared `GXInit()`/`GXWaitDrawDone()`/`DiReads=1`/`WgpBytes=3084`/`XfbCopies=1` into `WPADInit`, 38/38 unit tests)
- [x] **Stage 3F — `WpadHle`, `mpt_audio` SDL3 `AI` PCM, `BTE_Init` Bypass & `GxVulkanRenderer` Pipeline**: Added `WpadHle`, `mpt_audio` SDL3 big-endian `AI` DMA audio backend, dynamic `WUDInit`->`BTE_Init` discovery & bypass (`0x804BDF28`), `GxFifoProcessor` vertex/clear-color/`XfbCopyCallback` snapshot decoding, and Vulkan 1.3 `GxVulkanRenderer` (`41/41` unit tests, smoke test `Frames=8, VulkanValidationErrors=0`, `fe_boot` cleared `BTE_Init` -> `WPADInit` to `WPADGetStatus` poll at `LR=0x80374D24`)
- [x] **Stage 3G (checkpoint) — `WUDGetStatus` HLE, AI/DSP Mailbox Model, `OSReport`/`OSPanic` HLE & Guest `OSThread` Coroutines**: `WPAD_STATE_SETUP` via discovered `WUDGetStatus`, AI `SCNT`, DSP IROM/`__DSP_boot_task` -> `DSP_INIT` (AXInit completes), `PPCHalt`/`OSPanic`/`OSReport` HLE, and `GuestThreadSwitcher` mapping `OSSaveContext`/`OSLoadContext` onto host coroutines (`44/44` unit tests, smoke `VulkanValidationErrors=0`, `fe_boot` starts 2 guest threads and submits `Draws=219 Vertices=32684 XfbCopies=113`)
- [x] **Stage 3H (checkpoint) — `.rso` Recompilation, Lazy Runtime Binding & `selfile.sel` Symbols**: the 5 `fe` RSOs are recompiled as position-independent code (`g_rso_bias`, runtime-read relocated immediates / imported branches) into `mpt_fe.dll` and bound by `RsoModuleBinder` when first called (linked-header scan + far-call veneer resolution); `selfile.sel` seeds RSO-only DOL functions and names SDK symbols for HLE (`WPADProbe` -> channel 0 core). `47/47` unit tests, smoke `VulkanValidationErrors=0`, `fe_boot` binds `RSO_rhbm` at `0x9015EFE0` with `MissingTargets=0` and renders `Draws=487 XfbCopies=247` within the 8 s guard
- [x] **Stage 3I — WPAD Read Path, Windowed Presentation & AX Mixing**: WPAD connect delivery, 100 Hz sampling callbacks and signature-discovered `WPADRead` -> `WpadHle` (SDL gamepad in windowed mode); the windowed runtime runs the guest on its own thread and presents `XfbCopies` through `GxVulkanRenderer` (`SmokeGuest: Frames=1200 GuestXfbCopies=202`, `VulkanValidationErrors=0`); paced AI DMA + `AIDINT` and an original AX DSP HLE (command lists, ADPCM/PCM voice mixing, `DSP_SYNC`/`DSP_YIELD` frame handshake) feed `mpt_audio` (`52/52` unit tests, `AxCmdLists=AiDmaBlocks`, `AxUnknown=0`)
- [x] **Stage 3J — Real-Time Pacing, CP FIFO Breakpoints & Launcher Input**: `GuestClock` maps the timebase, VI retraces and AI DMA to the host clock in the windowed runtime (ABI 2: `PpcContext::tb_read_step`); GX command-processor FIFO breakpoints (`GXEnableBreakPt` -> IRQ 17) complete the launcher's frame handshake (~60 fps real time, `XfbCopies` 236 -> 9,238 per 8 s deterministic); pulsed Wii Remote presses advance the launcher (`55/55` unit tests, smoke `VulkanValidationErrors=0`). Audible AX output is still pending: the launcher has not started a voice yet
- [x] **Stage 3K — Launcher Loading, GX Fidelity & Frame Dumps**: an in-memory NAND (`IOS_WRITE`, `/dev/fs` create/delete/rename, `/tmp` ENOENT) lets the launcher cache its `.pak` files, so it streams from disc (`DiReads` 22 -> 1,003) and mixes real AX voices; the GX decoder executes display lists, indexed loads/attributes, XF transforms and texture decoding, and `--dump-frames` renders presented frames on the CPU (strap and Loading screens verified); the recompiler keeps switch jump-table entries internal (`MissingTargets=0`); keyboard/mouse input and `--max-frames` added (`58/58` unit tests, smoke `VulkanValidationErrors=0`)
- [x] **Stage 3L — Disc Next to the Executable, TEV Frame Dumps & Launcher to Game Select**: `zebes-build files` extracts the whole game partition into `<data>/game` and the runtime reads the disc from those files (no `--rvz`); frame dumps evaluate every TEV stage (konst/registers, swap tables, compare modes, alpha test, all texgens); NAND directories, `FS_ENOENT` for missing files and ES GetTitleID/GetTitleDir let the launcher create its save and reach Game Select (`61/61` unit tests, smoke `VulkanValidationErrors=0`)
- [x] **Stage 3M — Wii Remote Pointer & Launcher Hand-Off**: DPD/data-format HLE + mirrored IR dots make the pointer select, Nunchuk reported, display lists recorded through the gather pipe, decrementer alarms, SYSCONF/setting.txt on NAND, IPC replies after the request, Bluetooth-less WPAD/NWC24 shutdown, OSExec captured: the launcher walks Mii select / Main Menu / difficulty and requests `rs5mp1_p.dol` (`63/63` unit tests, smoke `VulkanValidationErrors=0`)
- [x] **Stage 3N — Boot the Selected Game**: all four DOLs + 165 RSOs recompiled (`--target all`), OSExec reboots the executable into the requested game with a hand-off file (save region, `OSExecParams`, packed argv), NAND persisted under `<data>\nand\`, recompiler fixes (branches into another function's body, `lis` halves across loop branches), Nunchuk attach via `WPADSetExtensionCallback`: MP1 plays its opening crawl and space scene, `MissingTargets=0` (`66/66` unit tests)
- [x] **Stage 3O — See and Hear Metroid Prime**: Vulkan renderer with decoded-texture cache, TEV fragment shader, blend/depth state and GPU EFB copies (MP1 at full frame rate, 0 validation errors), GameCube-style AX decodes MP1's audio, `--dump-audio`/`--screenshot`/`--wpad-script`, launcher hands off to MP2 (plays its opening) and MP3 (loads, stalls in early init) (`68/68` unit tests)
- [x] **Stage 3P — Corruption Boots, Into the Game**: MEM1 arena placed above the DOL's stack (MP3's GX FIFO overlapped its stack), MP1 and MP3 reach gameplay with the HUD and MP2 plays its opening from the launcher, GX channel-0 lighting, lines/points, RSO jump tables resolved through relocations and functions split after imported tail calls (+212), `--watch-u32`, texture-triggered `--wpad-script`, periodic GPU screenshots (`71/71` unit tests)
- [x] **Stage 3Q — Playable First Rooms**: GX fog and color channel 1 (Vulkan and CPU reference), scripted Nunchuk stick with MP1 movement verified, IOS descriptor reuse (the KD "leak" was ours), MP1 audio levels measured, MP3 opening text confirmed as an effect (`72/72` unit tests)
- [x] **Stage 3R — MP2 Past the Opening**: locked-cache DMA (SPR 922/923) so the THP decoder's output reaches RAM (MP2's intro movie plays; the "green screen" was empty YUV planes), EFB copy clears limited to the copied rectangle, indirect texturing in the Vulkan renderer, `--dump-batches` partial renders, MP3 cockpit pointer scripting (`73/73` unit tests)
- [x] **Stage 3S — Frame Pacing**: 60 fps in MP1/MP2/MP3 gameplay — GX command processing on its own thread with queued PE interrupts, frame conversion on the render thread, inline guest memory fast path, exact quantize scales, flat MMIO registers, present per guest frame; `--profile` sampling profiler, pacing log, F12 problem reports, right-stick pointer (`76/76` unit tests)
- [ ] **Stage 3T — Playtest Fixes**: graphics issues from hands-on F12 reports, save-slot thumbnails, MP3 cockpit console to the first landing (done so far: EFB copy validity/formats, PE blend state, GX depth range and clipping, scissor, gather-pipe redirect so skinned models such as the gunship render; PrimeHack dual-stick controls for MP1 and MP2 via recompile-time code patches; mipmaps; Dolphin texgen and specular lighting; constant destination alpha; 16:9 widescreen with pillarboxing; live internal resolution 1-8x; HD texture packs (Dolphin format, PNG/DDS) installed by the launcher; controller-matched button prompts; `86/86` unit tests)

## Milestone 4 — First Playable Game (*Metroid Prime*)
- [ ] Boot and play `rs5mp1_p.dol` in-game
- [ ] Complete full TEV/Indirect/XF lighting/Fog/Alpha-compare/EFB-copy accuracy
- [ ] Implement modern dual-stick & classic controller schemes informed by PrimeHack
- [ ] Implement Trilogy save/profile persistence (`nand/title/...`) with atomic writes & backups
- [ ] Verify sustained gameplay progression and Visor/Beam switching

## Milestone 5 — Complete Trilogy Support
- [ ] Support `rs5mp2_p.dol` (*Metroid Prime 2: Echoes*) + dark/light portal & visor effects
- [ ] Support `rs5mp3_p.dol` (*Metroid Prime 3: Corruption*) + `.rso` dynamic modules
- [ ] Complete seamless `OSExec` switching between `rs5fe_p.dol` and all three games
- [ ] Implement and verify 100% of mandatory Wii motion-control replacements across all 3 games + launcher

## Milestone 6 — Enhancements & Polish
- [ ] Dolphin-compatible HD texture pack loader (`tex1_*`, PNG/DDS, TLUT palettes, async cache, pack priority UI, texture dumping)
- [ ] Portable `GxShaderKey` / `GxPipelineRecipe` catalog + `mpt_shaderprep` + `VK_EXT_graphics_pipeline_library` warmup
- [ ] Internal resolution scaling, widescreen/ultrawide HUD/FOV handling, SMAA/FSR, anisotropic filtering
- [ ] THP / Bink-style video & DSP streaming polish + optional enhanced cinematic replacement hook
- [ ] VR mode through OpenXR (PC VR, Quest 3 via Link): stereo replay, helmet HUD, VR control mode with real motion ([VR.md](VR.md))

## Milestone 7 — Release Readiness
- [ ] Full playthrough verification across MP1, MP2, MP3 with standard controller only (zero Wiimote/keyboard required)
- [ ] End-to-end GUI/CLI setup utility for user-provided RVZ/ISO
- [ ] Release packaging scripts and symbol archives
- [ ] Linux & Steam Deck build/runtime verification
