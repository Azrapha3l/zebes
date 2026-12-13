# Zebes — Native PC Recompilation of Metroid Prime Trilogy

<a href="https://recomplauncher.com"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

A standalone native PC recompilation project for the Nintendo Wii release of **Metroid Prime Trilogy** (`R3ME01`), targeting Windows x64 first with a portable architecture designed for Linux and Steam Deck.

> [!IMPORTANT]
> Licensed under the **GNU General Public License v3.0 or later** (see `LICENSE`).
>
> This repository contains **only** project code (including code adapted from GPL-compatible references, credited in `docs/ThirdParty.md`), third-party dependencies, and documentation. It does **not** include copyrighted Nintendo/Retro Studios executables, game assets, disc images, or encryption keys. Users must provide their own legally obtained copy of *Metroid Prime Trilogy*.

## Project Goals

- **Genuine static PowerPC recompilation** of the Wii Broadway (`750CL`) executables (`rs5fe_p.dol`, `rs5mp1_p.dol`, `rs5mp2_p.dol`, `rs5mp3_p.dol`) and relocatable modules into native host C++ code running against a shared Wii OS/hardware HLE runtime.
- **Native Vulkan 1.3 renderer** translating Wii GX commands, TEV stages, XF lighting, and EFB/XFB behavior without DirectX or OpenGL backends.
- **Zero-stutter shader pipeline** with persistent SPIR-V and Vulkan pipeline caching, optional setup-time warmup, and portable shader-key catalogs.
- **Full controller-only playability** via SDL3 Gamepad API, modern dual-stick and classic control schemes, and contextual controller replacements for every Wii Remote/Nunchuk motion interaction across all three games and the Trilogy launcher.
- **Metroid Prime Visor F1 configuration menu** adapted from TriRod's two-pane controller-first Dear ImGui architecture.
- **Dolphin-compatible HD texture replacement** support without modifying original game images.

## Current Milestone

See [docs/Status.md](docs/Status.md) for live progress, verified components, and handoff notes.

- **Milestone 0 (Research & Architecture)**: Complete — reference repositories analyzed, `R3ME01` RVZ image verified, architecture and technical decisions documented.
- **Milestone 1 (Foundation)**: Active — CMake + Ninja + C++23 scaffolding, platform abstraction, structured diagnostics, configuration, guest memory primitives, RVZ/DOL/REL parser & inspector, SDL3 input, Vulkan 1.3 backend, Visor F1 menu, and automated tests.

## Quickstart (Windows x64 — MSYS2 UCRT64 Clang)

See [docs/Build.md](docs/Build.md) for full prerequisites and preset details.

```powershell
cmake --preset windows-ucrt64-clang-debug
cmake --build --preset windows-ucrt64-clang-debug
ctest --preset windows-ucrt64-clang-debug --output-on-failure
```

## Documentation Index

- [AGENTS.md](AGENTS.md) — Permanent engineering rules and AI handoff protocol
- [docs/Status.md](docs/Status.md) — Current milestone status, verification log, and next steps
- [docs/Architecture.md](docs/Architecture.md) — System & subsystem architecture
- [docs/Research.md](docs/Research.md) — Reference repository analysis & verified facts
- [docs/TechnicalDecisions.md](docs/TechnicalDecisions.md) — Architecture Decision Records (ADRs)
- [docs/Roadmap.md](docs/Roadmap.md) — Milestones 0–7 roadmap
- [docs/Build.md](docs/Build.md) — Build instructions & dependency setup
- [docs/GameVersions.md](docs/GameVersions.md) — Verified disc/executable versions & key policy
- [docs/ControllerSupport.md](docs/ControllerSupport.md) — SDL3 controller & PrimeHack-informed camera/input design
- [docs/MotionInteractions.md](docs/MotionInteractions.md) — Wii motion interaction inventory & replacement plan
- [docs/Graphics.md](docs/Graphics.md) — Wii GX -> Vulkan 1.3 & shader warmup architecture
- [docs/TextureReplacement.md](docs/TextureReplacement.md) — Dolphin-compatible HD texture replacement design
- [docs/KnownIssues.md](docs/KnownIssues.md) — Known risks, blockers, and open questions
- [docs/ThirdParty.md](docs/ThirdParty.md) — Third-party dependency and reference license inventory

## Legal & Credits

*Metroid Prime Trilogy* is a trademark of Nintendo / Retro Studios. This fan project is not affiliated with, endorsed by, or sponsored by Nintendo.

Key technical inspirations and references are documented in [docs/Research.md](docs/Research.md) and [docs/ThirdParty.md](docs/ThirdParty.md) (including TriRod's F1 menu/Vulkan pipeline architecture, Encounter's MIT-licensed Aurora GX compatibility layer and `nod`, Hedge-dev's MIT-licensed `XenonRecomp`, and `N64Recomp`).
