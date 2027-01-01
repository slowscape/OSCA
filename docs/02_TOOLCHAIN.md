# 02 — Toolchain: building & testing reference ORCA

Status: **reference ORCA (C) builds and passes all tests.** Nothing for OSCA itself is chosen or installed yet.

## Building reference ORCA (WSL)

Upstream supports Linux, macOS, and Windows through Cygwin or WSL. We use WSL. The source is copied to the Linux filesystem so `REFERENCE/` stays pristine:

```bash
wsl -d Ubuntu -u root -- sh -c 'rm -rf /root/orca-c && cp -r "/path/to/osca/REFERENCE/Orca-c-master/Orca-c-master" /root/orca-c && cd /root/orca-c && make release && ./tool build cli && ./tool build -d cli'
```

Outputs: `build/orca` (TUI + PortMidi), `build/cli` (headless), `build/debug/cli` (ASan + UBSan). The build gives **zero compiler warnings** under `-Wall -Wextra -Wpedantic -Wconversion`.

Run the live editor:
```bash
wsl -d Ubuntu -u root -- /root/orca-c/build/orca /root/orca-c/examples/misc/popcorn.orca
```
WSL has no MIDI hardware routing by default. In WSL the TUI works, but MIDI output only reaches "Midi Through". To hear anything from reference ORCA we would need a native Windows build or a network bridge.

## Test harness: `tools/test_orca_c.sh`

Upstream ships no tests, so I wrote one:
```bash
wsl -d Ubuntu -u root -- sh "/path/to/osca/tools/test_orca_c.sh" /root/orca-c
```
| Suite | What it checks | Result |
|---|---|---|
| Operator golden tests | 22 hand-written grids (A B M L F C D E J Y T V X Z R #, lowercase-needs-bang, wall→bang, base-36 wrap) | 22/22 |
| Sanitizer sweep | every example under ASan/UBSan, 200 ticks | 43/43 clean |
| Determinism | release vs debug output identical after 500 ticks | 43/43 |
| Benchmark | 10 000 ticks per benchmark file | 8–54 ms, so roughly 1 µs to 5 µs per tick |
| TUI smoke | `orca` runs in a pty without crashing | ok |

**Total: 109 passed, 0 failed.**

The golden tests double as an **executable spec**. If OSCA re-implements or ports the VM, the same grids can be its conformance suite.

## Toolchain options for OSCA (for discussion — nothing chosen)

The app's stack depends on design answers (see `03_OPEN_QUESTIONS.md`). Options and what each would need installed:

| Route | Install needed | Notes |
|---|---|---|
| C + native Windows (MSYS2 MinGW or MSVC Build Tools) | MSYS2 (winget) **or** VS Build Tools (~5 GB) | Reuses `sim.c` directly. Audio through WASAPI or miniaudio, UI through a terminal or SDL/raylib |
| Rust | already installed. MSVC linker / Build Tools probably needed | `cpal` audio, `egui`/`wgpu` or a TUI (`ratatui`). The VM can be FFI'd or ported |
| Web / Electron (like Pilot) | Node LTS | Web Audio + canvas, which is closest to Orca-js and Pilot. Least low-level audio control |
| Terminal-only (ncurses-style) | any of the above | Most faithful to Orca-c's look. Audio still needs a native backend |

