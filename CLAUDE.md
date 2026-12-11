# Metroid Prime Trilogy developer handoff

Follow [AGENTS.md](AGENTS.md) for repository rules and [docs/Build.md](docs/Build.md) for the build. Keep investigation and verification results in [docs/Status.md](docs/Status.md).

## Prime 3 opening cockpit

Use the Trilogy NTSC-U `R3ME01` rev 0 DOL, static exports from `extracted/rso/mp3/selfile.sel`, and the runtime RSO load addresses. The cockpit is area `D8E467FA5552DFB2` in `MP3/Metroid1.pak`. The scene routes button presses through `Radio - Handle Key Entry` (`0x1802A4`) and `Radio Code Handler` (`0x180356`). The identification code is `2, 7, 5, 1`, clockwise from the upper left. `0x180263` moves Samus into position and naturally reaches state 4. `0x180232` is the later push-forward thruster action.

The old runtime accepted the code and stayed at the flat waveform with Cancel disabled. `Radio - GF Escort Reply` (`0x180453`, `CScriptStreamedAudio`) stayed active while the named sound was opening. The FMOD file thread had suspended after its DVD completion callback had already run. The stream thread waited on that file thread while holding the mutex needed by the nonblocking open thread. The runtime now schedules `/dev/di` transfer completion on the drive clock so the original guest callback can wake the file thread. See [the status checkpoint](docs/Status.md#2026-12-11-prime-3-cockpit) for the call chain, tests, and remaining validation.

`--trace-mp3-cockpit` records selected script object transitions and audio handles. `--dump-audio <path.wav>` captures AI DMA output. Add `--verbose` to record DI read completions.
