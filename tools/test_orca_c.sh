#!/bin/sh
# Test harness for the reference ORCA C implementation (run inside WSL).
#   usage: sh test_orca_c.sh /path/to/orca-c   (a directory already built with
#          make release && ./tool build cli && ./tool build -d cli)
set -u
ROOT=${1:-/root/orca-c}
CLI=$ROOT/build/cli
DCLI=$ROOT/build/debug/cli
pass=0; fail=0
ok()  { pass=$((pass+1)); }
bad() { fail=$((fail+1)); printf 'FAIL: %s\n' "$*"; }

# golden <name> <ticks> <input> <expected>   (rows separated by literal \n)
golden() {
  printf "$3" > /tmp/orca_in.orca
  got=$("$CLI" -t "$2" /tmp/orca_in.orca)
  exp=$(printf "$4")
  if [ "$got" = "$exp" ]; then ok; else bad "$1"; printf ' expected:\n%s\n got:\n%s\n' "$exp" "$got"; fi
}

echo "== operator golden tests =="
golden "A add 1+2"          1 '1A2\n...\n'        '1A2\n.3.'
golden "A add case from b"  1 '1Ab\n...\n'        '1Ab\n.c.'
golden "B subtract |b-a|"   1 '5B2\n...\n'        '5B2\n.3.'
golden "M multiply"         1 '3M4\n...\n'        '3M4\n.c.'
golden "M wraps base36"     1 '6M6\n...\n'        '6M6\n.0.'
golden "L lesser"           1 '7L3\n...\n'        '7L3\n.3.'
golden "F if equal -> bang" 1 '2F2\n...\n'        '2F2\n.*.'
golden "F if unequal"       1 '2F3\n...\n'        '2F3\n...'
golden "C clock tick0"      1 '.C4\n...\n'        '.C4\n.0.'
golden "C clock tick3"      4 '.C4\n...\n'        '.C4\n.3.'
golden "D delay tick0 bang" 1 '.D4\n...\n'        '.D4\n.*.'
golden "E moves east"       1 'E..\n'             '.E.'
golden "E hits wall -> *"   3 'E..\n'             '..*'
golden "lowercase idle"     1 '1a2\n...\n'        '1a2\n...'
golden "J jumper"           1 '5\nJ\n.\n'         '5\nJ\n5'
golden "Y yumper"           1 '5Y.\n'             '5Y5'
golden "T track key2"       1 '23T123\n......\n'  '23T123\n..3...'
golden "V write then read"  1 'aV5\n.Va\n...\n'   'aV5\n.Va\n.5.'
golden "comment locks"      1 '#1A2#\n.....\n'    '#1A2#\n.....'
golden "R min==max"         1 '3R3\n...\n'        '3R3\n.3.'
golden "X teleport"         1 '10X5\n....\n'      '10X5\n...5'
golden "Z lerp toward 8"    3 '.Z8\n.0.\n'        '.Z8\n.3.'

echo "== sanitizer sweep: every example, 200 ticks, debug (ASan/UBSan) =="
for f in "$ROOT"/examples/*/*.orca; do
  if ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
       "$DCLI" -q -t 200 "$f" 2>/tmp/orca_err; then ok
  else bad "sanitizer: $f"; head -5 /tmp/orca_err; fi
done

echo "== determinism: release vs debug output identical (500 ticks) =="
for f in "$ROOT"/examples/*/*.orca; do
  a=$("$CLI" -t 500 "$f"); b=$("$DCLI" -t 500 "$f" 2>/dev/null)
  if [ "$a" = "$b" ]; then ok; else bad "determinism: $f"; fi
done

echo "== benchmark: examples/benchmarks, 10000 ticks each (release) =="
for f in "$ROOT"/examples/benchmarks/*.orca; do
  s=$(date +%s%N); "$CLI" -q -t 10000 "$f"; e=$(date +%s%N)
  printf '  %-16s %6d ms\n' "$(basename "$f")" $(( (e-s)/1000000 ))
done

echo "== TUI smoke: launch in a pty for 2s, expect it alive until killed =="
if command -v script >/dev/null; then
  TERM=xterm-256color timeout 2 script -qec "$ROOT/build/orca $ROOT/examples/misc/popcorn.orca" /dev/null >/tmp/orca_tui.out 2>&1
  rc=$?
  if [ $rc -eq 124 ]; then ok; echo "  TUI ran until timeout (ok), $(wc -c </tmp/orca_tui.out) bytes drawn"
  else bad "TUI exited early rc=$rc"; tail -c 400 /tmp/orca_tui.out; fi
fi

printf '\nRESULT: %d passed, %d failed\n' "$pass" "$fail"
[ "$fail" -eq 0 ]
