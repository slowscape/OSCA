# 01 — ORCA Reference Digest

Status: **research notes** (facts about existing ORCA, not design decisions for OSCA).

Sources (`REFERENCE/` is a local folder of upstream checkouts and isn't part of this repository):
- `REFERENCE/Orca-c-master/` — the C implementation (VM + ncurses TUI), the code base this digest is built from.
- `REFERENCE/Orca-js/` — JS/Electron Orca (cloned from github.com/hundredrabbits/Orca). Has the canonical theme, the canvas renderer and the command set.
- `REFERENCE/Pilot/` — Hundred Rabbits' companion UDP synth (cloned from github.com/hundredrabbits/Pilot). It is the closest existing thing to "an ORCA-style synth".
- wiki.xxiivv.com/site/orca.html and the Orca README.

---

## 1. What ORCA is

ORCA is a 2-D esoteric language and live editor. The program is a rectangular grid of single characters (glyphs). On each **frame/tick** the VM scans the grid and every operator acts on its neighbours. ORCA makes **no sound itself**. It emits events (MIDI, OSC, UDP) to external synths.

- **Uppercase** letters run every frame.
- **Lowercase** letters run only when *banged*, meaning a `*` sits in one of the 4 orthogonal neighbours.
- All values are **base-36**: `0-9` = 0–9, `a-z`/`A-Z` = 10–35. Case is preserved on outputs: the result takes its case from the right-hand input (`glyph_with_case`).
- `.` = empty cell. `*` = bang, which lives one frame and then erases itself.

## 2. VM core (C: `sim.c`, ~800 lines; this is the whole language)

Data model:
| Buffer | Type | Meaning |
|---|---|---|
| `gbuffer` | `char[h*w]` | glyphs: the program and its state |
| `mbuffer` | `U8[h*w]` | per-cell **mark flags**, cleared and rebuilt every tick |
| `vars_slots[36]` | `char` | `V`/`K` variables, reset to `.` every tick |
| `Oevent_list` | list | output events produced this tick |

Mark flags (`gbuffer.h`):
| Flag | Meaning | Used for |
|---|---|---|
| `input` | cell is read by an operator | rendering |
| `output` | cell is written by an operator | rendering (inverted) |
| `haste_input` | "param" input, to the left/above | rendering (cyan) |
| `lock` | cell is consumed as data, so **it will not execute** | semantics + render (dim) |
| `sleep` | cell was just written or moved into, so it skips the rest of this tick | semantics |

Tick algorithm (`orca_run`):
1. Clear marks, clear events.
2. Scan **row-major, top-left to bottom-right**. Skip `.` and cells marked lock or sleep.
3. Dispatch on the glyph. Each operator declares ports with `PORT(dy,dx,flags)`, which marks the cells it uses as input/output and *locks* them so data cells are not run as operators. It then reads with `PEEK` and writes with `POKE`.
4. Scan order matters: an operator can lock cells further right or down before they get their turn. Writes made with `POKE_STUNNED` put the target to sleep for the rest of the tick.

Randomness is a deterministic hash of `(seed, y, x, tick)`, so a run is reproducible for a given seed. My test harness confirms this.

## 3. Operators

Port notation: params to the **left** (haste), inputs to the **right**, output **below**, unless noted otherwise.

| Op | Name | Ports | Behaviour (from `sim.c`) |
|---|---|---|---|
| A | add | a·A·b → below | (a+b) mod 36 |
| B | subtract | a·B·b → below | \|b−a\| |
| C | clock | rate·C·mod → below | (tick/rate) mod mod. Defaults: rate 1, mod 8 |
| D | delay | rate·D·mod → below | `*` when tick mod (rate·mod) = 0 |
| E/N/S/W | movement | — | moves 1 cell. If it hits a wall or a non-empty cell, it becomes `*` |
| F | if | a·F·b → below | `*` if a == b |
| G | generator | x,y,len·G·[len cells] | copies the cells to its right to an offset (x, y+1) |
| H | halt | below | locks the cell below |
| I | increment | step·I·mod, reads and writes below | below = (below+step) mod mod |
| J | jumper | above → below | copies the cell above down, passing through a chain of J's |
| K | konkat | len·K·[names] → below | reads several variables |
| L | lesser | a·L·b → below | min(a,b) |
| M | multiply | a·M·b → below | (a·b) mod 36 |
| O | offset/read | x,y·O → below | reads the cell at (x+1, y) |
| P | push | key,len·P·val → row below | writes val at index key mod len, and locks len cells |
| Q | query | x,y,len·Q → below (right-aligned) | reads len cells at an offset |
| R | random | min·R·max → below | hashed random value in [min,max) |
| T | track | key,len·T·[len cells] → below | reads cell key mod len. **This is ORCA's sequencer step** |
| U | uclid | steps·U·max → below | Euclidean rhythm bang |
| V | variable | name·V·val (write), ·V·name (read) → below | global per tick |
| X | teleport | x,y·X·val | writes val at (x, y+1) |
| Y | yumper | left → right | horizontal J |
| Z | lerp | rate·Z·target, reads and writes below | moves below toward target by rate |

Special glyphs:
| Glyph | Name | Behaviour |
|---|---|---|
| `*` | bang | triggers lowercase and IO neighbours, then erases itself |
| `#` | comment | locks the rest of the line up to the next `#` (max 255 cells) |
| `:` | MIDI note | `:` ch oct note vel len. vel `.` = 127, otherwise `v*8−1`. len counts frames |
| `%` | MIDI mono | same as `:`, but a new note cuts the previous one on that channel |
| `!` | MIDI CC | ch, control, value (0–35 scaled to 0–127) |
| `?` | MIDI pitchbend | ch, msb, lsb |
| `=` | OSC | `=` path-char, count, ints… (C version) |
| `;` | UDP | sends the following ≤16 non-`.` chars as a string |

Notes (C `midi_note_number_of`): uppercase is natural and lowercase is sharp. Octaves start at C. `A`/`B` are the same as `H`/`I`, and letters keep climbing the scale: `J` is C one octave up, `K` is D one octave up, and so on up to `Z`. The JS docs describe the same idea as "`3H` = `4A`" but count from a different reference point. A synth must pick and document one convention.

> Note: the JS version and the wiki differ slightly from C in a few IO glyphs. For example, the wiki lists `=` as "play with built-in synth" (the Uxn version) and `$` as self/command. We need to pick which dialect OSCA follows (see Open Questions).

## 4. Timing (C: `tui_main.c` `ged_do_stuff`)

- 1 frame = **1/16 note**: `secs = 60 / bpm / 4`. Default 120 BPM, which gives 125 ms per frame.
- Spin-wait plus sleep loop with a drift accumulator (`accum_secs`). An optional `--strict-timing` mode reduces jitter.
- Note-offs are scheduled in a "sustained note" list (`Susnote`) that counts down in seconds, independent of frames.
- Optional MIDI beat clock output (24 ppqn), which ticks the frame clock 6× faster.

For a built-in synth this matters: in ORCA the **sequencer clock is coarse (frames)**, while audio needs sample-accurate scheduling.

## 5. Look & feel

### Terminal (C, ncurses), `term_attrs_of_cell`
| Cell class | Style |
|---|---|
| `.` empty | bold black (dark grey dots) |
| uppercase operator | black on **cyan** |
| lowercase, numbers, movement, IO | bold default |
| locked data | dim |
| input port | normal |
| output port | **reverse video** |
| haste/param input | bold **cyan** |
| comment | dim |
| unknown glyph | bold red |
| cursor | reverse bold **yellow** |

HUD = 2 lines under the grid: `WxH  rulerX/rulerY  Nf(frame)  BPM  [activity lamp]` / `x,y  w:h  mode  filename`. Grid rulers every 8×8 cells show `+`. Menus are box-drawn (`┌ ORCA ──┐`).

### Desktop (JS, canvas), the canonical palette (`client.js`)
```
background #000000   f_high #ffffff   f_med #777777   f_low #444444   f_inv #000000
b_high     #eeeeee   b_med  #72dec2   b_low #444444   b_inv #ffb545
```
Style mapping: operator = `f_low` on `b_med` (seafoam block) · haste = `b_med` text · input = `b_high` · output = `f_low` on `b_high` · selection = `f_inv` on `b_inv` (amber) · locked = `f_med` · bang-output = `f_high` on `b_low`.
Tile 10×15 px, font **Input Mono Medium** at 0.75 of tile height, rows get +20% spacing. An empty cursor cell shows `@` (or `~` when paused).

The "Ecosystem" theme standard: 9 colours in an SVG, shared by every Hundred Rabbits app (Orca, Pilot, Left, Dotgrid…). You install a theme by dropping its SVG onto the app.

## 6. Pilot, the existing ORCA synth (summary of `REFERENCE/Pilot`)

- Electron + **Tone.js**, about 900 lines in total. Listens for **UDP on port 49161**, which is ORCA's `;` output target.
- **16 voices** (ch 0–F) with fixed instruments: 0–5 AMSynth, 6–9 FMSynth, A–B MonoSynth, C–F MembraneSynth (drums).
- Command language (string, `;`-separated for chords):
  - Play: `[ch][oct][note][vel?][len?]` → `04C`, `04Cf`
  - Envelope: `0ENV056f` (ADSR as base-36 digits)
  - Oscillator: `1OSCsisq` (osc1/osc2 waveform codes `si tr sq sw` with harmonic variants `2i 4i 8i`)
  - Global FX: `BITf`, `REV8`… 16 effects in a **fixed serial chain**: BIT→DIS→WAH→CHE→FEE→DEL→TRE→REV→PHA→VIB→CHO→STE→EQU→COM→VOL→LIM
  - `bpm140`, `renv`/`rosc`/`refx` (randomise), `reset`
- UI: one row per channel showing waveform/envelope, a row of effect meters, and a command input line. It uses the same Ecosystem theme.

## 7. Implications noted (observations, not decisions)

- The VM is small, pure, dependency-free C99 (`sim.c`, `gbuffer.c`, `field.c`, `vmio.c`). It can be embedded, ported, or bound to another language as-is.
- Everything "audible" in ORCA is the `Oevent_list`. A built-in synth could consume those events directly with no MIDI or UDP hop, keep a Pilot-style UDP interface, or do both.
- The visual identity comes down to: a monospace grid, dot-filled empties, a 9-colour Ecosystem palette, inverted blocks for ports, and a 2-line HUD.
