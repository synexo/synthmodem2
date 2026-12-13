#!/bin/sh
# Two smconsole processes on one network line (localhost TCP): a call each way
# of dialling, busy, and a refused connection.  Each case fails on a ~w timeout.
cd "$(dirname "$0")/../.." || exit 1
B=${BUILD:-build}
case $B in /*) P=$B ;; *) P=./$B ;; esac
C="$P/smconsole${EXE}"
port=$((20000 + $$ % 20000))
fail=0
pair() {    # NAME LISTENER-OPTS LISTENER-SCRIPT CALLER-OPTS CALLER-SCRIPT
  port=$((port + 1))
  printf "$3" | "$C" --fast --listen $port $2 > "$B/net-$1-b.log" 2>&1 &
  lpid=$!
  sleep 1
  printf "$5" "$port" | "$C" --fast $(echo "$4" | sed "s/%s/$port/") > "$B/net-$1-a.log" 2>&1
  a=$?
  wait $lpid; b=$?
  if [ $a = 0 ] && [ $b = 0 ]; then echo "PASS net $1"; else echo "FAIL net $1 ($B/net-$1-a.log, $B/net-$1-b.log)"; fail=1; fi
}
# V.90 by address: text each way, escape, hang up; the far end sees NO CARRIER
pair call "" '~w RING\nATA\n~w CONNECT 56000\n~w hello from A\nhello from B\n~w NO CARRIER\n~q\n' \
  --net 'ATDT127.0.0.1:%s\n~w CONNECT 56000\nhello from A\n~w hello from B\n~+\n~w OK\nATH\n~w OK\n~q\n'
# V.34 to an auto-answering echo, by phone number through --peer
pair peer --echo '~w NO CARRIER\n~q\n' \
  "--peer 127.0.0.1:%s" 'AT+MS=V34\n~w OK\nATDT5551234\n~w CONNECT 33600\nping over the wire\n~w ping over the wire\n~+\n~w OK\nATH\n~w OK\n~q\n'
# the far end is off hook (answering into silence): BUSY
pair busy "" 'ATS7=4\nATA\n~w NO CARRIER\n~q\n' --net '~s 1\nATDT127.0.0.1:%s\n~w BUSY\n~q\n'
# nothing listens: NO CARRIER
port=$((port + 1))
if printf 'ATDT127.0.0.1:%s\n~w NO CARRIER\n~q\n' $port | "$C" --fast --net > "$B/net-refused.log" 2>&1
then echo "PASS net refused"; else echo "FAIL net refused ($B/net-refused.log)"; fail=1; fi
exit $fail
