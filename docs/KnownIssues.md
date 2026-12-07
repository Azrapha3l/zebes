# Known Issues, Risks & Open Questions

## 1. Verified Risks & Mitigations

| Risk / Blocker | Severity | Details & Mitigation |
|---|---|---|
| **Wii Partition Encryption** | High | Partition 1 of `Metroid Prime Trilogy (USA).rvz` is AES-128-CBC encrypted; Title Key decryption requires the proprietary Wii Common Key. **Mitigation**: Never embed keys in repo; setup utility (M2) will accept user-supplied key file or user-decrypted files. |
| **Multi-DOL & Dynamic `.rso`/`.rel` Execution** | High | Trilogy uses 4 DOLs (`rs5fe_p`, `rs5mp1_p`, `rs5mp2_p`, `rs5mp3_p`) and MP3 uses dynamic `.rso` modules. **Mitigation**: Shared runtime + per-game DLL architecture with clean `OSExec` context switch and REL/RSO relocation + isolated interpreter fallback for dynamic stubs. |
| **PowerPC Paired Singles & GQR Precision** | Medium | Broadway `ps_*` and `psq_l*`/`psq_st*` instructions use 8 `GQR` quantization registers and non-IEEE NaN/denormal quirks in rare edge cases. **Mitigation**: Exact unit-test suite comparing recompiled C++ helpers against known Broadway/Dolphin outputs in M2. |
| **MP3 Motion-Gated Progression** | High | Grapple Lasso, push/pull mechanisms, rotary locks, and cockpit switches require motion gestures. **Mitigation**: Complete per-game inventory in `docs/MotionInteractions.md` + context-sensitive controller overrides informed by PrimeHack. |
| **Shader Compilation Stutter** | Medium | Dynamic TEV/XF shader synthesis can hitch on first draw. **Mitigation**: Persistent SPIR-V cache, `VkPipelineCache`, `VK_EXT_graphics_pipeline_library`, and portable `GxShaderKey` warmup catalog. |
| **EFB Readbacks & Visor Effects** | Medium | Scan/Thermal/X-Ray visors and bloom/EFB copies in Retro's `rs5` engine rely on EFB-to-texture copies. **Mitigation**: Keep EFB copies GPU-resident in Vulkan; profile any CPU EFB peek calls in M4. |
| **MSVC Local Toolchain Untested** | Low | `cl.exe` is not installed on the current development host (`clang++` UCRT64 is primary). **Mitigation**: Portable C++23 code + `CMakePresets.json` MSVC preset ready for CI/VS verification. |

## 2. Unresolved Questions (To Verify in Milestone 2)

1. Exact sizes, `.text`/`.data`/`.bss` counts, and entry points of `rs5fe_p.dol`, `rs5mp1_p.dol`, `rs5mp2_p.dol`, and `rs5mp3_p.dol` from `R3ME01`.
2. Exact list of `.rel` / `.rso` modules loaded at runtime by `rs5fe_p` and `rs5mp3_p`.
3. Complete Revolution OS / IOS device (`/dev/di`, `/dev/fs`, `/dev/es`, `/dev/stm`, `/dev/usb/oh0`, `/dev/net`) call surface actually invoked by the four DOLs.
4. Exact Trilogy shared save file (`R3ME01` NAND banner/profile/game-slot) layout.
