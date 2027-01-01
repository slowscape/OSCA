# 05 — Grid Model

Status: **core rules decided; operators being defined.** Items marked *open* or **proposal** still need the user's call.

Guiding principle: when in doubt, do what is **most ORCA**. Glitches and unpredictable but *repeatable* behaviour are features to exploit, not bugs to prevent.

## 1. Core idea
OSCA is a modular synth that you build on an ORCA-style grid. **Each letter is a module or an ORCA operator.** Modules connect by sitting next to each other, the same way ORCA operators pass values, so the patch is alive and visibly built rather than wired from a menu.

The key rule, which came out of the first design round: **modules never sit *inside* each other's slots.** A module writes its live signal into its **output cell**, and another module is patched when that output cell *is* one of its ports. (Nesting caused port rows to collide.)

**ORCA's math works on audio too** (decided). A, B, L, M, Z and friends take glyphs *or* live signals. For example, A adds two oscillators (a mix), and M multiplies a signal by an envelope (a VCA).

## 2. Port rules (decided)
| Rule | Detail |
|---|---|
| Ports | **One convention for every synth module** (decided 2026-11-14), to keep the mental load down: **signal inputs on the left** · the letter · **type first** · main dials (pitch, time, rate) · shape dials · **amounts last** (mix, level, cut). ORCA ops keep their own ORCA layouts. See §8 |
| Port kinds | **None the user has to declare.** Any signal can go into any port |
| Port contents | `.` = default value · base-36 glyph `0-9a-z` = fixed value (0–35) · signal cell = modulation |
| Output | The cell **directly below** the letter |
| Connection | A source sits **above** the port it feeds, so its output lands in that port |
| Fan-out / routing | **J** (vertical) and **Y** (horizontal) carry signals **and plain glyphs**, as in ORCA. Every cell of a chain is a tap that neighbours can read. J also "lifts" a source so that two sources can stand side by side. The **copy ops carry signals too**: G, P, Q and T move a signal cell's signal (not its glyph) to their output. V stores one: `aV` with a signal on its right puts it in variable `a`, and `Va` anywhere later in the frame outputs it, a wireless patch cable. Ops that *compute* from a cell (C D F I R U …) still read the signal as a glyph |
| Resolution | base-36 (0–35) for now |
| Case | no meaning yet |
| Polyphony | mono first, poly later |

Consequence: a source's own ports run right along *its* row, so a port can't be fed from directly above if that cell is another module's port. J solves this by pushing one source up a row.

### Worked example (checked by hand against the rules above)
```
O.3....   O (osc): wave = . (sine), oct = 3
~......   O's output
J..S.2.   J carries O down · S (lfo): wave = ., rate = 2, clear of O's port row
~K.~5..   K (filter): in = O (left, via J), type = . (Moog), cutoff = S, res = 5
.~.....   K's output
.!.....   ! reads from above → speaker (pan = . centre)
```
`~` marks a live signal cell. In the app it animates (see §5).

Tapping a stage mid-chain, here the raw oscillator before any filter:
```
O.....    O (osc)
~!....    ! reads O's output from its left → speaker
```

## 3. Sound output: `!` (decided)
- **Only what reaches a `!` is heard.** Unread outputs are silent. *Replaces the earlier "every unread output is audible" rule, and with it H (block).*
- **`!` = speaker.** It reads the cell to its **left or above**, so it can sit anywhere along a chain and pull out a different stage of the same sound.
- **Pan lives on `!`.** The cell to its right is pan: `0` = hard left, `z` = hard right, `.` = centre (the only true centre among 36 glyphs).
- **Every `!` is summed automatically** onto the stereo master bus, so no mixer module is needed. *Replaces the M mixer and P pan proposals.*
- Master bus: stereo sum → *[DC-blocker]* → *[limiter]* → master volume (shown on the HUD) → audio out.
- **Both left and top filled: `!` sums them** (decided).
- **`!` sits on the lowest level** (decided 2026-11-14). Its ports read like any other, but they never lock a cell and never take over a cell another op uses. So in `N.` / `.!` the cell right of N stays N's colour port in the cursor inspector, even though `!` also reads it from below.
- **Plain glyphs are not heard.** A `5` above `!` is not played as a DC offset. Only signal cells reach the speaker (decided).
- **`!` has a level port**, second on its right: `! pan level` (decided). `.` = full level, `0` = silent, `1`–`z` rising toward full. M before `!` still works as a VCA.

### Settings menu (decided)
A menu like Orca-c's main menu (F1 / Ctrl+D). Toggles:
| Setting | Default |
|---|---|
| DC-blocker on master | off |
| Limiter on master | off |
| **Wrapped audio math** (A/B/M on signals wrap like ORCA's mod 36, i.e. foldover distortion) | **off**: audio math is plain float |
| **Signal read by ORCA ops**: *shift* (bipolar signal seen as 0–35, see §4) or *clamp* (negatives read as 0, the rawer "more ORCA" sound) | **shift** |
| **Envelope & LFO time units** (W's A/D/R, S's rate): *seconds* or *frames* (tempo-locked, more ORCA, can get weird) | **seconds** |
| *Idea:* value scale, glyph units ↔ normalised (§4) | glyph units |

## 4. Two time domains
| Domain | Operators | Cells | Runs |
|---|---|---|---|
| **Discrete** (ORCA) | C, D, E, F, G, H, I, P, Q, R, T, U, V (and bangs `*`) | Real glyphs written into cells, which are grid state | once per frame (BPM, 1 frame = 1/16 note, like ORCA) |
| **Signal** (synth) | O, S, K, W, N, X, `!` | Live signal cells. The glyph shown is display-only | every audio sample (or audio block) |
| **Both** | A, B, L, M, Z | On glyphs: exactly ORCA (base-36, mod 36). On signals: float math | frame or sample, depending on input |

A discrete value entering a signal port is read once per frame. The engine compiles the grid into a DSP graph whenever the grid changes, and the audio thread runs that graph.

**Decided:**
- **Some operators break the port rules, as in ORCA.** ORCA ops keep their left-hand params (e.g. `rate C mod`).
- **No port smoothing for now.**
- **Write collisions are allowed to glitch.**
  - To make the glitch *repeatable and playable*: follow ORCA's scan order (last writer wins). A discrete glyph written into a module's output cell replaces that signal **for that frame**, giving a rhythmic dropout or stutter.
- **W (envelope) has no gate port (decided 2026-11-15).** Like an ORCA op, it fires on a **bang `*` to its left or above it**, and then runs attack → decay → release on its own. A **signal** there (e.g. `&g1`) holds it while above 0.5, which runs the full ADSR. Plain glyphs left of or above W do nothing. The top input sits on the lowest level, like `!`'s, so it never takes over another op's port.
- **D and U into audio (decided 2026-11-15).** A cell D or U writes is a gate when an audio port reads it: the bang `*` = `z` (35) and `.` = 0 (not the port's default). So `D` into M's input gates an oscillator on the beat.
- **Math on audio:**
  - A = sum (mix, or adding an offset to a signal).
  - B = **plain subtraction** `a − b` on audio (decided). On glyphs it stays ORCA's `|b−a|`.
  - M = product (**VCA** with an envelope, **ring mod** with another O, tremolo with S).
  - L = min (a **hard clipper** when one input is a constant).
  - Z = slew (smooths a signal toward its input, like glide or lag).

**Simmering (watch list):**
- **Zipper noise and clicks.** Frame-rate value jumps into audio ports may click. If it becomes a problem, add slew smoothing. Z on audio already gives the user a manual way to do this.
- **ORCA ops reading signals.** F (if) comparing two float signals will almost never be equal. R, I, V, G, T and others on signals are undefined so far. Let it glitch, but watch.

### Value scale: **Option 1, glyph units** (decided 2026-11-14, to try)
Every value is a number on ORCA's 0–35 line. A signal is a glyph that moves fast. Details are under option 1 below.
- **Negative signals (decided):** **shift at the read.** Audio stays bipolar inside the synth. Only when a discrete ORCA op reads a signal does it see `value + 17.5`, rounded and clamped to 0–35, so a sine reads `0 … h … z`. Glyphs and one-sided sources (W, MIDI pitch, gate and velocity) are read unshifted.
  - **Module dials shift too (2026-11-18).** A bipolar signal in a module's *dial* port (cutoff, res, rate, times, pan, level, mix…) reads `value + 17.5`, so an LFO sweeps the whole dial around its middle (`h`). Before, an LFO on K's cutoff only reached 20–580 Hz and sounded like a volume knob. **Audio and gate inputs are not shifted:** K/X/`!` audio inputs, the math ops, W's bang inputs, and O's fm (which bends both ways). The "clamp" signal-read setting turns this off along with the ORCA-op shift.
  - **Settings toggle:** *clamp* instead, where negatives read as 0, for a rawer, more ORCA-like result (§3).
  - Rejected: shifting at the source. It breaks audio math: A of two oscillators would centre on 35, M with W would pump the offset (thumps), and filters and B pull the centre back to 0 anyway.
- **Kept as an idea:** option 2 (normalised) may come back later, possibly as a settings-menu toggle.

The background and all three options considered are kept below.

### Background: one value scale for everything
"Any signal into any port", and now **math across glyphs and audio**, needs one shared scale. The conflicts:
- **Ranges.** Glyphs are 0–35. Audio swings bipolar. MIDI pitch spans many octaves.
- **Note letters aren't values.** `C` as a note means the note C, but as a value it's 12.
- **Mixed math.** What does `A` of a glyph `5` and an audio signal produce? An offset of how much?

**Options considered** (1 chosen):

**1. Glyph units.** Every value, glyph or signal, is a number on ORCA's 0–35 line. Most ORCA.
- A signal is just a glyph that moves fast. O, N and S swing ±17.5 around 0 (half of `z`). W rises 0 → 35.
- `5` + a signal adds 5 units, exactly as `5` + a glyph does. An S fed (through A) into O's note port sweeps notes the same way typed glyphs do.
- M on signals is `a×b/35`, so `z` = unity gain and `h` ≈ half.
- `!` treats ±17.5 as full scale. Wrapped audio math becomes plain mod 36.
- Cost: signals go negative, which ORCA never does. ORCA ops reading a negative need a rule (clamp to 0, or wrap).

**2. Normalised 0–1.** Signals live in −1…+1, like most synth code. A glyph `n` counts as `n/35` when it meets a signal.
- `5` + a signal is a small offset (0.14). M with W is a natural VCA.
- Each port converts back: a note port reads a signal as ×35 semitones, and a cutoff port maps 0–1 exponentially to Hz.
- Cost: a glyph means one thing next to another glyph and something else next to a signal.

**3. Port-relative (no shared scale).** A glyph sets a port's base value. A signal entering a port wobbles around that base by a fixed, per-port depth (e.g. note ±1 octave, cutoff the full range).
- Most forgiving: anything into anything sounds reasonable.
- Cost: least uniform. Depth is hidden per-port knowledge, shown only in the inspector bar, and math ops still need option 1 or 2 underneath.

## 5. Look & animation (decided)
- Signal cells show an **ASCII wave, one glyph at a time**, picked by instantaneous level.
- **The glyph set depends on the source's wave type** (decided 2026-11-14), so you can tell the waveform at a glance. Plain ASCII only, avoiding ORCA's meaningful glyphs (`*` `#`).

| Source | Glyphs | Reads like |
|---|---|---|
| sine, and the default for anything without a wave type (K, X, A, M, W) | ``` _ , . - ' ` ``` by level (the backtick is the top) | a smooth swell |
| triangle | `_` bottom · `/` rising · `^` top · `\` falling | straight slopes `/^\_` |
| saw | `/` while rising · `\|` on the reset drop | `/\|/\|` |
| square | `_` low · `"` high, nothing in between | hard switching `_"_"` |
| S sample & hold (`4`) | its current value as a **base-36 glyph** (`0`–`z`, read shifted as in §4) | the LFO "types" its value, as ORCA ops do |
| N noise | a random pick from ``` , . : ; ' ` ``` on every redraw | static |

- **J/Y cells keep their source's set**, because they carry the signal unchanged. Any module that processes a signal (K, X, A, B, L, M, Z) shows the default set, because the waveform is no longer pure.
- The **MIDI reader shows a bang `*`** when a note arrives.
- Everything else follows ORCA (see [01_ORCA_REFERENCE.md](01_ORCA_REFERENCE.md) §5).

### Cursor inspector bar (decided)
**One row, full window width, at the bottom. Short, minimal and ORCA-like: names, not sentences.** It describes whatever cell the cursor is on and updates on every cursor move.
- **Precedent:** Orca-c's HUD only shows size, frame, BPM, cursor position and mode. Orca-js shows the *port name* under the cursor (`cursor.inspect()` in `REFERENCE/Orca-js/desktop/sources/scripts/cursor.js`), or `locked`/`empty`.

| Cursor on | Bar shows |
|---|---|
| a module letter | `filter: in cut res type` |
| one of its ports | `filter.cut ← lfo` · `filter.res 5` |
| a port that is `.` | `filter.type . moog` |
| an output cell | `filter out → mul.a` |
| a speaker | `speaker ← filter · pan .` |
| a J/Y chain cell | `jump ← osc` |
| a MIDI reader | `midi 1 pitch 4C` |
| an ORCA op | `track: key len` |
| empty / locked / comment | `empty` / `locked` / `comment` |

## 6. MIDI (decided)
### MIDI = readers of global state (decided)
Incoming MIDI is **global state**, like ORCA's `V` variables. It is not a source that has to be routed. The MIDI operator is a **reader**: place as many as you want, each one directly above the port it feeds.

**Ports:** `&[aspect][channel]` (aspect is the type, so it comes first).
| Aspect glyph | Outputs below |
|---|---|
| `.` or `p` | **pitch**: note and octave together |
| `g` | **gate**: on while the note is held |
| `v` | **velocity** |

No CC or pitch-bend aspects. The reader shows a bang `*` when a note arrives on its channel.

```
....&p1     MIDI reader: pitch, channel 1
.O..~..     O: wave = ., oct = . (no transpose), note = MIDI pitch
........
..&g1...    another reader: gate, channel 1
..~W....    W: MIDI gate on its left holds it
```

- MIDI pitch landing in K's cutoff gives filter key-tracking.
- Mono for now: the reader follows the last note held on its channel.
- The app also works **without MIDI**, sequenced by C/T/D/U.
- **No OSC (decided 2026-11-14).** MIDI is the only input. If OSC ever comes back, the natural shape is an `=` reader op mirroring Orca-c's `=` sender, which sends `/<glyph>` plus integers.
- **Clock (decided):** incoming **MIDI clock takes over when present**. Otherwise the app runs on its internal BPM. Orca-c can send MIDI beat clock (0xF8): 24 per quarter note, so 6 ticks = 1 frame.

## 7. Pitch (decided)
- **O's octave port defaults to 5, middle C** (2026-11-18; was 3). ORCA numbers octaves from MIDI note 0, like Orca-c's `:` (`12 × octave + note`), so `O5C` = MIDI 60 = middle C (called C4 in most DAWs).
- **O takes `[wave][oct][note]` ports** (wave first, as O's type). Note letters follow ORCA's note letters: uppercase natural, lowercase sharp (`c` = C#), letters above B continuing up the scale.
- **MIDI pitch into O's note port:** O's octave port becomes a **transpose**. `.` means no transpose, and digits shift upward only. This follows ORCA: no negatives, no centre values.

## 8. Alphabet (decided 2026-11-14 unless marked)
ORCA ops that are kept behave exactly as in Orca-c on glyphs (see [01_ORCA_REFERENCE.md](01_ORCA_REFERENCE.md) §3). ORCA ops replaced by synth modules: **K (konkat), N (north), O (read), S (south), W (west), X (write)**. **E (east) is ORCA again** and W is the envelope (swapped 2026-11-15). **H, P and Q stay ORCA** (decided 2026-11-14). They're not expected to be used much, but they're the first letters to reconsider if a new module needs one.

**Port convention for synth modules** (decided 2026-11-14): `inputs OP type dials… amounts…`.
```
O wave oct note fm shape    (no audio input; shape added last, 2026-11-23)
S wave rate shape
N color
W atk dec sus rel           (fires on a bang left or above; no gate port)
in K type cut res           (in: left and/or top, summed like ! — 2026-12-04)
in X type time size fb mix cut   (same)
& aspect chan
in ! pan level              (also reads from above)
```

| Glyph | ORCA meaning | OSCA meaning | Ports → defaults | Output | Status |
|---|---|---|---|---|---|
| A | add | **add** (ORCA) · on audio: mix / offset | ORCA: a (left), b | below | decided |
| B | subtract | **subtract** (ORCA `\|b−a\|`) · on audio: plain `a − b` | ORCA: a (left), b | below | decided |
| C | clock | **clock** (ORCA) | ORCA: rate (left), mod | below | decided |
| D | delay | **delay bang** (ORCA) | ORCA: rate (left), mod | below | decided |
| E | east | **east** (ORCA movement) | — | — | decided 2026-11-15 |
| F | if | **if** (ORCA) | ORCA: a (left), b | below | decided |
| G | generator | **generator** (ORCA) | ORCA: x, y, len (left), values | offset | decided |
| H | halt | **halt** (ORCA) | ORCA: (below) | — | decided; spare |
| I | increment | **increment** (ORCA) | ORCA: step (left), mod | below | decided |
| J | jumper | **vertical carrier** (signals + glyphs) | (above) | below | decided |
| K | konkat | **filter** | **in (left and/or top, summed)** · type (`.` = Moog) · cutoff · res | below | decided |
| L | lesser | **lesser** (ORCA) · on audio: clipper | ORCA: a (left), b | below | decided |
| M | multiply | **multiply** (ORCA) · on audio: **VCA**, ring mod | ORCA: a (left), b | below | decided |
| N | north | **noise** | color (`.` = white) | below | decided |
| O | read | **oscillator** | wave (`.` = sine) · oct (`.` = 5, middle C) · note · fm · shape (`0` /\|, `h` /\, `z` \|\; square = pulse width) | below | decided |
| P | push | **push** (ORCA) | ORCA: key, len (left), val | below | decided; spare |
| Q | query | **query** (ORCA) | ORCA: x, y, len (left) | below | decided; spare |
| R | random | **random** (ORCA) | ORCA: min (left), max | below | decided |
| S | south | **LFO** | wave (`.` = sine) · rate | below | decided |
| T | track | **track sequencer** (ORCA) | ORCA: key, len (left), values | below | decided |
| U | uclid | **euclid bang** (ORCA) | ORCA: steps (left), max | below | decided |
| V | variable | **variable** (ORCA) | ORCA: write (left), read | below | decided |
| W | west | **envelope (ADSR)** | **bang (left or top)** · attack · decay · sustain · release | below | decided 2026-11-15 |
| X | write | **effects** | **in (left and/or top, summed)** · type (`.` = reverb) · time (tempo-locked) · size · feedback · mix · cut (lowpass on X's output, `.` = open) | below | decided |
| Y | yumper | **horizontal carrier** (signals + glyphs) | (left) | right | decided |
| Z | lerp | **lerp** (ORCA) · on audio: **slew** | ORCA: rate (left), target | below | decided |
| & | — | **MIDI reader** | aspect (`.`/`p` pitch, `g` gate, `v` velocity) · channel | below | decided |
| ! | MIDI CC | **speaker** | reads **left and/or top** (summed) · pan (`.` = centre) · level (`.` = full) | master bus | decided |
| `*` `#` | bang, comment | as ORCA | | | decided |

No letters are free. **Spare ORCA ops, the first candidates when a new module needs a letter: H, P, Q.**

### Mixing with A (checked by hand)
ORCA's math ops take one input on the **left** and one on the right (`a A b`). Both are fed from above, with J lifting one source so the two don't collide:
```
O.3....   O1, oct 3
~......   O1's output
J.O.4..   J carries O1 down · O2, oct 4
~A~....   A: a = O1, b = O2 → sum (mix)
.~.....   A's output
.!.....   speaker
```
A VCA is the same shape with **M**, an O on one side and a W on the other.

### Wave tables (decided)
| Glyph | O wave | S (LFO) wave |
|---|---|---|
| `.` / `0` | sine | sine |
| `1` | triangle | triangle |
| `2` | saw | saw |
| `3` | square | square |
| `4` | — | random (sample & hold) |

- O's `fm` port takes any signal, including another O, as audio-rate frequency modulation. Depth comes from putting the modulator through **M** first.

### Noise colours (decided)
| Glyph | N |
|---|---|
| `.` / `0` | white (Soundpipe `noise`) |
| `1` | pink (`pinknoise`) |
| `2` | brown (`brown`) |

### Filter type table (K's type port, decided)
Layout: `in K cutoff res type`.
| Glyph | Filter | Source |
|---|---|---|
| `.` / `0` | **Moog ladder** low-pass | Soundpipe `moogladder` |
| `1` | low-pass (SVF) | ours |
| `2` | high-pass (SVF) | ours |
| `3` | band-pass (SVF) | ours |
| `4` | notch (SVF) | ours |
| `5` | Korg-35 / MS-20 low-pass | Soundpipe `wpkorg35` |

### Effects (X)
Ports, decided: **input on the left**, like ORCA's math ops, then five ports on the right:
```
in X type time size feedback mix
```
- **time is tempo-locked.** It counts in frames (1 frame = 1/16 note), like ORCA's own rates.
- **feedback** feeds the effect's output back into its input.
- **mix** is dry/wet: `.` = fully wet (default), `0` = dry.

**Rule (decided):** **time = the repeat time**, locked to the clock. **size = how long it lasts, or how many repeats.**

| Glyph | Effect | Source | time | size |
|---|---|---|---|---|
| `.` / `0` | **reverb** | Soundpipe `zitarev` or `revsc` | pre-delay | tail length |
| `1` | **phaser** | Soundpipe `phaser` | sweep period | sweep depth (how far it travels) |
| `2` | **delay** | Soundpipe `vdelay` | time between repeats | **number of repeats** (hard stop after n) |
| `3` | **wavefolder** | Soundpipe `fold` | (unused) | fold amount |
| `4` | **comb** | Soundpipe `comb` | comb delay (sets the pitch) | ring length |

- **Delay: size vs feedback.** size counts the repeats (`3` = three echoes, then silence), and feedback sets how loud each repeat is relative to the last (decided 2026-11-14).
- Phaser and wavefolder have no "repeats", so size reads as amount.
