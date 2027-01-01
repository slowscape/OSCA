# 03 — Open Design Questions

Status legend: ✅ decided · 🟡 partly decided · ⬜ open. When a question is decided, its details move into the linked doc.

**v0.1.0 is built** (2026-11-14): [06_IMPLEMENTATION.md](06_IMPLEMENTATION.md). Its ⚙ implementation defaults were reviewed on 2026-11-14. One design conflict is still open: K key-tracking.

## A. What is OSCA?
1. ✅ **Relationship to ORCA.** A standalone synth (a separate console app) that *receives* MIDI (notes and clock) from Orca-c. **No OSC** (decided 2026-11-14). It can also sequence itself with ORCA-style C/T/D/U, and its patches are built on an ORCA-like grid where every letter is a module. See [04](04_AUDIO_STACK.md) and [05](05_GRID_MODEL.md).
2. ✅ **Orca-c semantics.** Not embedded. Kept ORCA ops (A B C D F G H I J L M P Q R T U V W Y Z) behave as in Orca-c on glyphs, and the math ops also work on audio. Replaced by synth modules: E K N O S X. H, P, Q and W were spare. **2026-11-15:** E and W swapped: W is now the envelope and E is ORCA east again, leaving H, P and Q spare.
   - ✅ **Name: OSCA** (decided 2026-11-14, replacing the working name "orcaSynth"). The project folder is still `orcaSynth/`.
3. ✅ **No Pilot compatibility** (decided 2026-11-14). Existing `.orca` files don't apply.

## B. Sound engine
4. 🟡 **Synthesis.** Modular. DSP = **Soundpipe + our own extras** ([04](04_AUDIO_STACK.md)). Operator set being defined ([05 §8](05_GRID_MODEL.md)).
5. 🟡 **Voices.** Mono first, poly later.
6. ✅ **Effects.** One grid operator: `in X type time size feedback mix`, with the input on the left. Types: reverb, phaser, delay, wavefolder, comb. time is tempo-locked ([05 §8](05_GRID_MODEL.md)).
7. ✅ **Timing.** ORCA frame clock for the discrete ops. Audio modules run per sample. Incoming MIDI clock takes over when present, otherwise the internal BPM is used ([05 §6](05_GRID_MODEL.md)).
8. ✅ **Recording** (decided 2026-11-14): record the master output to a WAV file via miniaudio. Controls are in [06](06_IMPLEMENTATION.md).

## C. Look & feel
9. ✅ **Terminal app** (curses), like Orca-c.
10. ✅ **Ecosystem theme support** (decided 2026-11-14). The default look is Orca-c's.
11. ⬜ Font: the terminal decides.
12. ✅ **What it shows.** Live signal cells animate as ASCII wave glyphs. MIDI readers show `*` on note-in. A bottom **cursor inspector bar** describes the cell under the cursor ([05 §5](05_GRID_MODEL.md)).
13. ✅ **Editing.** Cursor-on-grid, like ORCA.

## D. Platform & stack
14. ✅ **Cross-platform** (Windows, macOS, Linux).
15. ✅ **C99 + curses**, same as Orca-c. miniaudio, PortMidi ([04](04_AUDIO_STACK.md)).
16. ✅ **I/O.** MIDI in via PortMidi (notes and clock). No OSC.

## E. Suite context
17. ✅ **None** (decided 2026-11-14). **Orca-c is the only look-and-feel reference.**

## Grid-model questions now tracked in [05](05_GRID_MODEL.md)
**Decided 2026-11-14:**
- `!` sums left and top, ignores plain glyphs (no DC), and has a level port (`.` = full).
- B on audio = plain `a − b`.
- Value scale = **glyph units**. Normalised is kept as a future idea or settings toggle.
- **Negative signals:** shift at the read. Clamp is a settings option.
- **K and X take their input on the left.** X = `in X type time size feedback mix`, with reverb, phaser, delay, wavefolder and comb. time = clock-locked repeat time, size = length or number of repeats, mix defaults to full wet.
- **Confirmed proposals:** collision rule (scan order, per-frame dropout) · ports for E, O, S and N · wave, noise and filter tables · DC-blocker and limiter off by default.
- **E/S time in seconds** by default, with frames as a settings option.
- **Per-wave-type animation glyphs** ([05 §5](05_GRID_MODEL.md)).
- Clock: MIDI clock takes over when present.

**Also decided:** app name **OSCA** · **no OSC support** · delay: size = number of repeats, feedback = level of each repeat.

**Open (grid model):**
- MIDI pitch into K's cutoff (05 §6, "key-tracking") doesn't work with the 0–35 cutoff scale: note numbers like 60 just open the filter. Needs a call (see [06](06_IMPLEMENTATION.md)).
- ~~Review the ⚙ implementation defaults in 06.~~ Done 2026-11-14: all kept, except `.` octave = 3.

**Simmering:** port smoothing (zipper noise; Z gives a manual fix) · ORCA ops (F, R, I, V, G, T) reading audio signals.
