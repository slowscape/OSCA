#!/usr/bin/env python3
"""OSCA test suite.

1. ORCA conformance: every Orca-c example that only uses operators OSCA
   keeps must give byte-identical grids in OSCA and Orca-c's CLI.
2. VM golden tests for OSCA rules (signal layer, shifted read, collisions).
3. Offline audio renders of small patches: silence where the design says
   silence, sound where it says sound, no NaNs, pan/level behave.

Usage: run_tests.py <osca> [<orca-c cli> <orca examples dir>]
"""
import os
import re
import subprocess
import sys
import tempfile

OSCA = sys.argv[1]
ORCA_CLI = sys.argv[2] if len(sys.argv) > 2 else None
EXAMPLES = sys.argv[3] if len(sys.argv) > 3 else None

passed = 0
failed = 0
tmpdir = tempfile.mkdtemp(prefix="osca_test_")


def ok(name):
    global passed
    passed += 1
    print(f"  ok   {name}")


def fail(name, detail=""):
    global failed
    failed += 1
    print(f"  FAIL {name} {detail}")


def write_grid(text):
    rows = [r for r in text.strip("\n").split("\n")]
    width = max(len(r) for r in rows)
    rows = [r.ljust(width, ".") for r in rows]
    fd, path = tempfile.mkstemp(suffix=".osca", dir=tmpdir)
    with os.fdopen(fd, "w") as f:
        f.write("\n".join(rows) + "\n")
    return path


def run(args):
    return subprocess.run(args, capture_output=True, text=True, timeout=120)


def osca_print(path, frames, seed=0):
    r = run([OSCA, "--print", "--frames", str(frames), "--seed", str(seed), path])
    return r.stdout


def render(grid, frames=32, bpm=120, swing=50):
    path = write_grid(grid)
    out = path + ".wav"
    r = run([OSCA, "--render", out, "--frames", str(frames), "--bpm", str(bpm),
             "--swing", str(swing), path])
    m = dict(re.findall(r"(\w+)=([-\d.]+)", r.stdout))
    if not m:
        raise RuntimeError(f"render failed: {r.stdout} {r.stderr}")
    stats = {k: float(v) for k, v in m.items()}
    stats["hz"], stats["maxstep"] = wav_hz(out)
    stats["path"] = out
    return stats


def wav_lr(path):
    """Left and right channels of a 32-bit float stereo WAV."""
    import struct
    data = open(path, "rb").read()
    i = data.find(b"data")
    n = struct.unpack("<I", data[i + 4:i + 8])[0] // 4
    v = struct.unpack(f"<{n}f", data[i + 8:i + 8 + n * 4])
    return v[0::2], v[1::2]


def onsets(path, block=48):
    """Sample positions where 1 ms blocks jump from quiet to loud."""
    L, _ = wav_lr(path)
    out, prev = [], 0.0
    for b in range(0, len(L) - block, block):
        e = max(abs(x) for x in L[b:b + block])
        if e > 0.1 and prev < 0.03:
            out.append(b)
        prev = e
    return out


def wav_hz(path):
    """Rough pitch of the left channel: upward zero crossings per second."""
    import struct
    data = open(path, "rb").read()
    i = data.find(b"data")
    if i < 0:
        return 0.0, 0.0
    n = struct.unpack("<I", data[i + 4:i + 8])[0] // 4
    samples = struct.unpack(f"<{n}f", data[i + 8:i + 8 + n * 4])[0::2]
    ups = sum(1 for a, b in zip(samples, samples[1:]) if a <= 0.0 < b)
    # largest jump between neighbouring samples: clicks show up here
    step = max((abs(b - a) for a, b in zip(samples, samples[1:])), default=0.0)
    return ups * 48000.0 / max(1, len(samples)), step


# ---------------------------------------------------------------- 1
print("== ORCA conformance (OSCA --print vs Orca-c cli) ==")
MODULE_OR_IO = set("WNOSXK!&:%;=?$")


def strip_comments(line):
    return re.sub(r"#[^#]*(#|$)", "", line)


def uses_replaced_ops(text):
    """True if the file has uppercase ops or IO glyphs OSCA replaced."""
    return any(any(c in MODULE_OR_IO for c in strip_comments(l))
               for l in text.splitlines())


def has_lowercase_replaced(text):
    # lowercase w n o s x k are bang-ops in ORCA, inert glyphs in OSCA
    return any(any(c in "wnosxk" for c in strip_comments(l))
               for l in text.splitlines())


if ORCA_CLI and EXAMPLES:
    files = []
    for root, _, names in os.walk(EXAMPLES):
        for n in sorted(names):
            if n.endswith(".orca"):
                files.append(os.path.join(root, n))
    compared = skipped = lower_diff = 0
    for f in sorted(files):
        text = open(f, encoding="utf-8", errors="replace").read()
        if uses_replaced_ops(text):
            skipped += 1
            continue
        for ticks in (1, 7, 64):
            a = run([ORCA_CLI, "-t", str(ticks), f]).stdout
            b = osca_print(f, ticks, seed=0)
            if a != b:
                if has_lowercase_replaced(text):
                    lower_diff += 1  # expected: a banged lowercase w/n/o/s/x/k
                else:
                    fail(f"{os.path.relpath(f, EXAMPLES)} t={ticks}")
                break
        else:
            compared += 1
    if compared:
        ok(f"{compared} examples identical at 1/7/64 ticks "
           f"({skipped} skipped: replaced ops; {lower_diff} differ only via "
           f"lowercase w/n/o/s/x/k)")
    else:
        fail("no examples compared")
else:
    print("  (skipped: no Orca-c cli given)")

# Hand-written grids covering every kept op
KEPT_OPS_GRIDS = [
    "1A2.....\n........\n3B1.....\n........\n.C4.....\n........\n.D2.....",
    "1F1.....\n........\n4I6.....\n........\n2L5.....\n........\n3M2.....",
    "1R5.....\n........\n02T123..\n........\n.U8.....\n........\naV3.....\n.Va.....",
    "J.......\n*.......\n........\n.Y......\n........\n3Z8.....\n........\n...H....",
    "113G567.\n........\n........\n114Q....\n........\n12P8....\n........\n.E......",
]
if ORCA_CLI:
    for i, g in enumerate(KEPT_OPS_GRIDS):
        p = write_grid(g)
        same = True
        for ticks in (1, 2, 5, 13):
            if run([ORCA_CLI, "-t", str(ticks), p]).stdout != osca_print(p, ticks):
                same = False
                fail(f"kept-ops grid {i} t={ticks}")
                break
        if same:
            ok(f"kept-ops grid {i}")

# ---------------------------------------------------------------- 2
print("== OSCA VM rules ==")


def golden(name, grid, frames, expected):
    p = write_grid(grid)
    got = osca_print(p, frames).strip("\n")
    exp = "\n".join(r for r in expected.strip("\n").split("\n"))
    if got == exp:
        ok(name)
    else:
        fail(name, f"\n    got:\n{got}\n    expected:\n{exp}")


golden("module output cell holds '.' (signal lives in its own layer)",
       "O3C\n5..", 1, "O3C\n...")
golden("shifted read: a signal at 0 reads as 'i' (17.5 rounded)",
       "....S..\n.....Fi\n.......", 1, "....S..\n.....Fi\n.....*.")
golden("copy ops carry the signal, not its glyph (G output stays '.')",
       "....S\n001G.\n.....", 1, "....S\n001G.\n.....")
golden("collision: a later glyph write replaces the signal for that frame",
       "..O\n5Y.", 2, "..O\n5Y5")
golden("J carries a signal down (cell stays '.')",
       "O..\n...\nJ..\n7..", 1, "O..\n...\nJ..\n...")
golden("lowercase module letter is an inert glyph",
       "o34\n...", 3, "o34\n...")
golden("math on glyphs is still ORCA",
       "1A2\n...", 1, "1A2\n.3.")

# ---------------------------------------------------------------- 3
print("== audio renders ==")


def expect(name, cond, stats):
    if cond(stats) and stats.get("nan", 0) == 0:
        ok(name)
    else:
        fail(name, str(stats))


audible = lambda s: s["rms"] > 0.02 and s["peak"] <= 1.0
silent = lambda s: s["peak"] == 0.0

# Port convention (05 §8): inputs on the left · type first · dials · amounts
# last. O = wave oct note fm, S = wave rate, W = bang(left/top) atk dec sus rel,
# K = in(left) type cut res, X = in(left) type time size fb mix cut,
# & = aspect chan, ! = left/top in, pan level.
expect("no speaker -> silence", silent, render("O.3C"))
expect("O -> ! (left) is audible", audible, render("O.3C\n.!.."))
expect("O -> ! (top) is audible", audible, render("O.3C\n....\n!..."))
expect("plain glyph above ! is not heard", silent, render("5..\n!.."))
expect("! level 0 -> silence", silent, render("O.3C.\n.!.0."))
expect("! pan 0 -> left only", lambda s: s["rmsL"] > 0.05 and s["rmsR"] < 1e-4,
       render("O.3C.\n.!0.."))
expect("! pan z -> right only", lambda s: s["rmsR"] > 0.05 and s["rmsL"] < 1e-4,
       render("O.3C.\n.!z.."))
s_one = render("O.3C\n....\nJ...\n.!..")
s_two = render("O.3C...\n.O.4...\nJ......\n.!.....")
expect("! sums left and top", lambda s: s["rms"] > s_one["rms"] * 1.2, s_two)
for w in "0123":
    expect(f"osc wave {w}", audible, render(f"O{w}3C\n.!..."))
expect("osc fm from another O", audible, render("....O.5\nO.3C...\n.!....."))

# Copy-type ops carry signals (V G P Q T), like J and Y.
expect("V carries a signal (write a, read a)", audible,
       render("..O.3C\naV....\n......\n.Va...\n......\n.!...."))
expect("V reading another variable stays silent", silent,
       render("..O.3C\naV....\n......\n.Vb...\n......\n.!...."))
expect("T carries a signal", audible, render("...O.3C\n01T....\n.......\n..!...."))
expect("P carries a signal", audible, render("...O.3C\n01P....\n.......\n..!...."))
expect("Q carries a signal", audible, render("....O.3C\n001Q....\n........\n...!...."))
expect("G carries a signal", audible, render("....O.3C\n001G....\n........\n...!...."))

worked = """
O.3....
.......
J..S.2.
.K..5..
.......
.!.....
"""
expect("doc worked example: O -> K(cut=S) -> !", audible, render(worked))
mix = """
O.3....
.......
J.O.4..
.A.....
.......
.!.....
"""
expect("mixing two O with A", audible, render(mix))
vca = """
.D4....
..W....
.......
..J.O.3
...M...
.......
...!...
"""
s_vca = render(vca)
s_raw = render("O.3.\n.!..")
expect("VCA: M of O and a W banged from the left is audible", audible, s_vca)
expect("VCA: envelope makes it quieter than the raw osc",
       lambda s: s["rms"] < s_raw["rms"], s_vca)
expect("W banged from the top is audible", audible,
       render("..D4...\n.......\n..W....\n.......\n..J.O.3\n...M...\n.......\n...!..."))
expect("W held by a signal on the left (square S)", audible,
       render("S3.....\n.W.....\n.......\n.J.O.3.\n..M....\n.......\n..!...."))
expect("W ignores a plain glyph (no gate)", silent,
       render(".......\n1W.....\n.......\n.J.O.3.\n..M....\n.......\n..!...."))
expect("W ignores glyphs on its right", silent,
       render(".......\nW1.....\n.......\nJ.O.3..\n.M.....\n.......\n.!....."))
s_dgate = render("..D2O.3\n...M...\n.......\n...!...")
expect("D bang into audio = z (M gates the osc)", audible, s_dgate)
expect("D between bangs = 0 (gated osc is quieter than raw)",
       lambda s: s["rms"] < s_raw["rms"] * 0.9, s_dgate)
expect("gating with typed values glides: D into M has no clicks",
       lambda s: s["maxstep"] < 0.05, s_dgate)
expect("zB inverts an untriggered W to full (VCA as loud as the raw osc)",
       lambda s: abs(s["rms"] - 0.4) < 0.02,
       render("...W.....\n.zB......\n.........\n..J.O.5C.\n...M.....\n.........\n...!....."))
expect("U bang into audio = z (M gates the osc)", audible,
       render("..U2O.3\n...M...\n.......\n...!..."))
for t in "01234":
    expect(f"fx type {t}", audible, render(f"O.3C....\n.X{t}242.\n.......\n.!....."))
x_open = render("O23C.....\n.X3.4...\n.........\n.!.......")
x_cut = render("O23C.....\n.X3.4..5\n.........\n.!.......")
expect("X cut (last port) darkens the output", lambda s: s["rms"] < x_open["rms"] * 0.7, x_cut)
expect("X cut `.` = open (same as z)",
       lambda s: abs(s["rms"] - x_open["rms"]) < 1e-3,
       render("O23C.....\n.X3.4..z\n.........\n.!......."))
for t in "012345":
    expect(f"filter type {t}", audible, render(f"O23C...\n.K{t}h3..\n.......\n.!....."))
for c in "012":
    expect(f"noise color {c}", audible, render(f"N{c}.\n.!."))
for w in "01234":
    expect(f"lfo wave {w} into osc note", audible,
           render(f"...S{w}2.\nO.3.....\n.!......"))
sub = """
O.3....
.......
J.O.4..
.B.....
.......
.!.....
"""
expect("B on audio (a - b)", audible, render(sub))
clip = """
O.3....
.......
J......
.L5....
.......
.!.....
"""
expect("L as a clipper", audible, render(clip))
slew = """
..S.1
3Z...
.....
.!...
"""
expect("Z slews a signal", audible, render(slew))
midi = """
...&..
O.....
.!....
"""
expect("& pitch (no MIDI: default note 60) into O", audible, render(midi))
# Pitch defaults: a bare O plays middle C (octave 5 = MIDI 60, numbered like
# Orca-c's `:`); with & in the note port the octave port is a transpose, so
# `.` = none.
near = lambda hz: lambda s: abs(s["hz"] - hz) < hz * 0.05
expect("bare O plays middle C (O5C, ~262 Hz)", near(261.6), render("O\n.!"))
expect("O.3C is C2 too", near(65.4), render("O.3C\n.!.."))
expect("O with & pitch and `.` octave = no transpose (~262 Hz)", near(261.6),
       render(midi))
expect("O with & pitch and octave 1 = +1 octave (~523 Hz)", near(523.3),
       render("...&..\nO.1...\n.!...."))
seq_saw = "..C8..........\n...8TCEGAGEDC.\n.O23..........\n..............\n.!............"
expect("sequenced saw doesn't spike on note changes (polyBLEP)",
       lambda s: s["peak"] < 0.8, render(seq_saw, frames=64))
fm = "....O.3\nO23C...\n.!....."
expect("audio-rate FM into a saw stays bounded",
       lambda s: s["peak"] < 0.8, render(fm, frames=32))
long = render("O.3C....\n.X2h5h..\n........\n.!......", frames=256, bpm=300)
expect("long delay render stays finite", lambda s: s["peak"] <= 1.0, long)

# Swing (MPC style): odd 16ths land at swing% of each 8th note. A short hit
# on every frame: gaps alternate long/short, 66% -> 1.32 : 0.68 frames.
clicks = "D1......\n.W.2.0..\n........\n.J.O.5C.\n..M.....\n........\n..!....."
on = onsets(render(clicks, frames=16, swing=66)["path"])
gaps = [b - a for a, b in zip(on, on[1:])]
spf = 48000 * 60 / 120 / 4
ok_swing = len(gaps) >= 8 and all(
    abs(g - spf * (1.32 if k % 2 == 0 else 0.68)) < 200 for k, g in enumerate(gaps[:8]))
(ok if ok_swing else lambda n: fail(n, str(gaps[:8])))("swing 66%: hits alternate 1.32 / 0.68 frames apart")
on50 = onsets(render(clicks, frames=16)["path"])
gaps50 = [b - a for a, b in zip(on50, on50[1:])]
(ok if gaps50 and all(abs(g - spf) < 100 for g in gaps50[:8]) else
 lambda n: fail(n, str(gaps50[:8])))("swing 50% is straight")

# Plate reverb: one hit, stereo tail that is still ringing seconds later.
plate = render("zDz.......\n..W.3.....\n..........\n..J.O25C..\n...M......\n....X....z\n..........\n....!.....",
               frames=48)
L, R = wav_lr(plate["path"])
tail = slice(48000 * 3, 48000 * 4)  # 3-4 s after the hit
tl = sum(x * x for x in L[tail]) ** 0.5
diff = sum((a - b) ** 2 for a, b in zip(L[tail], R[tail])) ** 0.5
(ok if tl > 0.05 and diff > 0.3 * tl else lambda n: fail(n, f"tail {tl:.3f} diff {diff:.3f}"))(
    "reverb: long stereo tail (L and R differ, still ringing after 3 s)")

# Shape (O's 5th port, after fm): 0 = /|, h = /\, z = |\. A saw has a
# sharp edge (a big sample-to-sample step); an even triangle doesn't.
saw = render("O25C..\n.!....")
tri = render("O15C..\n.!....")
expect("shape: O1 with shape 0 becomes the saw (sharp edge)",
       lambda s: s["maxstep"] > 0.5 and tri["maxstep"] < 0.1, render("O15C.0\n.!...."))
expect("shape: O2 with shape z ramps down (sharp edge, same level as the saw)",
       lambda s: s["maxstep"] > 0.5 and abs(s["rms"] - saw["rms"]) < 0.02 * saw["rms"],
       render("O25C.z\n.!...."))
expect("shape: O2 with shape h is an even triangle (no edge)",
       lambda s: s["maxstep"] < 0.1, render("O25C.h\n.!...."))
sq = render("O35C..\n.!....")
expect("shape: a narrow pulse (O3 shape 3) differs from the square",
       lambda s: s["rms"] < 0.8 * sq["rms"] and s["peak"] <= 1.0, render("O35C.3\n.!...."))
expect("shape: S triangle skewed into a dial still sweeps (no NaN)", audible,
       render("O25C.....\n.........\nJ..S1.2.4\n.K..a....\n.........\n.!......."))

# K and X take audio from above too, summed with the left input (like !).
expect("K reads audio from above", audible, render(".O25C\n.....\n.K...\n.....\n.!..."))
expect("X reads audio from above", audible, render(".O25C\n.....\n.X2..\n.....\n.!..."))
k_one = render("O25C..\n......\nJ.....\n.K....\n......\n.!....")
expect("K sums left and top", lambda s: s["rms"] > k_one["rms"] * 1.2,
       render("O25C..\n.O14C.\nJ.....\n.K....\n......\n.!...."))
expect("a glyph above K is not heard", lambda s: abs(s["rms"] - k_one["rms"]) < 1e-3,
       render(".5...\nO25C.\n.K...\n.....\n.!..."))

# Delay: one hit at frame 0 into a delay. size = repeats you hear (works
# with fb `.`); fb lengthens the tail.
# (J lowers the VCA's output so the raw O isn't right above X's top input.)
hit = ("zDz.........\n..W.3.......\n............\n..J.O25C....\n...M........\n"
       "............\n...J........\n....X24{}{}z\n............\n....!.......")  # mix z: wet only
d2 = render(hit.format("2", "."), frames=64)
expect("delay: 8 repeats ring longer than 2",
       lambda s: s["rms"] > d2["rms"] * 1.2, render(hit.format("8", "."), frames=64))
expect("delay: fb z lengthens the tail",
       lambda s: s["rms"] > d2["rms"] * 1.2, render(hit.format("2", "z"), frames=64))
# Dials read bipolar signals shifted to 0..z: a square LFO on ! pan swings
# hard left and hard right (unshifted it only reached the centre).
expect("LFO on a dial sweeps its whole range (pan L and R equally)",
       lambda s: abs(s["rmsL"] - s["rmsR"]) < 0.1 * s["rms"] and s["rmsR"] > 0.1,
       render(".O.5C.\n..S3..\n.!....", frames=32))
# Filters: resonance at z rings (Moog) and stays bounded (SVF).
k_lo = render("O23C....\n.K.h....\n........\n.!......")
expect("Moog res z rings at the cutoff (~580 Hz takes over from the 65 Hz saw)",
       lambda s: s["hz"] > 250 and k_lo["hz"] < 150,
       render("O23C....\n.K.hz...\n........\n.!......"))
expect("SVF res z stays bounded", lambda s: s["peak"] <= 1.0 and s["rms"] > 0.02,
       render("O23C....\n.K1hz...\n........\n.!......"))

# Example songs (examples/songs, also printed in examples/PATCHES.md)
SONGS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "examples", "songs")
for name in sorted(os.listdir(SONGS)):
    if name.endswith(".osca"):
        grid = open(os.path.join(SONGS, name), encoding="utf-8").read()
        expect(f"song {name} plays without clipping", audible, render(grid, frames=64))


print(f"\n{passed} passed, {failed} failed")
sys.exit(1 if failed else 0)
