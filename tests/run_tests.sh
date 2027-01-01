#!/bin/sh
# Runs the OSCA test suite. Usage (from the orcaSynth folder, in WSL/Linux):
#   sh tests/run_tests.sh [path/to/orca-c/cli]
# With an Orca-c CLI (built by tools/test_orca_c.sh into /root/orca-c), the
# ORCA conformance checks run too.
here=$(cd "$(dirname "$0")/.." && pwd)
cli=${1:-/root/orca-c/build/cli}
examples="$(dirname "$cli")/../examples"
if [ -x "$cli" ]; then
  exec python3 "$here/tests/run_tests.py" "$here/build/linux/osca" "$cli" "$examples"
else
  exec python3 "$here/tests/run_tests.py" "$here/build/linux/osca"
fi
