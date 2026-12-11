# AGENTS.md — Zebes (Metroid Prime Trilogy Recompilation) Rules

This file defines permanent architectural, legal, and workflow rules for human developers and AI coding agents working in `C:\Projects\MPT\source`.

## 1. Strict Legal, Licensing, and Asset Boundaries

- **NEVER commit copyrighted Nintendo/Retro Studios files** into `C:\Projects\MPT\source`:
  - No `.rvz`, `.iso`, `.wbfs`, `.gcz`, `.dol`, `.rel`, `.rso`, `.pak`, `.thp`, `.dsp`, extracted assets, or encryption keys (`common-key`, `key.bin`, etc.).
  - Keep user ROMs in `C:\Projects\MPT\rom\`, extracted files in `C:\Projects\MPT\extracted\`, and cloned reference repositories in `C:\Projects\MPT\references\`. All three sit **outside** `C:\Projects\MPT\source`.
- **Project license: GPL-3.0-or-later** (`LICENSE`; relicensed from MIT on 2026-12-09 by the project owner).
  - Code may be copied or adapted from GPL-3.0-compatible references: permissive ones (Aurora, XenonRecomp, N64Recomp, nod, decomp-toolkit: MIT/Apache-2.0) and GPL-2.0-or-later / GPL-3.0 ones (Dolphin, PrimeHack, DolRecomp, OpenGP).
  - Keep the original copyright/license notice of copied code (a comment naming the source file and its license), and record each source in `docs/ThirdParty.md`.
  - **NEVER copy GPL-2.0-only code** (incompatible with GPL-3.0) or commercial-restricted code (`NWiiRecomp`, Modified MIT Non-Commercial): study only.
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
- **No Game Executable in CMake**: CMake builds ONLY static runtime archives (`mpt_app_runtime`), the self-contained `link-kit/`, and tools (`Zebes-Launcher`, `zebes-build`, `mpt_recomp`, `zebes-shaderprep`, `mpt_inspect`). CMake must **NEVER** define or build the final `Zebes` executable; only `Zebes-Launcher` / `zebes-build` produce the game executable and `mpt_<mod>.dll` modules from the user's disc image.
- **No Vulkan in Launcher**: `Zebes-Launcher` renders solely via SDL3's 2D renderer (`SDL_Renderer`) + `imgui_sdlrenderer` and must not link Vulkan or runtime game/GX code.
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
