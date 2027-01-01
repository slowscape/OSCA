# OSCA MIDI patches

Small patches for playing OSCA from a keyboard, a DAW or Orca-c. Each one shows a single idea.

## Setup
1. Connect a MIDI source. On Windows, to send from another program (like Orca-c), create a virtual port with a tool such as loopMIDI.
2. In OSCA, pick it in `Ctrl+D` → **MIDI Input…**.
3. Paste a patch and play. With no MIDI coming in, these patches stay silent. That's expected.

## The `&` reader
`& aspect channel`. The output appears below it.

| aspect | gives | use it for |
|---|---|---|
| `p` (or `.`) | the pitch of the last note held | `O`'s note port |
| `g` | a gate: high while a key is held | `W`'s left or top input |
| `v` | velocity, 0–z | volume, filter cutoff, anything |

Channel `0`–`f` = MIDI channels 1–16 (so `9` = channel 10, the usual drum channel). OSCA is mono: each reader follows the last note held on its channel.

Plugging `&p` into `O` turns `O`'s octave port into a transpose: `.` plays the note you pressed, and `1` plays it an octave up.

---

## 1. Mono synth
The basic voice: pitch → oscillator, gate → envelope, and `M` multiplies them, like a VCA.
```
...&p0&g0..
O2.....W..z
.YYYY.M....
...........
......!....
```
- `&p0` lands on `O`'s note port. `&g0` lands left of `W`, so holding a key holds the envelope.
- `YYYY` carries the oscillator across to `M`.
- `W..z` = sustain at full while the key is held. A bare `W` is a short kick-style hit, so drop the `z` for a pluck, or try `W8hzh` for a slow swell.
- Tweak: `O2` → `O3` (square).

## 2. Velocity → brightness
Same voice, plus a low-pass filter whose cutoff follows how hard you play.
```
...&p0&g0.....
O2.....W..z...
.YYYY.M.......
..............
......J..&v0..
.......K1.8...
..............
.......!......
```
- `&v0` sits right above `K`'s cutoff port.
- The `J` carries the sound down a row. `K` also listens to the cell above it, so right under `M` it would pick up the envelope too.

## 3. Velocity → volume
Velocity into the speaker's level port (the third cell of `!`).
```
...&p0&g0..
O1.....W..z
.YYYY.M....
........&v0
......!....
```

## 4. Echo lead
A square lead with a pluck envelope (`W1a.8`) into a tempo-locked delay.
```
...&p0&g0........
O3.....W1a.8.....
.YYYY.M..........
.................
......J..........
.......X2342hhp..
.................
.......!.........
```
- `X2342hhp` = delay, 3 frames, 4 repeats, half feedback, half mix. Set the tempo with `<` `>`, or let incoming MIDI clock drive it.

## 5. Drum pad (channel 10)
Any note on channel 10 thumps a kick. There's no pitch reader: the drum keeps its own pitch (`O.2G`).
```
&g9......
.W1800...
.........
.J.O.2G..
..M......
.........
..!......
```
- Sustain is `0`, so holding the key doesn't drone. It only re-hits on the next note.
- One drum per channel: copy it for channel `a` (11) with a noise snare, and so on.

## 6. Two channels, two voices
Bass on channel 1 (saw), lead on channel 2 (square, `O31` = one octave up).
```
...&p0&g0......&p1&g1..
O2.....W..z.O31....W..z
.YYYY.M......YYYY.M....
.......................
......!...........!....
```

---

## Sending from Orca-c
In Orca-c, the `:` operator sends notes: `: channel octave note velocity length`. This bangs a C3 on channel 1 every beat:
```
D4......
.:03C...
```
Point Orca-c's MIDI output at the same virtual port OSCA listens on. In Orca-c, turn on **Send MIDI Beat Clock** too, so OSCA follows Orca-c's tempo.
