#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
#
# Build and test the 16-bit DOS targets with Borland C++ in DOSBox, headless,
# from Linux (the way the CI job does it):
#
#   tools/bcbuild.sh TOOLCHAIN OUTDIR            real mode: the low-speed protocols
#   tools/bcbuild.sh TOOLCHAIN OUTDIR pharlap    Phar Lap 286|DOS-Extender: every protocol
#
# TOOLCHAIN is a directory holding BC45\ (Borland C++ 4.5x: BIN, INCLUDE, LIB)
# and, for pharlap, RUN286\ (the Phar Lap 286|DOS-Extender SDK).  It is mounted
# as C:, so makefile.bc finds both at their default paths.  OUTDIR receives
# SMCONS.EXE, SMTEST.EXE, SYNTHMDM.LIB and the test logs.  Needs dosbox.  Exits
# 1 if any test fails.
set -eu
[ $# -ge 2 ] || { sed -n '5,15p' "$0"; exit 2; }
TC=$(cd "$1" && pwd)
MODE=${3:-real}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
command -v dosbox >/dev/null || { echo "bcbuild: dosbox is not installed" >&2; exit 2; }
[ -d "$TC/BC45" ] || { echo "bcbuild: no BC45 in $TC" >&2; exit 2; }
mkdir -p "$2"; OUT=$(cd "$2" && pwd)
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
cp -r "$ROOT/src" "$ROOT/include" "$ROOT/tools" "$ROOT/test" "$ROOT/makefile.bc" "$W/"
mkdir "$W/b"
printf '[cpu]\ncore=dynamic\ncycles=max\n[dosbox]\nmemsize=63\n' > "$W/dosbox.conf"

# One DOSBox session running DOS commands in D:\B.  Each step gets its own
# session: DOSBox runs nothing more in a session after a DPMI tool (TLIB) exits.
session() {
  { echo '@echo off'
    echo 'set PATH=C:\BC45\BIN;C:\RUN286\BIN'
    echo 'set LIB=C:\BC45\LIB;C:\RUN286\BC4\LIB'
    echo 'D:'
    echo 'cd \B'
    for c in "$@"; do printf '%s\n' "$c"; done
    echo 'exit'; } | sed 's/$/\r/' > "$W/GO.BAT"
  SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy timeout 3600 \
    dosbox -conf "$W/dosbox.conf" -c "mount c $TC" -c "mount d $W" -c 'D:\GO.BAT' -exit >/dev/null 2>&1 || true
}

if [ "$MODE" = pharlap ]; then
  DEF=-DPHARLAP
  PROTOS="V21 BELL103 V22 V22BIS V23 V29 V32 V32BIS V34 V90"
  SCRIPTS="answer busy lowspeed protos results retrain"
else
  DEF=
  PROTOS="V21 BELL103 V22 V22BIS V23 V29"
  SCRIPTS="busy lowspeed"
fi

# MAKER, the real-mode MAKE: Borland's 32-bit MAKE.EXE does not run in DOSBox.
# The first pass ends at TLIB (see above); the second links.
session "maker -f ..\\makefile.bc $DEF > MAKE1.LOG"
session "maker -f ..\\makefile.bc $DEF > MAKE2.LOG"
for f in SMCONS.EXE SMTEST.EXE SYNTHMDM.LIB; do
  [ -f "$W/b/$f" ] || { echo "bcbuild: build failed, no $f" >&2; tr -d '\r' < "$W/b/MAKE2.LOG" >&2 || true; exit 1; }
  cp "$W/b/$f" "$OUT/"
done
if [ "$MODE" = pharlap ]; then
  # the extender's loader and DLLs, which the EXEs need beside them or on PATH
  for f in RUN286.EXE DOSCALLS.DLL; do [ -f "$TC/RUN286/BIN/$f" ] && cp "$TC/RUN286/BIN/$f" "$OUT/"; done
fi

fail=0
for p in $PROTOS; do
  session "smtest $p > $p.TXT"
  r=$(tr -d '\r' < "$W/b/$p.TXT" | grep '^RESULT' || true)
  echo "${r:-RESULT($p): no result}"
  cp "$W/b/$p.TXT" "$OUT/smtest-$p.log"
  case "$r" in *": PASS "*) ;; *) fail=1 ;; esac
done
for s in $SCRIPTS; do
  args=$(sed -n 's/^#args://p' "$ROOT/test/console/$s.scr" | tr -d '\r')
  S=$(echo "$s" | tr a-z A-Z)       # DOSBox writes new file names in upper case
  session "smcons --fast $args < ..\\test\\console\\$s.scr > $S.LOG" "if errorlevel 1 echo FAIL> $S.ST"
  # DOSBox's shell creates a redirection's file even when the IF is false: test for text
  if [ -s "$W/b/$S.ST" ] || ! [ -s "$W/b/$S.LOG" ]; then echo "FAIL console $s"; fail=1; else echo "PASS console $s"; fi
  cp "$W/b/$S.LOG" "$OUT/console-$s.log" 2>/dev/null || true
done
exit $fail
