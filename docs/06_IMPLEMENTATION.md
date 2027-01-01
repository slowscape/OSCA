# 06 — Implementation (v0.1.0)

Status: **built and tested** (2026-11-14). The design decisions are in [03](03_OPEN_QUESTIONS.md)–[05](05_GRID_MODEL.md). This doc records how they were built, plus every **implementation default** I had to pick while building. Those are marked ⚙ and are **for your review**: none of them were discussed, and each is a one-line change.

## What exists
| Path | What |
|---|---|
| `build/windows/osca.exe` | Windows executable (static, no DLLs). Runs in Windows Terminal or a console |
| `build/linux/osca` | Linux executable (built in WSL) |
| `src/` | OSCA source (C99) |
| `examples/*.osca` | `filter.osca` (the 05 worked example), `sequence.osca`, `midi.osca` |
| `tests/run_tests.sh` | Test suite (98 checks) |
| `Makefile` | `make linux`, `make windows`, `make test` (run in WSL) |

## Architecture
OSCA is a **fork of Orca-c** (MIT): same grid editor, cursor, selection, undo, menus, keys and HUD. Orca-c's MIDI/OSC/UDP *output* is removed. OSCA adds:

| File | Role |
|---|---|
| `src/sim.c` | The VM. ORCA's kept ops, ported line-for-line from Orca-c's `sim.c`, plus the synth modules. Modules don't make sound here: they build a **signal graph** each frame and mark which cells carry signals (a per-cell layer, separate from the glyphs) |
| `src/engine.c` | Audio engine. Runs the graph per sample (glyph units: audio ±17.5, envelopes 0–35), sums every `!` into the stereo master, then the optional DC-blocker and limiter, then master volume. DSP state persists while a module stays in place |
| `src/audio.c` | miniaudio: playback device (48 kHz stereo float) and the WAV recorder |
| `src/midi_in.c` | PortMidi input: notes as global state (mono, last-note priority) and MIDI clock |
| `src/theme.c` | Reads Ecosystem theme `.svg` files |
| `src/osca_main.c` | The TUI (fork of Orca-c's `tui_main.c`) and the headless test modes |

- **Timing.** The main thread runs ORCA frames (internal BPM, or 6 MIDI clock ticks = 1 frame) and hands each frame's graph to the audio thread. **Sample-exact (2026-11-18):** with an audio device running, frames run 40 ms ahead of the audio clock and each graph is queued with the exact sample it starts on, so bangs land on the grid however late the main loop wakes. On Windows the main loop also no longer waits inside PDCurses, which only sleeps in 50 ms steps (the cause of the stutter, and of sluggish MIDI polling). Set `OSCA_SCHED_STATS=<file>` to write timing stats there on exit: a 15 s D2 run had 133 frames, 0 late.
- **Signal cells.** A module writes `.` into its output cell and the signal lives in the separate layer. That keeps saved files clean. ORCA ops reading a signal cell see a glyph ("shift at the read"). A glyph written into a signal cell later in scan order replaces the signal for that frame (the collision rule).
- **Pause** (space) stops the frame clock **and the sound** (2026-11-15): the master fades out over 10 ms, then the graph stops running, so every module's state (envelopes, LFO phase, delay and reverb tails) freezes and picks up where it left off on play. A recording skips the paused stretch. The signal-cell animations freeze too (2026-12-04), so a stopped grid looks stopped.

## Running it
```
osca.exe [file.osca]                 open the grid editor (auto-plays)
osca.exe --render out.wav --frames 64 file.osca   offline render, no UI
osca.exe --print --frames 8 file.osca             run N frames, print the grid
osca.exe --audio-test                open the audio device silently for 1 s
osca.exe --midi-list                 list MIDI inputs
```
Keys are Orca-c's (press `?` in the app), plus: **Ctrl+W** start/stop recording, **`-` / `=`** master volume, **Ctrl+D / F1** main menu (Record, MIDI Input, Settings, Appearance → Theme).

Changes from Orca-c's keys:
- **Backspace** erases the cell and then steps left, so repeated presses clear a run right to left. Orca-c only erases in place. Typing still doesn't move the cursor; append mode (Tab) is unchanged.
- **Paste (Windows):** Windows consoles don't pass bracketed paste through, so a paste arrives as a burst of keys. A burst of 3+ characters, or 2+ with a line break, is written as a block at the cursor (spaces skip a cell), the same as Orca-c's bracketed paste on Linux. Windows Terminal's "multiple lines" warning is its own; it can be turned off in its settings (Interaction → "Warn when pasting multiple lines").
- **Windows:** the terminal sends Backspace as Ctrl+H, so Ctrl+H no longer moves left (use the arrow keys).
- **File browser (2026-11-19):** Open (`Ctrl+O` or the menu) and Save As show a scrolling list of folders and `.osca`/`.orca` files: arrows + Enter, `../` goes up, Esc closes. Open keeps "[ Type a path... ]" for typing a path. Save As has "[ Save in this folder... ]", and picking an existing file pre-fills its name so Enter overwrites it. A name typed without an extension gets `.osca`.
- **Swing (2026-11-23):** MPC-style 16th-note swing, 50% (straight) to 75%. Each odd 16th lands at swing% of its 8th note (66% = triplet feel). Set it in **Settings → Swing** or with **Alt+Shift+< / >** (1% steps). It's saved in `osca.conf`, and the HUD always shows it after the volume (`swing58`, bold when swung). It works with the internal clock and with MIDI clock, and in offline renders (`--swing 58`).
- **Auto-fit Grid to Window (2026-12-04, on by default):** when the window is resized, the grid grows or shrinks to fill it, like Ctrl+D → Auto-fit Grid → Nicely. It never shrinks smaller than the patch: every non-empty cell is kept. These resizes stay out of undo. Toggle it in **Settings**; saved in `osca.conf`. Saving a file saves the grid at its current size.
- **T's playhead:** T's active value is drawn bold (bright), so you can see where the sequence is; the other values stay dim.
- **Mouse:** click to move the cursor, drag to select (Orca-c's mouse code, now enabled on Windows too via PDCurses' ncurses-style mouse API).
- **Windows fixes:** selection boxes weren't drawn (PDCurses' `winchnstr` returns OK, not a count). Colours were swapped (PDCurses' default colour numbering is BGR; now built with `PDC_RGB`).
- **Windows:** PDCurses' key table (`thirdparty/pdcurses/wincon/pdckbd.c`) is patched so arrow keys that arrive without Windows' "extended key" flag are still arrows. Unpatched, they became keypad keys, and Shift+arrow typed `4`/`6`/`8`/`2` into the grid.

## Build
In WSL (Ubuntu, as root), from the `orcaSynth` folder: `make all`. Vendored dependencies live in `thirdparty/`:
- Soundpipe subset: moogladder, wpkorg35, zitarev, phaser, noise, pinknoise, brown, dcblock, peaklim, plus our own `sp_base.c` instead of upstream's libsndfile-based one.
- miniaudio 0.11.21.
- PortMidi 2.0.4.
- PDCurses 3.9 (wincon, wide/UTF-8).

The Windows build is cross-compiled with MinGW-w64.

## Tests (`sh tests/run_tests.sh /root/orca-c/build/cli`): 98 checks, all passing
- **ORCA conformance.** OSCA's grid output is byte-identical to Orca-c's CLI:
  - for 8 bundled Orca-c examples at 1/7/64 ticks (the other 35 use ops OSCA replaced);
  - for 5 hand-written grids covering every kept op.
- **VM rules.**
  - The signal layer.
  - Shifted read.
  - The collision rule.
  - J carries signals, and so do the copy ops G, P, Q, T and V (audio renders through each).
  - Lowercase module letters are inert.
  - Glyph math is unchanged from ORCA.
- **Audio renders.**
  - Silence where the design says silence: no `!`, a plain glyph above `!`, level `0`.
  - Pan hard left/right.
  - `!` sums its left and top inputs.
  - Every wave, filter type, effect type and noise colour.
  - LFO waves.
  - The VCA, mixing, B, L, Z and `&`.
  - No NaNs.
  - No clipping on sequenced or FM'd saws.
- Also checked by hand:
  - Linux: TUI driven in tmux (typing, inspector bar, menus, Settings toggles, recording → valid WAV, `osca.conf` written).
  - Windows `.exe`: headless output identical to Linux, `--audio-test` ok through WASAPI, TUI launches and idles.

## ⚙ Implementation defaults (reviewed 2026-11-14)
All kept as built, except one change: **O's octave `.` = 3**, so a bare `O` is audible (changed again 2026-11-18 to **5 = middle C**). When an `&` feeds the note port, `.` still means no transpose (05 §6), because MIDI pitch carries its own octave.

**Values** (glyph units, `.` = the default shown):

| Where | What I picked |
|---|---|
| O/S shape | Last port: `O wave oct note fm shape`, `S wave rate shape`. Skews the wave: the rise takes (1 − shape/35) of each cycle. `0` = `/|` (ramp up), `h` = `/\` (even), `z` = `|\` (ramp down). On a square it's the pulse width; on a sine it's a phase skew (still a plain sine at `h`). `.` = the wave's own shape (saw `0`, others `h`), so old patches sound the same. Triangle and saw are one family now: a saw is a triangle with shape `0`. The pure ramps are band-limited; in-between skews are not, so very steep skews alias a little |
| O pitch | MIDI note = `oct×12 + note + fm`, using Orca-c's numbering, so `O5C` = MIDI 60 (middle C, 262 Hz) and `O3C` = MIDI 36 (65 Hz). `.` oct = **5**, so a bare `O` plays middle C. With `&` in the note port, `.` oct = 0 (no transpose). Digits in the note port = semitones |
| O fm | Exponential, in semitones: a signal swinging ±17.5 bends ±17.5 semitones. Put it through M for depth |
| O waves | Our own **polyBLEP** saw/square and naive triangle. Soundpipe's band-limited oscillators spike on every note change and under FM, so they're out (tested) |
| S rate | Higher = slower, like ORCA's C. Seconds mode: period = rate × 0.25 s. Frames mode: rate × 2 frames (the two match at 120 BPM). `.` = 1 |
| S&H | New random value each period |
| Typed-value smoothing | A typed value (or D/U gate) in a dial or math port glides over ~5 ms when it changes, so changing M's gain or a level doesn't click. Selectors (wave, type, colour, aspect, channel), O's oct and note, and W's bang inputs still jump. Signals aren't smoothed (use Z to slew those) |
| W times | Seconds mode: (v/35)² × 4 s (`1` ≈ 3 ms, `h` ≈ 0.9 s, `z` = 4 s). Frames mode: v frames. Attack is a linear ramp of at least 2 ms, so an instant attack doesn't click. Decay and release are **exponential** (analog-style, punchy); the time is how long they take to get within ~1% of the target |
| W defaults | **Kick-style** (2026-11-18): atk `.`=0 (instant), dec `.`=a (~1/3 s), sus `.`=0, rel `.`=a. Held notes need an explicit sustain, e.g. `W..z` |
| W trigger | No gate port. A `*` left of or above W = trigger (A→D→R). A signal there above 0.5 = held. Plain glyphs do nothing |
| D/U into audio | The cell below a D or U, read by an audio port: `*` = 35, `.` = 0 |
| K cutoff | 20 Hz × 2^(c×10/35): `0` = 20 Hz, `h` ≈ 580 Hz, `z` ≈ 20 kHz. `.` = **open**. Cutoff and res glide over ~5 ms, so stepped glyphs sweep instead of clicking |
| K res / drive | c/35. **Moog** (`.`): the ladder is now driven into its saturating stages (Soundpipe's ladder only saturates at ~40000× normal audio level, so before it was perfectly clean), with some bass make-up. `z` self-oscillates at the cutoff. **SVF** (`1`–`4`): the resonant state soft-clips, so `z` sings without blowing up. **Korg-35** (`5`): driven 1.5× into its built-in saturation |
| X reverb | **Stereo plate (2026-11-23)**, a Dattorro plate: the same family as Mutable Instruments' Clouds/Rings/Elements reverbs. Four input diffusers feed a figure-eight tank of slowly wobbling allpasses, delays and damping; left and right are tapped from different points. **time** = pre-delay (frames, up to 200 ms). **size** = decay: `0` ≈ 0.7 s, `h` ≈ 3.5 s, `.` = `k` ≈ 4–5 s, `z` ≈ near-endless. **fb** = tank wobble (the dreamy chorus): `0` still, `.` = `h`, `z` deep. It stays stereo into a `!` (also through J/Y/V); through M, K and other modules it becomes mono |
| X phaser | Sweep period = time frames. Depth = size/35. fb = the phaser's own feedback |
| X delay | A real feedback loop (2026-11-18). Time ≥ 1 frame. **size = how many repeats you hear** (`.` = 4): the loop gain is set so the last one is about −30 dB. **fb lengthens it** toward endless. Each repeat is darker (4.5 kHz damping in the loop) and gently saturated, with slight tape wow. Before, the default fb of 0 silenced every repeat after the first. Buffer 32 s |
| X fold | Gain = 1 + size/2, triangle fold. time unused |
| X comb | Loop = 1 frame ÷ 2^(time/4), so it is tempo-locked and gets pitched at high time values. Ring = 0.05 + size × 0.15 s |
| X fb, mix | fb = v/35. mix `.` = half (dry and wet equal; was full wet until 2026-11-23), otherwise v/35 |
| X cut | 12 dB/oct lowpass on X's whole output (after mix), on K's cutoff scale. `.` and `z` = open (bypassed) |
| Port layout | One convention for all synth modules (05 §8): inputs left · type first · dials · amounts last |
| & | Channel `0`–`f` = MIDI ch 1–16 (Orca-c's convention). Pitch = MIDI note number (60 until a note arrives). Gate = 35 while held, with a one-sample dip on each new note so W retriggers. Velocity = vel × 35/127 |
| ! | Equal-power pan. Level = v/35 |
| M on signals | a × b / 35, so `z` = unity gain |
| K/X inputs | Audio from the left **and** from above, summed like `!` (2026-12-04). Only a signal counts above (a glyph there is ignored), and the top port never takes over another op's cell. Watch the VCA layout: in `.J.N` / `..M.` / `...K`, the raw source sits right above K and now leaks in ungated, so move K/X out from under it (e.g. lower the VCA output with a J) |
| Invert | B on signals is plain `a − b`. `.B` with a signal on its right flips it (`0 − signal`, for audio and LFOs). `zB` flips an envelope (`z − W`: full until W fires) |
| Z on signals | Rate × 10 ms to cover the full 0–35 range. `.` = 1 |
| Shifted read | value + 17.5, rounded, so a signal at 0 reads as `i`. Module dials shift the same way (unrounded); audio/gate inputs and O's fm don't (05 §3) |
| Copy ops | G P Q T V carry a signal cell's signal, like J/Y. A V variable holds a signal for the rest of the frame (variables reset every frame, as in ORCA). Ops that compute from a value still use the shifted read |
| Master | 80 % volume by default. A hard clip at ±1 always protects the output |

**UI:**
- **HUD** is three rows: Orca-c's two, plus the inspector bar.
- **Colours:** synth modules (`O S N W K X & !`) and the cursor are black on **audio yellow `#eebe6c`**. ORCA operators are black on **Orca blue `#72DEC2`**.
  - Windows: exact RGB, through PDCurses colours 16/17. Bold doesn't shift colours above 15, a small patch in `pdcdisp.c`.
  - Linux: the nearest xterm-256 colours (79 and 215), without redefining your terminal palette. On 8- or 16-colour terminals, they fall back to the terminal's cyan and yellow.
- **Signal cells** use Orca-c's output style (reverse video) with the wave glyphs. O's cell is drawn from a slow "display cycle" of its own wave shape rather than the live audio, which flickers like noise at 30 fps. The display rate rises about 0.35 Hz per octave (O3C ≈ 0.7 Hz, O5C ≈ 1.4 Hz). S, W and the others still show their live value.
- **MIDI reader `*`** flashes for 120 ms on the reader's output cell.
- **Recording** goes to `osca-YYYYMMDD-HHMMSS.wav` in the current folder (32-bit float stereo).
- **Config** is `osca.conf` in the same place Orca-c keeps `orca.conf` (`~/.config`, or `%APPDATA%` on Windows).
- **Theme** is set in Appearance → Theme… with a path to an Ecosystem `.svg`. Empty = Orca-c's look.

## Known gaps and conflicts
1. **K key-tracking (05 §6).** MIDI pitch is a note number (60 for middle C), but cutoff only spans 0–35, so `&p` into K's cutoff just opens the filter. Fixing this needs a design call: a different cutoff scale, or a transpose via B first.
2. **Mono only**, as decided.
3. **MIDI input is untested with hardware.** It has only been tested with simulated input. To send MIDI from Orca-c to OSCA on Windows you need a virtual port (e.g. loopMIDI). Orca-c must also have "Send MIDI Beat Clock" on for OSCA to follow its tempo.
4. **Windows TUI not visually checked.** It launches and runs, but I haven't seen it on screen.
5. **macOS** hasn't been built (no Mac). The code is portable (ncurses, CoreAudio and CoreMIDI via the same libraries).
