# OSCA

OSCA is a synthesizer you play by typing letters on a grid, right in your terminal.

It's built on [ORCA](https://github.com/hundredrabbits/Orca), the wonderful livecoding sequencer by Hundred Rabbits. ORCA makes patterns and sends them to other instruments. OSCA keeps the patterns and adds the instrument, so the same grid that writes the music also makes the sound. The code is a fork of [Orca-c](https://github.com/hundredrabbits/Orca-c), the terminal version of ORCA.

## Download

**Windows:** get [OSCA-windows.zip](https://github.com/slowscape/OSCA/releases/latest/download/OSCA-windows.zip), unzip it and run `osca.exe`. There's nothing to install. On Linux, [build it](#build) yourself.

## How it works

Think of a modular synth, where you plug boxes into each other with cables. Here each box is a letter, and you connect two of them by putting them next to each other.

- Sound comes out of the **bottom** of a letter.
- Most letters listen to the cell on their **left**.
- The characters to the **right** of a letter are its knobs. They go from `0` to `9`, then `a` to `z`. A `.` means "use the default".
- You only hear what reaches a `!`, the speaker.

The smallest patch is a tone going into a speaker:

```
O
.
!
```

These letters make or shape sound:

| Letter | What it is | What it does |
|---|---|---|
| `O` | Oscillator | Makes a tone. Pick a wave, an octave and a note. |
| `N` | Noise | Makes hiss, good for drums and wind. |
| `W` | Envelope | Shapes a sound over time, like a drum hit or a slow swell. A bang (`*`) sets it off. |
| `S` | LFO | Slowly moves another knob for you. |
| `K` | Filter | Makes a sound darker, thinner or squelchier. |
| `X` | Effect | Reverb, delay, phaser, fold or comb. |
| `M` | Multiply | Turns one signal up and down with another. |
| `A` | Add | Mixes two signals. |
| `&` | MIDI in | Plays your patch from a keyboard. |
| `!` | Speaker | Sends the sound to your ears. |

The other letters are ORCA's own. They count, loop, pick random values and fire bangs. Press `?` in the app to see the controls.

## Try this patch

A melody through a delay, a drum and a few other moving parts. Copy the block, open OSCA in a window at least 70 columns wide, and paste it in. It's **loud**, so turn your volume down first.

```
3Vz...................................................................
4V4...............8C..................................................
....................8Tdddfghhd........................................
..................O.3.................................................
..............................................D2.....D4...............
..................J......dC....................W1808..................
......................3C9..4T6agj....................W1a00............
..................J............................J.O02G.................
...................Y.AzJ3U..J...................M..V4.................
......................A...W3.....................2M...................
.......................Y.M......................!.....................
..........................X2bzz6......................................
............................V3......................3U5.............D.
..........................!...........................W01.............
...........................................H.........B.............1r3
...........................................ZA5.....1V.J...............
....................................................2V.........O....J.
...................................................................V..
...............................................................J..Z...
................................................................!.....
```

It's also saved as [examples/generative_jam.osca](examples/generative_jam.osca). There are more sounds and songs in [examples/PATCHES.md](examples/PATCHES.md), and MIDI ones in [examples/MIDI_PATCHES.md](examples/MIDI_PATCHES.md).

## Keys

| Key | Action |
|---|---|
| `Space` | Play or stop |
| `?` | Controls |
| `Ctrl+D` | Menu (tempo, settings) |
| `Ctrl+O` | Open a file |
| `Ctrl+W` | Record to a WAV file |
| `Ctrl+Q` | Quit |

## Build

Build on Linux, or on Windows inside WSL. On Ubuntu:

```
sudo apt install build-essential libncurses-dev libasound2-dev mingw-w64
make linux      # build/linux/osca
make windows    # build/windows/osca.exe
```

Then run it with a patch:

```
build/linux/osca examples/generative_jam.osca
```

macOS hasn't been tried yet. Design notes are in [docs](docs).

## Thanks

To [Hundred Rabbits](https://100r.co) for ORCA, and to the authors of Orca-c, [Soundpipe](https://github.com/PaulBatchelor/Soundpipe), [miniaudio](https://github.com/mackron/miniaudio), [PortMidi](https://github.com/PortMidi/portmidi) and [PDCurses](https://github.com/wmcbrine/PDCurses). Orca-c's MIT licence is in [thirdparty/ORCA-C-LICENSE.md](thirdparty/ORCA-C-LICENSE.md), and the other libraries' licences are in their own folders in [thirdparty](thirdparty).
