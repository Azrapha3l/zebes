# Zebes Tool Progress Protocol (version 1)

`Zebes-Launcher` invokes `zebes-build` and `zebes-shaderprep` as headless child processes and parses structured `@@` lines on stdout.

## Output Streams

- **Stdout lines beginning with `@@`**: machine-readable single-line UTF-8 protocol events flushed immediately.
- **All other stdout and stderr**: diagnostic output displayed in the launcher's **Show details** panel and written to `<data>/logs/last-build.log`.
- **Exit codes**:
  - `0`: completed (`@@done`)
  - `1`: failed (`@@error`)
  - `2`: invalid CLI usage
  - `3`: skipped (`zebes-shaderprep` when no Vulkan 1.3 GPU is available; non-fatal)

## Event Format

| Event | Meaning |
|---|---|
| `@@protocol <n> <tool> <version>` | Protocol version (`1`), tool name, and package version |
| `@@stage <id> <title>` | Begins a visible stage (`files`, `translate`, `compile`, `shaders`) |
| `@@progress <0..1> [activity]` | Current stage progress fraction (`0.0` to `1.0`) and optional status |
| `@@tool <name> start <cmdline>` | Child tool invocation (`mpt_recomp`, `cc`, `link-exe`, `link-dll`) |
| `@@tool <name> end <exit> <log>` | Child tool completion and per-tool log path |
| `@@check ok\|bad <message>` | Result of `zebes-build check` disc verification |
| `@@extracted none\|current\|stale\|incomplete <message>` | Existing `<data>/extracted/` state |
| `@@info <text>` | Stage summary message |
| `@@warn <text>` | Non-fatal warning |
| `@@skip <text>` | Stage skipped (`zebes-shaderprep`) |
| `@@error <text>` | Fatal build error |
| `@@done` | Tool finished successfully |
