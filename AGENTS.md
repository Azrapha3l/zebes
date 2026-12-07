# AGENTS.md — Metroid Prime Trilogy Recompilation Rules

This file defines permanent architectural, legal, and workflow rules for human developers and AI coding agents working in `C:\Projects\MPT\source`.

## 1. Strict Legal, Licensing, and Asset Boundaries

- **NEVER commit copyrighted Nintendo/Retro Studios files** into `C:\Projects\MPT\source`:
  - No `.rvz`, `.iso`, `.wbfs`, `.gcz`, `.dol`, `.rel`, `.rso`, `.pak`, `.thp`, `.dsp`, extracted assets, or encryption keys (`common-key`, `key.bin`, etc.).
  - Keep user ROMs in `C:\Projects\MPT\rom\`, extracted files in `C:\Projects\MPT\extracted\`, and cloned reference repositories in `C:\Projects\MPT\references\`. All three sit **outside** `C:\Projects\MPT\source`.
- **NEVER copy GPL-licensed source code** (e.g., Dolphin, PrimeHack, UnleashedRecomp, DolRecomp, OpenGP) or commercial-restricted code (`NWiiRecomp`) into `C:\Projects\MPT\source`.
  - Use GPL/restricted repositories strictly for architectural study, binary format understanding, and address/behavior research.
  - All code in `C:\Projects\MPT\source` must remain **MIT-compatible** with permissively licensed third-party dependencies listed in `docs/ThirdParty.md`.
- **NEVER modify external repositories or ROMs**:
  - `C:\Projects\EoW\EoW-Recomp` (TriRod) and `C:\Projects\MPT\rom\*` are strictly read-only.
  - Do not copy Nintendo Switch-specific code (`nvn`, `maxwell`, `Horizon` kernel/IPC/SVC, `nxpkg`, Objective-C `.mm`, Android) from TriRod.

## 2. Checkpointing & Continuity

- **Update `docs/Status.md` at the end of EVERY stage or substantial work block** before ending your turn.
- Distinguish **Verified Facts** (directly observed from files or tool output in the current session) from **Assumptions / Hypotheses** and **Planned Work**.
- Never mark a feature complete or a test passing unless you ran the build/test after your final edit and observed it pass.

## 3. Architecture & Code Quality Rules

- **Primary Graphics API**: Vulkan 1.3 only for the main renderer. Do not add DirectX or OpenGL main renderer backends.
- **Input API**: SDL3 Gamepad API for full controller-only navigation and gameplay.
- **Platform Isolation**: Isolate Win32/POSIX OS calls behind `src/platform/` interfaces (`platform.hpp`). Do not scatter `#ifdef _WIN32` across runtime subsystems.
- **Menu Integrity**: Only expose settings in the F1 Visor configuration menu (`src/ui/`) that are actually wired and functional.
- **Generated vs. Manual Code**: Keep recompiler-generated C++ game code strictly separated from manually maintained runtime code. Never hand-edit generated files; fix the recompiler or patch definitions instead.
- **No Game Executable in CMake**: CMake builds ONLY static runtime archives (`mpt_app_runtime`), the self-contained `link-kit/`, and tools (`MPT-Launcher`, `mpt-build`, `mpt_recomp`, `mpt-shaderprep`, `mpt_inspect`). CMake must **NEVER** define or build the final `MetroidPrimeTrilogy` executable; only `MPT-Launcher` / `mpt-build` produce the game executable and `mpt_<mod>.dll` modules from the user's disc image.
- **No Vulkan in Launcher**: `MPT-Launcher` renders solely via SDL3's 2D renderer (`SDL_Renderer`) + `imgui_sdlrenderer` and must not link Vulkan or runtime game/GX code.
- **Logging Discipline**: Use structured categorized logging (`mpt_diagnostics`). Use `LOG_FIRST` for repeated missing HLE/instruction/GX diagnostics so logs remain readable.

## 4. Build & Test Commands (Windows x64 — MSYS2 UCRT64 Clang)

```powershell
cmake --preset windows-ucrt64-clang-debug
cmake --build --preset windows-ucrt64-clang-debug
ctest --preset windows-ucrt64-clang-debug --output-on-failure
```

Verify cleanliness before committing:

```powershell
git status --ignored
```
