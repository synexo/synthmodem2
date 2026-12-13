#!/bin/sh
# Runs each console script through smconsole; a script fails if any ~w times out.
# Its own console options are on a "#args:" line.
cd "$(dirname "$0")/../.." || exit 1
fail=0
for f in test/console/*.scr; do
  args=$(sed -n 's/^#args://p' "$f")
  B=${BUILD:-build}
  case $B in /*) P=$B ;; *) P=./$B ;; esac
  if "$P/smconsole${EXE}" --fast $args < "$f" > "$B/$(basename "$f" .scr).log" 2>&1
  then echo "PASS $f"; else echo "FAIL $f ($B/$(basename "$f" .scr).log)"; fail=1; fi
done
exit $fail
