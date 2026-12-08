# Project Status — Metroid Prime Trilogy Native Recompilation

> [!NOTE]
> **AI / Developer Handoff Checkpoint**: This file is updated at the completion of every stage. Read this file first before continuing work.

**Last Updated**: 2026-12-08 (Stage 3H Checkpoint — `.rso` Ahead-of-Time Recompilation + Lazy Runtime Binding, `selfile.sel` Static Module Symbols, `WPADProbe` HLE; Launcher Frame Loop Runs Past the RSO Calls, `MissingTargets=0`)
**Active Milestone**: Milestone 3 — Initial Game Boot (Stage 3H checkpoint verified; next: `WPADRead`/`KPADRead`, windowed presentation, AX mixing)

## 0. Claude / Developer Handoff Summary (Read First)

- **Repository**: `C:\Projects\MPT\source` (clean MIT-compatible C++23 codebase; do NOT copy GPL code from `references/`, do NOT modify `C:\Projects\EoW\EoW-Recomp` or `C:\Projects\MPT\rom\Metroid Prime Trilogy (USA).rvz`, and NEVER let CMake build `MetroidPrimeTrilogy.exe` — only `mpt-build` / `MPT-Launcher` builds it from `link-kit/`).
- **Toolchain & Shell**: Windows PowerShell 5.1 (never use `&&`/`||`), MSYS2 UCRT64 Clang (`C:\msys64\ucrt64\bin` MUST be prepended to `$env:Path` before running `cmake`, `ctest`, `clang++`, `mpt-build`, or `MetroidPrimeTrilogy.exe`).
- **Build & Verify Commands**:
  - Debug/Release unit tests (`47 passed, 0 failed`):
    - `cmake --build C:\Projects\MPT\source\build\windows-ucrt64-clang-debug` then `ctest --test-dir C:\Projects\MPT\source\build\windows-ucrt64-clang-debug --output-on-failure`
    - `cmake --build C:\Projects\MPT\source\build\windows-ucrt64-clang-release` then `ctest --test-dir C:\Projects\MPT\source\build\windows-ucrt64-clang-release --output-on-failure`
  - Rebuild `fe_boot` (`C:\Projects\MPT\extracted\fe_boot\MetroidPrimeTrilogy.exe` + `extracted\mpt_fe.dll` incl. the 5 recompiled RSOs, ~90 s):
    - `C:\Projects\MPT\source\build\windows-ucrt64-clang-release\tools\mpt_build\mpt-build.exe code --data C:\Projects\MPT\extracted\fe_boot --target fe`
  - Guarded boot test (`100M` calls finish in < 8 s; use `--max-calls 400000000` to run until the 8 s wall clock, ~220M calls):
    - `MetroidPrimeTrilogy.exe --data C:\Projects\MPT\extracted\fe_boot --rvz "C:\Projects\MPT\rom\Metroid Prime Trilogy (USA).rvz" --game fe --boot-test --max-calls 100000000 --timeout-ms 8000 --console`
  - Always guard `--boot-test` with `--timeout-ms 8000` AND a hard process kill (PowerShell `Start-Process` + `WaitForExit(20000)` + `Stop-Process -Force`, or Git Bash `timeout -s KILL 20`). **Observed**: the PowerShell `Start-Process -RedirectStandardOutput/-RedirectStandardError` guard intermittently stalled the game inside `WriteFile` on stderr before guest boot (gdb backtrace in `log_message` -> `fprintf(stderr)`); the Git Bash `timeout -s KILL 20 ... > out 2> err < /dev/null` guard never stalled. Both produce identical reports when they complete.
  - New boot diagnostics: `--halt-on-unmapped` (halts at the first unmapped guest access), plus report lines `FirstUnmapped:` (address, guest call stack, LR, all GPRs), `GuestCallStack:` (shadow call stack at the halt) `GuestThreads:` (`Started`, `Switches`, `DspTasks`), `RsoModules:` (`Available`, `Bound`, `Veneers`, `prefix@link_base`) and `FinalGprs:` (timebase, MSR, all GPRs). `--dump-mem addr:len` (hex) prints guest words as `Mem` lines and `--dump-ram <dir>` writes `mem1.bin`/`mem2.bin` at the end of the run. Guest `OSReport` text is logged as `[OSReport] ...` and `OSPanic` as `[OSPanic] file:line: msg` (and halts).
- **Exact Current Boot State (`rs5fe_p.dol` / `fe_boot`)**:
  - Boots through `WPADInit`, `__AI_SRC_INIT`, `AXInit` (DSP task boot), starts **2 guest threads**, loads `1,489,952` bytes over `22` disc reads, links `RSO_rhbm` (guest RSO linker places it at `0x9015EFE0`; the runtime binds the recompiled module there on first call, bias `0x4F15EFE0`, `240` functions) and resolves its `4` far-call veneers into DOL code. After the RSO's 250 ms timed wait the launcher keeps rendering frames.
  - Report (`--max-calls 100000000`, deterministic): `TotalCalls=100000001 HaltReason='Call budget reached' MissingTargets=0 MmioReads=763743 MmioWrites=566732 WgpBytes=1163399 IpcRequests=211 ViRetraces=108134 DiReads=22 DiBytes=1489952 GxStats: CP=8832 XF=6343 BP=38822 Draws=219 Vertices=32684 XfbCopies=113 Unknown=0 GuestThreads: Started=2 Switches=4 DspTasks=1 RsoModules: Available=5 Bound=1 Veneers=4 mpt_fe_rso_rhbm@0x9015EFE0`.
  - Report (`--max-calls 400000000`, stops at the 8 s wall clock): `TotalCalls=220124680 HaltReason='Wall-clock timeout (8000 ms)' MissingTargets=0 ViRetraces=237655 GxStats: Draws=487 Vertices=71812 XfbCopies=247 Unknown=0`, no guest panic (exact numbers vary slightly with host speed).
  - **Next Immediate Work (Stage 3I)**: the guest still sees no Wii Remote data (only `WPADProbe` is overridden), `--boot-test` is headless (frames are decoded but not presented), and AX command lists are not mixed. See section 2.

## 1. Completed Work (Verified)

### Stage 3H (Checkpoint) — `.rso` Ahead-of-Time Recompilation, Lazy Runtime Binding, `selfile.sel` Symbols & `WPADProbe` HLE
- **RSO format support (`src/disc/`)**: `RsoImage` now parses internal/external relocation tables (`RsoRelocation`: file offset, section/import index, type, addend; `ADDR32`/`ADDR16_LO`/`HI`/`HA`/`REL24`/`REL14`) and the module name. New `mpt/disc/static_module.hpp` resolves the static module's `selfile.sel` exports to DOL addresses (RSO section k = k-th DOL text section; e.g. `ARCGetStartAddrInMem` = `.text 0x80006C40 + 0x51FA90` = `0x805266D0`).
- **Position-independent RSO recompilation (`tools/mpt_recomp/`)**:
  - `analyze_rso` (shared analysis core split out of `analyze_dol`): text sections live at `fake_base + file_offset`; internal `REL24` branches are resolved section-relative at analysis time; entry points are seeded from the prolog/epilog/unresolved offsets, exports, `REL24` targets and `ADDR32`/`ADDR16_LO` relocations into text (vtables, callback pointers).
  - Emitter `RelocatableModuleInfo` mode: every module-internal address (call targets, `LR` values, fall-throughs, watchdog PCs, switch tables via `switch ((ctr & ~3) - bias)`) is emitted as `g_rso_bias + fake_address`; instructions carrying `ADDR16_*` relocations read their linked 16-bit immediate from guest memory at runtime (`rimm`); imported `REL24` branches read the linked branch word at runtime and dispatch to its target. `mpt_recomp <file.rso> --rso <fake_base_hex>` emits `<prefix>_decls.hpp` / chunks / `<prefix>_table.cpp` with a `MptRsoModule` descriptor.
  - `mpt-build code` recompiles every `extracted\rso\<game>\*.rso` into the module DLL (4 MiB fake range each from `0x40000000`, prefix `mpt_<game>_<stem>`) and writes `mpt_<game>_rso_index.cpp` exporting `mpt_gamelib_rso_modules`. `fe`: `rhbm` 240, `ScriptGUIScreenFrontEndUI` 325, `ScriptWorldTeleporter` 56, `ScriptWorldTeleporterAttributes` 17, `Tweaks` 298 functions, `fallback_insns=0`.
- **Static module seeds**: `mpt-build import` now also extracts `selfile.sel` (and re-imports when it is missing); `mpt_recomp --sel` seeds the DOL analysis with its `512` text symbols. This recovered SDK leaf functions only called from RSOs (`ARCGetStartAddrInMem` `0x805266D0`, `ARCGetLength` `0x805266E4`, `ARCClose` `0x805266EC`), whose absence had cascaded into `OSPanic TPL.c:25: invalid version number for texture palette` (DOL now `20,564` functions).
- **Runtime binding (`src/runtime/include/mpt/runtime/rso_modules.hpp`, `src/runtime/src/rso_modules.cpp`)**: `RsoModuleBinder` is installed as the new `RuntimeDispatcher` miss resolver (`set_miss_resolver`). On a call to an unregistered address it either decodes a linker far-call veneer (`stw r12,4(r1); lis/addi r12; mtctr r12; lwz r12,4(r1); bctr`, sets `CTR`, cached) or walks back from the target to a linked RSO header (`+0x08` section count, `+0x10` = header + name offset, name string match), publishes `bias = link_base - fake_base`, registers every function at its linked address (unbinding a previous placement and any overlapping module) and retries the call. The game-module loader reads the optional `mpt_gamelib_rso_modules` export (`MptRsoModule` / `MptRsoModuleList` in `gamelib_abi.hpp`; `kGameLibAbiVersion` unchanged). `RuntimeDispatcher::unregister_function` added.
- **SDK symbols & `WPADProbe` HLE (`src/runtime/src/sdk_hle.cpp`)**: the runtime loads `extracted\rso\<game>\selfile.sel` (`SdkHleManager::set_static_symbols`) and places HLE overrides by real SDK name: `WPADProbe` (`0x804A6718`) reports channel 0 as a connected core Wii Remote (`WPAD_DEV_CORE`, `WPAD_ERR_NONE`) and other channels as `WPAD_ERR_NO_CONTROLLER`.
- **Tooling**: `mpt_inspect --list <fst-prefix>` lists disc files (use `MSYS_NO_PATHCONV=1` from Git Bash so `/` is not rewritten).
- **Investigated, not a bug**: after the RSO is bound the launcher waits in `0x8039AA80` (`OSYieldThread` loop) for a 250 ms `OSGetTime` timeout; at `--max-calls 100000000` the budget ends ~150 ms into that wait, so the larger budget is needed to observe the frame loop beyond it.
- **Not yet done from the Stage 3H plan**: `WPADRead` / `KPADRead` / `WPADSetDataFormat` / `WPADSetSamplingCallback` -> `WpadHle` (not in `selfile.sel`, since no RSO imports them; needs signature discovery once the launcher's read call is observed), presenting launcher frames in a window, and AX command-list mixing.
- **Verification**:
  - Added `recomp_analyze_and_emit_relocatable_rso`, `rso_binder_binds_linked_module_and_resolves_veneers`, `static_module_symbols_and_wpad_probe_hle`.
  - Debug & Release builds clean (0 warnings, 0 errors); `ctest --output-on-failure` 100% on both; `mpt_tests.exe` **`47 passed, 0 failed`** on both; `MetroidPrimeTrilogy.exe` absent from both CMake build dirs (`find build/windows-ucrt64-clang-debug build/windows-ucrt64-clang-release -iname MetroidPrimeTrilogy.exe | wc -l` = `0`; an older packaging copy in `build\package-dev\` from 2026-12-07 is not a CMake output and was left untouched).
  - `fe_boot` rebuilt (`20,564` DOL functions in `42` chunks, `fallback_insns=14`, plus 5 RSOs). `--smoke-test --vk-validation --console`: `Initialized GxVulkanRenderer`, `Shutdown clean. Frames=8, VulkanValidationErrors=0`.
  - Guarded `--boot-test` runs (Git Bash `timeout -s KILL 20` + `--timeout-ms 8000`) at `100M` and `400M` calls: see section 0.

### Stage 3G (Checkpoint) — `WUDGetStatus` HLE, AI/DSP Mailbox Model, `OSReport`/`OSPanic` HLE & Guest `OSThread` Coroutines
- **`WPADGetStatus` unblock (`src/runtime/src/sdk_hle.cpp`)**:
  - `WPADGetStatus` (`0x804A53C0`) is a tail call to `WUDGetStatus` (`0x804EA550`), which returns the signed status byte at `_wcb+0x708` (`0x805E7188`). Added `discover_wud_get_status`: a masked 11-instruction signature search restricted to `WUDInit ± 0x4000`, requiring exactly one match, overriding it to return `WPAD_STATE_SETUP (3)` (`SdkHleManager::kWpadStateSetup`).
- **AI sample counter (`src/runtime/src/wii_mmio.cpp`)**:
  - Hollywood mirrors the AI block at `0xCD006C00`; both aliases now share one register file. `AI_SCNT` advances while `AI_CR.PSTAT` is set (clears `__AI_SRC_INIT`'s spin at `0x8046B560`), `AI_CR.SCRESET` zeroes it and self-clears, `AIINT` is write-1-to-clear, and an `AI_IT` match raises `__OS_INTERRUPT_AI_AI` (8) when enabled.
- **DSP mailbox + task boot model (`src/runtime/src/wii_mmio.cpp`)**:
  - DSP->CPU mailbox (`0xCC005004/6`) is a queue whose valid bit is consumed by the low-half read; `DSP_CSR` resets with `HALT` set and `DSPInit` releasing `HALT` posts the IROM greeting `0x8071FEED`; CPU->DSP mails commit on the low-half write; `__DSP_boot_task`'s `0x80F3D001` + init-vector mail boots the task and replies `DSP_INIT 0xDCD10000` with `DSPINT` (IRQ 7 when `DSPINTMSK` is set); `DSPINT`/`AIDINT` are write-1-to-clear. This lets `AXInit`'s `__AXDSPInitFlag` wait (`0x8046D2A8`) complete. The old "CPU mail write clears the DSP mailbox" hack was removed.
- **Guest `OSReport` / `OSPanic` / `PPCHalt` HLE (`src/runtime/src/sdk_hle.cpp`)**:
  - `PPCHalt` found by its exact 5-word body (`0x80471978`) and overridden to halt the dispatcher. `OSPanic` (`0x8048EB7C`) is the variadic (`bne cr1` in the prologue) xref of `" in \"%s\" on line %d.\n"` that calls `PPCHalt`; `OSReport` (`0x8048EAF0`) is its most-called target. Both log formatted guest text; `OSPanic` halts with the message. (`__OSUnhandledException` `0x8048EF30` shares the string pool but is correctly rejected.)
- **Guest thread switching (`src/runtime/include/mpt/runtime/guest_threads.hpp`, `src/runtime/src/guest_threads.cpp`)**:
  - Root cause of post-AX memory corruption: the emitter treats `rfi` as a no-op, so `OSLoadContext` loaded another thread's registers into the current native call stack (observed `this = 0x8C4` in `fn_803DE898` -> unmapped reads at `0x54A50879` and writes to `0x8E4F51A8`, ending in `OSPanic dvdfs.c:829 DVDReadAsync(): specified area is out of the file`).
  - Added `GuestThreadSwitcher`: every guest `OSThread` runs on its own host thread used as a coroutine (exactly one runs at a time, mutex + per-coroutine condition variable). `OSSaveContext` (`0x8048E524`, signature `stmw r13,0x34(r3); mfspr r0,GQR1; ...`) still runs its recompiled body and binds the context to the running coroutine; `OSLoadContext` (`0x8048E5A4`) parks the running coroutine and resumes the one bound to the target context, or starts a new coroutine from the guest `OSContext` image (`srr0` entry, `lr` = `OSExitThread`, `r1`, `r3`, FPRs/PS1, GQRs, `srr1` MSR). Self-loads are no-ops; a re-created `OSThread` (rewritten `srr0`) starts afresh. `SelectThread` (`0x804953DC`) only runs its epilogue after `OSLoadContext`, so a resumed coroutine simply returns with its own native registers.
  - `RuntimeDispatcher` now keeps the guest shadow call stack per host thread (`thread_local`), and exposes `set_active_ctx` / `in_irq` / `set_in_irq` so IRQ delivery follows the running coroutine. Halts raised on a worker coroutine hand control back to the boot thread, which rethrows `GuestHaltException`.
- **Diagnostics (`src/app/main.cpp`, `src/memory/`)**: `GuestMemory::set_unmapped_access_hook`, `--halt-on-unmapped`, `FirstUnmapped:` (stack + LR + GPRs), `GuestCallStack:` and `GuestThreads:` report lines.
- **Not yet done from the Stage 3G plan**: `WPADRead` / `WPADProbe` / `WPADSetDataFormat` / `WPADSetSamplingCallback` -> `WpadHle` wiring (the boot has not reached a controller read that matters yet; the guest still sees no connected Wii Remote), AX command-list mixing (the DSP task only acknowledges boot), and presenting boot-test GX frames in a window (`--boot-test` is headless).
- **Verification**:
  - Added `wii_mmio_ai_scnt_and_dsp_mailbox_task_boot`, `sdk_hle_wud_get_status_and_os_panic_discovery`, and `guest_thread_switcher_spawns_and_resumes_coroutines`; updated `wii_hardware_mmio_registers_and_wgp` for consume-on-read mailbox semantics.
  - Debug & Release builds clean (0 warnings, 0 errors); `ctest --output-on-failure` 100% on both; `mpt_tests.exe` **`44 passed, 0 failed`** on both; `MetroidPrimeTrilogy.exe` absent from both CMake build dirs (`find ... | wc -l` = `0`).
  - `fe_boot` rebuilt (`20,514` functions, `42` chunks, `fallback_insns=14`). `--smoke-test --vk-validation --console`: `Initialized GxVulkanRenderer`, `Shutdown clean. Frames=8, VulkanValidationErrors=0`.
  - Guarded `--boot-test --max-calls 100000000 --timeout-ms 8000` (Git Bash `timeout -s KILL 20` and PowerShell `Start-Process` guards, identical output): see the report in section 0.

### Stage 3F — `WpadHle`, `mpt_audio` SDL3 `AI` PCM, `BTE_Init` Bypass & `GxVulkanRenderer` Pipeline
- **Controller -> Wii `WPAD` Bridge (`src/runtime/include/mpt/runtime/wpad_hle.hpp`, `src/runtime/src/wpad_hle.cpp`)**:
  - Added `WpadHle` mapping `mpt::input::InputState` (analog sticks, triggers, buttons, D-pad, rumble forwarding) into Wii `WPADStatus` (`0x54`-byte big-endian guest struct, `WPAD_DEV_NUNCHUK` `0x01` / `WPAD_ERR_NONE` `0` / `WPAD_ERR_NO_CONTROLLER` `-1`).
- **SDL3 Audio Backend (`src/audio/CMakeLists.txt`, `src/audio/include/mpt/audio/audio_output.hpp`, `src/audio/src/audio_output.cpp`, `src/runtime/wii_mmio.hpp/.cpp`)**:
  - Implemented `AudioOutput` using `SDL_AudioStream` (`32000 Hz`, stereo `S16LE`), including `convert_be16_to_le16` byte-swapper from big-endian Wii `AI` DMA RAM buffers.
  - Added `AiDmaCallback` triggered on `AI_DMA_CONTROL` (`0xCC005036`) start bit (`0x8000`) in `WiiHardwareMmio` (`0xCC005030`/`0xCC005034`/`0xCC005036`), wired in `src/app/main.cpp`.
- **`WUDInit` / `BTE_Init` Discovery & HLE Override (`src/runtime/src/sdk_hle.cpp`)**:
  - Discovered that `rs5fe_p.dol` constructs `"/dev/usb/oh1/57e/305"` dynamically rather than as a contiguous string literal, while `WUDInit` (`0x804EA1EC`) references `"BTA_Init() is started\n"` (`0x8056FB38`), calls `WUD_DEBUGPrint`, then calls `BTE_Init` (`0x804BDF28`).
  - Added dynamic `WUDInit` + `BTE_Init` signature discovery and installed a `BTE_Init` HLE override returning `0`, bypassing USB Bluetooth HCI initialization cleanly.
- **Core `GX` -> Vulkan 1.3 Render Pipeline (`src/gfx/gx/`, `src/gfx/vulkan/include/mpt/gfx/vulkan/gx_vk_renderer.hpp`, `src/gfx/vulkan/src/gx_vk_renderer.cpp`, `src/app/main.cpp`)**:
  - Extended `GxFifoProcessor` (`gx_fifo.hpp/.cpp`) with `GxVertex`, `GxDrawBatch`, `GxFrameSnapshot`, `XfbCopyCallback`, BP `0x4F`/`0x50` clear color capture, full vertex attribute decoding (`decode_vertex`), and frame snapshot submission on BP `0x52` (`PE_COPY_EXECUTE`).
  - Implemented `GxVulkanRenderer` using Vulkan 1.3 dynamic rendering, push-constant `mat4 mvp`, `glslc`-compiled SPIR-V (`kGxVertSpv`/`kGxFragSpv`), 2 MiB VMA host-visible VBO, triangle/strip/fan/quad topology expansion, and thread-safe snapshot consumption; wired into `src/app/main.cpp` ahead of the F1 Visor UI overlay.
- **Verification**:
  - Added `wpad_hle_gamepad_mapping_and_audio_be16_convert`, `sdk_hle_discovers_wud_and_bte_init`, and `gx_fifo_decodes_vertices_clear_color_and_xfb_snapshot` in `tests/test_runtime_recomp.cpp`.
  - Debug & Release builds clean (0 warnings, 0 errors); `ctest --output-on-failure` passed `100%` on both Debug and Release; `Release\tests\mpt_tests.exe` passed **`41 passed, 0 failed`**; verified `DBG_EXE=False` and `REL_EXE=False` (CMake never builds `MetroidPrimeTrilogy.exe`).
  - `fe_boot` rebuilt (`20,514` functions, `42` chunks, `fallback_insns=14`) via `mpt-build.exe code`.
  - Guarded Vulkan smoke test (`--smoke-test --vk-validation --console`) passed on `NVIDIA GeForce RTX 4060`: `Initialized GxVulkanRenderer (Vulkan 1.3 dynamic pipeline + 2 MiB VMA VBO)`, `Shutdown clean. Frames=8, VulkanValidationErrors=0`.
  - Guarded `--boot-test --max-calls 500000 --timeout-ms 8000` confirmed `SDK override: BTE_Init @ 0x804BDF28 (via WUDInit @ 0x804EA1EC)` and `HLE BTE_Init() -> bypassed USB Bluetooth HCI for SDL3 WpadHle`, reporting `TotalCalls=500001 Halted=YES HaltReason='Call budget reached (500000)' MissingTargets=0 MmioReads=6404 MmioWrites=5991 WgpBytes=3084 IpcRequests=38 ViRetraces=394 DiReads=1 DiBytes=6336 UniqueMmioRegs=80 GxStats: CP=69 XF=48 BP=332 Draws=0 Vertices=0 XfbCopies=1 Unknown=0 FinalRegs: PC=0x800060A4 LR=0x80374D24 LastCalls: 0x804A53C0 0x804EA550 0x804922D0 0x804922F8 ...`.

### Stage 3E — RVZ `/dev/di` + MEM1 FST, `PE_FINISH`/`PE_TOKEN` IRQs, Watchdog & Live `main()`/`GXInit` Boot
- **Analyzer Recovery (`tools/mpt_recomp/`)**:
  - Added `.data` function discovery after `mtctr r12; bctr` (`0x7D8903A6` / `0x4E800420`) tail-call thunks, Pass 2c inter-function tail-call target splitting (`b <fn>` across function boundaries including tail-call boundaries), and a unified fixed-point loop over Passes 2, 2b, and 2c (`analyzer.cpp`).
  - Lifted `rs5fe_p.dol` to `20,514` functions across `42` C++23 chunks (`fallback_insns=14`), achieving **`MissingTargets=0`** across all `.ctors` and boot execution.
- **Spin-Loop & Wall-Clock Watchdog (`src/runtime/`, `tools/mpt_recomp/`, `src/app/`)**:
  - Emitted backward-branch `disp->poll_watchdog(addr)` guards in `emitter.cpp` and added thread-safe `request_halt` / `halt_from_watchdog` / `halt_pc()` plus periodic VI IRQ pumping (`tick_loop_interrupts`) on active `(ctx, mem)` in `RuntimeDispatcher` (`dispatch.hpp/.cpp`) so intra-function idle/scheduler loops (`SelectThread` / `VIWaitForRetrace`) wake cleanly on VI VBlank and never hang.
  - Added `--timeout-ms` watchdog thread and `--rvz <path>` (plus `mpt-install.json` `"source_image"` fallback) in `src/app/main.cpp`.
- **Wii `/dev/di`, MEM1 FST, USA `setting.txt` & GX PE IRQs (`src/runtime/`, `src/gfx/gx/`)**:
  - Wired `RvzReader` Partition 1 FST loading into MEM1 (`0x817F8320`, `23,768` bytes, `disc_off=0x5B3000`, updating `0x80000034`/`0x80003110`/`0x80000038`/`0x8000003C`) and `set_disc_backend` in `src/app/main.cpp`.
  - Implemented `/dev/di` IPC IOCTLs (`0x12`, `0x70`, `0x71`/`0xA8`, `0x8D` returning `DI_RETURN_ERROR=2` + `0x00052100` above `0x50000`, `0xA4` returning `2` + `0x00052000`, `0xE0` sticky request error, `0x88`, `0x95`) and encrypted 256-byte USA `/title/00000001/00000002/data/setting.txt` (`0x73B5DBFAu`) in `WiiHardwareMmio`.
  - Added `PE_TOKEN` (BP `0x47`/`0x48` -> `__OSInterrupt` `18`) & `PE_FINISH` (BP `0x45` -> `__OSInterrupt` `19`) callbacks in `GxFifoProcessor` (`gx_fifo.hpp/.cpp`) and `PE_SR` (`0xCC00100A`) W1C register handling in `WiiHardwareMmio`.
- **Verification**:
  - Live `fe_boot\MetroidPrimeTrilogy.exe --data C:\Projects\MPT\extracted\fe_boot --rvz "C:\Projects\MPT\rom\Metroid Prime Trilogy (USA).rvz" --game fe --boot-test --max-calls 500000 --timeout-ms 8000 --console` cleared Error #001 checks (`0x8D`/`0xE0`/`0xA4`), `/dev/es`, `.ctors`, `main()`, `GXInit()`, `GXWaitDrawDone()`, `/dev/fs ioctl=0x4`, and `/dev/di ioctl=0x71` (**real RVZ Partition 1 read: `DiReads=1 DiBytes=6336`**, `WgpBytes=3084`, `GxStats: CP=69 XF=48 BP=332 Draws=0 Vertices=0 XfbCopies=1 Unknown=0`, `MissingTargets=0`), entering `WPADInit()` (`/dev/usb/oh1/57e/305`) until watchdog stop at `0x804BDFE8` (`TotalCalls=452732`).
  - Debug & Release builds clean (0 warnings, 0 errors); `DBG_EXE=False`, `REL_EXE=False`; `ctest --output-on-failure` and `mpt_tests.exe` passed `38 passed, 0 failed` (`wii_mmio_di_ioctls_and_setting_txt`, `recomp_discovers_tail_call_leaf_after_blr`, `recomp_discovers_ctor_after_mtctr_r12_bctr_and_watchdog`, `runtime_dispatcher_watchdog_pumps_vi_irq_in_spin_loop`, `gx_fifo_pe_finish_and_token_irqs`).

### Stage 3D — VI VBlank IRQ 24, `GxFifoProcessor` & Post-Retrace Boot Bring-Up
- **Periodic VI VBlank IRQ 24 & `VI_VCOUNT` Stability (`src/runtime/`, `src/app/`)**:
  - Extended `RuntimeDispatcher` (`dispatch.hpp/.cpp`) with periodic VI VBlank tick support (`set_vi_tick_callback`, `set_vi_tick_interval` default `1024`) inside `call(...)` when `MSR.EE` (`0x8000`) is enabled.
  - Added `WiiHardwareMmio::trigger_vi_retrace_irq()` (`wii_mmio.hpp/.cpp`) checking `VI_DI0..3` (`0xCC002030/34/38/3C`) enable bit `0x10000000u` (`0x1000` in big-endian u16), setting active bit `0x80000000u`, incrementing `vi_retraces`, and queuing IRQ 24 via `0x80003040 + 24*4`.
  - Added a 16-read stability divisor on `VI_VCOUNT` (`0xCC00202C`) so back-to-back reads inside `__VIGetCurrentPosition` match without spinning.
- **GX FIFO Command Processor (`src/gfx/gx/include/mpt/gx/gx_fifo.hpp`, `src/gfx/gx/src/gx_fifo.cpp`)**:
  - Implemented `GxFifoProcessor` buffering 1/2/4-byte Write Gather Pipe writes (`0xCC008000`) and decoding `NOP`, `LOAD_CP_REG`, `LOAD_XF_REG`, `LOAD_INDX_A/B/C/D`, `CALL_DL`, `INVAL_VTX_CACHE`, `LOAD_BP_REG` (tracking `0x52` `PE_COPY_EXECUTE`), and primitives (`0x80..0xBF`) with dynamic VCD/VAT vertex stride calculation.
  - Wired `GxFifoProcessor` to `mmio.set_wgp_callback` and `ViRetraces` + `GxStats` reporting in `src/app/main.cpp`.
- **Verification**:
  - Live run `MetroidPrimeTrilogy.exe --data C:\Projects\MPT\extracted\fe_boot --game fe --boot-test --max-calls 80000 --console` exited cleanly (`TotalCalls=80001 Halted=YES HaltReason='Call budget reached (80000)' MissingTargets=0 MmioReads=4318 MmioWrites=4030 WgpBytes=0 IpcRequests=32 ViRetraces=54 UniqueMmioRegs=62`, `FinalRegs: PC=0x800060A4 LR=0x80490E9C`), advancing past `VIGetRetraceCount()` through `VIConfigure` and `/dev/stm/immediate` `0x5001` + `/dev/net/kd/request` `0x28` into `OSGetTime` / `EXIGetID` calibration with **zero missing targets**.
  - Observation run `--max-calls 3000000` cleared the 1-second `OSGetTime` loop at `0x80490EE0` and reached `0x8048D4A0` (`OSShutdownSystem` / `/dev/stm/immediate` `0x3002`), pinpointing real `/dev/di` disc inquiry/ID/partition responses (`0x12`, `0x8D`, `0x8B`, `0x71`), `/title/00000001/00000002/data/setting.txt`, and `EXI` RTC as the next Stage 3E step before `GXInit` -> Vulkan frame submission.
  - Debug & Release full builds clean (0 warnings, 0 errors); `MetroidPrimeTrilogy.exe` verified absent from both CMake build dirs; `ctest --output-on-failure` and `mpt_tests.exe` passed `33 passed, 0 failed` in both Debug and Release (`wii_mmio_vi_di_retrace_irq24`, `gx_fifo_decodes_cp_xf_bp_and_draw_commands`).

### Stage 3C — Function/Switch Recovery, Hollywood IPC IRQ 27 & `DVDInit`/`SCInit` Boot Bring-Up
- **Analyzer & Emitter Recovery (`tools/mpt_recomp/`)**:
  - Recovered `.ctors`/vtable tail-call function entries (`b <known_fn>`), intra-function `bctr` jump tables (`switch (ctx.ctr & ~3u)` in `emitter.cpp`), standalone `blr; b <known_fn>` callback trampolines, and `lis + addi/ori` leaf callback pointers (`analyzer.cpp`). `rs5fe_p.dol` now lifts cleanly to `20,242` functions across `41` chunks (`fallback_insns=14`).
  - Replaced C++23-UB unconditional self-loops (`b .`) with `if (disp) disp->halt_now(...); return;` so `clang++ -O1` never elides panic loops.
  - Added `mtmsr` (`MSR.EE`) `check_interrupts()` hook dispatch (`emitter.cpp`, `dispatch.hpp/.cpp`).
- **Wii Low-Memory Globals, Hollywood IPC & IRQ 27 Dispatch (`src/runtime/`, `src/app/`)**:
  - Populated complete Wii low-memory IPC DDR heap & OS/IOS identity globals (`0x800000CC`, `0x80003130=0x933E0000` `IPCBufferLo`, `0x80003134=0x93400000` `IPCBufferHi`, `0x80003138`, `0x80003140=0x0038161E`, `0x80003144`, `0x80003180..84`) in `WiiOsRuntime::init_boot_memory`.
  - Implemented Hollywood `IPC_PPCCTRL` (`0xCD000004`) W1C/X1/Y1/Y2 state machine, `IPC_ARMMSG` (`0xCD000008`), virtual IOS device FD table (`/dev/stm/immediate`, `/dev/stm/eventhook` event-ack only on `0x1000`, `/dev/fs`, `/dev/es`, `/dev/di`, `/dev/net/kd/*`), synthesized 16 KiB `"SCv0"` `/shared2/sys/SYSCONF` image with `IOS_OPEN`/`CLOSE`/`READ`/`WRITE`/`SEEK`/`IOCTL`/`IOCTLV`, and `WiiHardwareMmio::dispatch_pending_irqs()` IRQ 27 delivery via `0x80003040 + irq * 4`.
- **Verification**:
  - Live run `MetroidPrimeTrilogy.exe --data C:\Projects\MPT\extracted\fe_boot --game fe --boot-test --max-calls 30000 --console` exited cleanly (`TotalCalls=30001 Halted=YES HaltReason='Call budget reached (30000)' MissingTargets=0 MmioReads=3459 MmioWrites=3398 WgpBytes=0 IpcRequests=30 UniqueMmioRegs=60`, `FinalRegs: PC=0x800060A4 LR=0x80490E68 R1=0x8063B790`, `LastCalls: 0x804A0BE8 ...`) — clearing `STM_Init`, `NANDInit`, `ES_Init`, `SCInit`, `KD`/`NWC24`, and `DVDInit`, reaching `VIGetRetraceCount()` (`0x804A0BE8`) with **zero missing targets**.
  - Debug & Release builds clean (0 warnings, 0 errors); `MetroidPrimeTrilogy.exe` verified absent from both CMake build dirs; `ctest --output-on-failure` and `mpt_tests.exe` passed `31 passed, 0 failed` in both Debug and Release.

### Stage 3B — Live `rs5fe_p.dol` Full-Binary Boot Bring-Up & Wii Hardware MMIO
- **Full-Binary Static Recompilation Fixes (`tools/mpt_recomp/`, `tools/mpt_build/`)**:
  - Fixed Pass 2 `.data` pointer function heuristic (`is_function_return_or_pad` in `analyzer.cpp`) so switch jump tables following `bctr` do not split functions (`rs5fe_p.dol`: `21,861` -> `19,670` clean functions across `40` C++23 chunks, `14` fallback words).
  - Updated `emitter.cpp` (`call_or_dispatch`) to route all calls through `disp->call(...)` when `disp != nullptr` (enabling runtime call budgets, tracing, and HLE interception), and wired `PpcOp::Mftb` to `ppc_read_tbl`/`ppc_read_tbu` (`ppc_helpers.hpp`).
  - Updated `mpt-build code` (`tools/mpt_build/main.cpp`) to compile generated chunks with `-O1 -Wall -Wextra -Wno-unused-label -fno-strict-aliasing`, clean stale `.cpp`/`.hpp` files before re-emission, and stage `MetroidPrimeTrilogy.exe` inside `<gamebuild>/.stage/` so `--out-implib` embeds `MetroidPrimeTrilogy.exe`.
- **Execution Engine & MMIO Hardware Layer (`src/runtime/`, `src/memory/`)**:
  - Extended `RuntimeDispatcher` (`dispatch.hpp/.cpp`) with O(1) MEM1 fast-path resolution, `GuestHaltException` clean unwind via `run()`, `halt_now()`, `request_halt()`, `reset_run_state()`, `set_call_budget()`, `set_trace_enabled()`, and a 32-entry `recent_trace()` ring buffer.
  - Added 64-bit MMIO forwarding in `GuestMemory::write_u64` (split into hi/lo big-endian 32-bit writes for WGP `0xCC008000`).
  - Implemented `WiiHardwareMmio` (`wii_mmio.hpp/.cpp`) covering `0xCC000000..0xCC00FFFF` (Flipper) and `0xCD000000..0xCD8FFFFF` (Hollywood IPC/EXI/SI/AI/DI): `VI_VCOUNT` advancing (`0xCC00202C`), `PI_CHIPID` (`0x246500B1`), Flipper + Hollywood EXI `TSTART` auto-clear (`0xCC00680C/20/34` & `0xCD00680C/20/34`), DSP mailbox boot state machine (`0xCC005020` -> `0xCC005004 = 0x8071FEEDu`), `IPC_PPCCTRL` (`0xCD000004`), `HW_VERSION` (`0xCD800064 = 0x21`), and WGP (`0xCC008000..0F`) callback/byte tracking.
  - Implemented `SdkHleManager` (`sdk_hle.hpp/.cpp`) scanning MEM1 for `<< RVL_SDK - ...` signatures + `lis+addi/ori` xrefs (found 15 SDK module strings and 6 init candidates in `rs5fe_p.dol`: `NANDInit @ 0x804B9BE0`, `WPADInit @ 0x804A4720`, `VIInit @ 0x8049FFB0`, `OSInit @ 0x8048C11C`, `GXInit @ 0x8047D9D0`, `DSPInit @ 0x80471BE0`), virtual IOS FD table, and `format_guest_printf`.
  - Added `--boot-test`, `--max-calls <N>`, and `--trace-calls` to `src/app/main.cpp`.
- **Verification**:
  - `mpt-build.exe code --data C:\Projects\MPT\extracted\fe_boot --target fe` emitted `19,670` functions across `40` chunks and compiled/linked `MetroidPrimeTrilogy.exe` + `extracted/mpt_fe.dll` with zero errors.
  - Live run `MetroidPrimeTrilogy.exe --data C:\Projects\MPT\extracted\fe_boot --game fe --boot-test --max-calls 6200` exited cleanly (`TotalCalls=6201 Halted=YES HaltReason='Call budget reached (6200)' MissingTargets=61 MmioReads=55 MmioWrites=96 WgpBytes=0 UniqueMmioRegs=53`, `FinalRegs: PC=0x800060A4 LR=0x80492730 R1=0x8063B1A0 R2=0x80628580 R13=0x80622220`) — completing `__start`, `__init_hardware`, `__init_data`, `OSInit()`, `__init_cpp` constructors, and entering game initialization (`0x8047EDFC`/`0x80480394`/`0x804926E0`).
  - Debug & Release full builds clean (0 warnings, 0 errors); `ctest --output-on-failure` and `mpt_tests.exe` passed `26 passed, 0 failed` in both Debug and Release; confirmed `MetroidPrimeTrilogy.exe` does **not** exist in either CMake build directory.

### Stage 3A — Launcher / Preparer / Link-Kit Split (CMake Never Builds Game EXE)
- **Strict Build Separation (`src/app/`, `cmake/StageLinkKit.cmake`, `AGENTS.md`)**:
  - Converted `src/app/` from a direct executable into static archive `mpt_app_runtime` + self-contained `link-kit/` (`lib/*.a`, `gamelib-src/include/mpt/`, `link.args`, `mpt-build.json` with deterministic 16-hex `MPT_GAMELIB_ID` / `MPT_GAMEBUILD_ID`). Verified `MetroidPrimeTrilogy.exe` does **not** exist in either `windows-ucrt64-clang-debug` or `windows-ucrt64-clang-release`.
- **Dynamic GameLib ABI & Platform Process/DLL Layer**:
  - Defined `MptGameLibTables` (`gamelib_abi.hpp`) and updated `mpt_recomp` to emit `mpt_gamelib_tables()` exports in `<prefix>_table.cpp` alongside `--gamelib-id`.
  - Added `LoadedGameModule` (`src/app/gamelib_loader.hpp/.cpp`) and cross-platform `run_process`, `launch_detached_process`, and `open_dynamic_library`/`get_library_symbol`/`close_dynamic_library` in `src/platform/`.
- **Headless Game Builder & Tool Protocol (`tools/mpt_build/`, `tools/common/tool_protocol.hpp`)**:
  - Implemented `mpt-build` (`check`, `files`, `code`) emitting TriRod-compatible `@@` progress protocol lines. `mpt-build code` translates DOLs via `mpt_recomp`, links `<data>/MetroidPrimeTrilogy.exe` from `link-kit/` inside a staged filename directory (so `--out-implib` records `MetroidPrimeTrilogy.exe` rather than `.tmp`), compiles generated `.cpp` chunks in parallel, links `<data>/extracted/mpt_<mod>.dll`, and writes `mpt-install.json` + `.id` stamps.
- **Headless Vulkan & ShaderPrep (`src/gfx/vulkan/`, `tools/mpt_shaderprep/`)**:
  - Extended `VkContext` with `init_headless(...)` and `save_pipeline_cache_tag(...)`.
  - Implemented `mpt-shaderprep` (exits `3` with `@@skip` if no Vulkan 1.3 GPU is present; writes `cache/vk_pipelines.bin`, `vk_pipelines.tag`, `shaderprep.json`).
- **Launcher & Preparer (`tools/mpt_launcher/`, `third_party/CMakeLists.txt`, `recomplauncher.json`, `setup/pack_tools.ps1`)**:
  - Split ImGui into `imgui_core`, `imgui_sdlrenderer` (zero Vulkan), and `imgui` (Vulkan).
  - Implemented `MPT-Launcher` with `--prepare`, `--prepare-shaders`, `--play` (exit `20`/`21` checks), `--smoke-test`, `--version`, and interactive Visor-themed SDL3 2D Renderer UI. Verified `objdump -p MPT-Launcher.exe` has **0 Vulkan imports**.
- **End-to-End Verification**:
  - Debug & Release builds clean (0 warnings, 0 errors); `ctest` passes (`mpt_tests.exe`: `22 passed, 0 failed`) in both Debug and Release.
  - `MPT-Launcher.exe --prepare --data C:\Projects\MPT\extracted\test_install --game=C:\Projects\MPT\rom\Metroid Prime Trilogy (USA).rvz --target fe --poc-subset` built `MetroidPrimeTrilogy.exe`, `extracted/mpt_fe.dll`, `mpt-install.json`, `cache/vk_pipelines.bin`, `cache/shaderprep.json`.
  - Running `C:\Projects\MPT\extracted\test_install\MetroidPrimeTrilogy.exe --data ... --game fe --smoke-test --vk-validation --console` logged `LoadedGameModule=mpt_fe Functions=64 Entry=0x800060A4 GameLibId=8fe8b3dd8fc1a77f`, `Frames=8`, `VulkanValidationErrors=0`, exit code `0`.
  - Staged package verification via `setup/pack_tools.ps1` passed cleanly (`build/package-dev`).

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

## 2. Next Immediate Stage (Stage 3I — WPAD Read Path, Windowed Presentation & AX Mixing)

**Target**: Finish **Milestone 3**: give the launcher Wii Remote input from `WpadHle`, present its frames through `GxVulkanRenderer`, and produce AX audio.

1. **WPAD read path (`src/runtime/src/sdk_hle.cpp`, `wpad_hle.hpp`)**: identify the launcher's controller read (`KPADRead` or `WPADRead`, plus `WPADSetDataFormat` / `WPADSetSamplingCallback`) by signature or call-site analysis (they are not in `selfile.sel`), and fill the guest status from `WpadHle::write_wpad_status` for channel 0 (already reported connected by `WPADProbe`).
2. **Frame loop & presentation**: run the launcher with the windowed runtime (not `--boot-test`) so `GxVulkanRenderer` presents the `XfbCopies`; consider making the boot-test call budget time-based, since the launcher's timed waits need ~220M calls.
3. **AX command-list mixing**: consume the AX command lists the DSP task receives and mix voices into the `mpt_audio` AI stream.
4. **RSO robustness**: other `fe` RSOs (`ScriptGUIScreenFrontEndUI`, `Tweaks`, ...) are recompiled but not yet linked by the guest in the observed boot; verify they bind when loaded, and handle module unlink (stale registrations are only dropped when a new module overlaps them).

## 3. Open Blockers / Notes
- **Generated Game Code Kept External**: All extracted binaries (`C:\Projects\MPT\extracted\R3ME01\`) and generated C++ (`C:\Projects\MPT\extracted\recomp_fe\`, `poc_recomp\`) remain strictly outside `C:\Projects\MPT\source\`.
- **MSVC & Linux CI**: Presets `windows-msvc-*` and `linux-clang-*` are defined in `CMakePresets.json` but untested locally (`cl.exe` and Linux host are not present on this build machine).
- **Guest threads on host threads**: `GuestThreadSwitcher` parks worker coroutines on detached host threads; parked threads stay blocked until process exit (by design, single-run boot/test process). Spawned coroutines use the EXE's default stack reserve, same as the main thread.
- **DSP/AX**: the DSP model only boots tasks (`DSP_INIT`); AX command lists are not mixed yet, so audio output is silent.
- **RSO binding limits**: modules are bound lazily on the first call into them and stay registered until another module is bound over an overlapping range; an unlinked module whose memory is reused for non-RSO code would keep stale registrations. Only one placement per module is tracked (one `g_rso_bias` per module).
