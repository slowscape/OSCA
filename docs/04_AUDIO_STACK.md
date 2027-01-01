# 04 — Audio Stack

Status: **decided** (2026-11-13), unless marked *open*.

## Product shape
- **OSCA is a standalone, cross-platform console app** (Windows, macOS, Linux). It is a separate program from Orca-c.
- It receives **MIDI** (notes and clock) from Orca-c, which runs in its own console. **No OSC** (decided 2026-11-14).
- It can also run **with no MIDI at all** and sequence itself with ORCA-style C / T / D / U operators (see [05_GRID_MODEL.md](05_GRID_MODEL.md)).
- The stack is the same as Orca-c: **C99 plus a curses terminal UI**.

## Layers

| Layer | Choice | Notes |
|---|---|---|
| DSP modules | **Soundpipe** + our own extras | Vendored (copied into the tree). See below |
| Audio device out | **miniaudio** | Single-header C, public domain / MIT-0. WASAPI, CoreAudio, ALSA/PulseAudio. Can also write WAV |
| MIDI in | **PortMidi** | C, cross-platform. Orca-c already uses it for MIDI out |
| Console UI | **ncurses** (macOS/Linux), **PDCurses** (Windows) | Same curses API as Orca-c's `tui_main.c` |
| Timing | `sokol_time.h` | Already in Orca-c's `thirdparty/` |

Soundpipe does **not** replace an audio-I/O library. It only computes samples (`sp_<module>_compute` fills floats), with no devices or MIDI. miniaudio plays those samples, and PortMidi feeds control data in.

## Soundpipe facts
- MIT licence. About 130 modules, many ported from Csound and FAUST. Sample-accurate.
- **Archived (read-only) since 2024-01-14.** We vendor a frozen copy and maintain our own fixes. The author's successor project is *sndkit*.
- Needs **libsndfile** by default. We disable that in `config.mk`, because file I/O goes through miniaudio.
- Build is a Makefile, so for Windows we'd compile its `.c` files directly in our own build.

### Modules relevant to OSCA
| Area | Soundpipe modules |
|---|---|
| Oscillators | `osc`, `blsaw`, `blsquare`, `bltriangle` (band-limited), `oscmorph`, `fosc` (FM), `gbuzz`, `posc3` |
| Noise / random | `noise`, `pinknoise`, `brown`, `dust`, `randh`, `randi`, `jitter`, `rspline` |
| **Filters** | `moogladder`, `diode`, `wpkorg35` (MS-20), `tbvcf` (303), `lpf18`, `butlp`, `buthp`, `butbp`, `butbr`, `tone`, `atone`, `biquad`, `reson`, `mode`, `streson`, `comb`, `allpass`, `eqfil`, `pareq`, `fofilt`, `dcblock` |
| Envelopes | `adsr`, `tadsr`, `tenv`, `tenv2`, `tenvx`, `line`, `expon`, `tseg` |
| Smoothing | `port` (portamento/slew). Fixes zipper noise when frame-rate values hit audio ports |
| Delay / reverb | `delay`, `vdelay`, `smoothdelay`, `comb`, `revsc`, `zitarev`, `jcrev` |
| Distortion | `dist`, `saturator`, `fold`, `bitcrush`, `clip`, `pdhalf` |
| Physical models | `pluck`, `drip`, `mode`, `streson`, `bar` |
| Utility | `samphold`, `pan2`, `panst`, `crossfade`, `peaklim`, `compressor`, `scale`, `biscale` |
| Sequencing-ish | `metro`, `clock`, `count`, `tseq`, `dtrig`, `tgate` (we will likely use ORCA's own ops instead) |

### What v0.1 actually uses (see [06](06_IMPLEMENTATION.md))
- **From Soundpipe:** `moogladder`, `wpkorg35`, `zitarev`, `phaser`, `noise`, `pinknoise`, `brown`, `dcblock`, `peaklim`.
- **Our own:**
  - **Multimode SVF** (LP/HP/BP/notch).
  - **polyBLEP oscillators.** Soundpipe's `blsaw`/`blsquare`/`bltriangle` spike whenever their frequency jumps, so on every sequenced note and under FM. Measured, then replaced.
  - **Multi-tap delay** (size = repeat count).
  - **Comb.**
  - **Wavefolder.** Soundpipe's `fold` is a sample-rate "foldover" effect, not a wavefolder.
  - **ADSR** with OSCA's bang-trigger and gate semantics.

## Output path
Every `!` (speaker) operator in the grid is panned by its own pan port and summed onto the stereo master bus (see 05 §3). Then:
`stereo sum → [DC-blocker] → [limiter] → master volume → miniaudio`.
The DC-blocker and limiter are **optional**, toggled in the settings menu. Both are off by default. The settings menu also has **wrapped audio math** (off by default). A hard clip at ±1 after master volume always protects the output.
