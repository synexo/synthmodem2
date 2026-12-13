# synthmodem2

An all-round virtual modem server for Windows and Linux, in the spirit of
tcpser: a Hayes modem that your software dials through, wherever the call
needs to go. Unlike tcpser, it has a real software modem inside
([libsynthmodem](libsynthmodem/README.md): V.21 through V.90, V.42, V.42bis
and V.44), so it can talk to actual modems over audio as well as to telnet
hosts.

```
  modem side (AT commands)                       line side (where ATD goes)
  ------------------------                       --------------------------
  console                 \                    /  telnet / raw TCP host
  serial port              \   +----------+   /   SIP: real modems, softmodems
  virtual COM (SyncTERM)    >--| modem    |--<    sound card
  TCP (DOSBox nullmodem)   /   | port     |   \   another synthmodem2 (pipe/TCP)
                          /    +----------+    \  another port on this server
                                    |              PPP / SLIP for dial-in callers
                                phonebook
```

Each call joins a modem port (a virtual Hayes modem that something talks AT
commands to) to a line. The phonebook maps dialled numbers to lines, and a
dial string that is not in it is read as a line itself, so
`ATDT bbs.example.com:23` works as it does in tcpser. The software modem runs
only when the line carries audio.

## Status

Built in steps, one pull request each:

| Step | What | State |
|---|---|---|
| 1 | Foundation: CMake build for Windows and Linux, CI, main loop, config file, phonebook, console port, a local echo modem to call | done |
| 2 | tcpser parity: serial ports, virtual COM ports, TCP for DOSBox, telnet and raw TCP lines, incoming calls that ring | next |
| 3 | Softmodem to softmodem: between ports, and between two machines over a pipe or TCP | |
| 4 | SIP: dial and answer real modems and softmodems, G.711 RTP (the synthmodem telnet gateway without its VM) | |
| 5 | Sound card line, and optional speaker audio (ATL/ATM) | |
| 6 | PPP and SLIP for modems that dial in | |

DOS builds of the server are not planned for now; the library itself still
builds for DOS (see its README).

## Building

You need CMake 3.13 or later and a C compiler: GCC or Clang on Linux, Visual
Studio or MinGW-w64 on Windows.

```
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

Cross-compiling for Windows from Linux:

```
cmake -S . -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake
cmake --build build-win
```

## Running

With no configuration file, one modem port runs on the console. Type AT
commands; `ATDT echo` calls a local modem that answers and echoes what you
type back to you:

```
$ synthmodem2
AT+MS=V32B
OK
ATDT echo
CONNECT 14400
```

`+++` (with a second's pause either side) returns to command mode, and `ATH`
hangs up. The modem's AT commands are listed in
[libsynthmodem's README](libsynthmodem/README.md#at-commands).

```
synthmodem2 -c synthmodem2.ini     use a configuration file
synthmodem2 --check -c FILE        check a configuration file and exit
synthmodem2 -v                     more logging (-q for errors only)
synthmodem2 --fast                 virtual time: calls run as fast as the CPU allows
```

## Configuration

An INI file; [synthmodem2.ini](synthmodem2.ini) is a commented example.

```ini
[general]
log = info

[port console]          ; one section per modem port
dte = stdio
init = ATE1V1           ; AT commands sent at start-up

[phonebook]
5551234 = echo
1 = telnet:bbs.example.com:23
```

Phonebook targets:

| Target | Line |
|---|---|
| `echo` | a local modem that answers and echoes |
| `telnet:host[:port]` | a telnet host (port 23 by default) |
| `tcp:host:port` | a raw TCP socket |
| `peer:host[:port]` | another synthmodem2's audio line (port 6400 by default) |
| `port:name` | another modem port on this server |
| `sip:user@host[:port]` | a SIP call |

Numbers in the phonebook may be written with punctuation (`555-1234`,
`(555) 123-4567`); it is ignored when matching. Only `echo` works in step 1;
the others are parsed and checked now and connect in later steps.

## Repository layout

```
src/                 the server
  main.c             start-up and the command line
  loop.c             the main loop: sockets and 20 ms tickers, real or virtual time
  port.c             a modem port: an AT modem, its DTE and its line
  line.h, line_*.c   lines (step 1: the echo line)
  dte.h, dte_*.c     DTE sides (step 1: the console)
  config.c           the INI file
  phonebook.c        numbers and targets
  plat.c, log.c      platform layer, logging
tests/               unit tests and a whole-call test, run by ctest
cmake/               toolchain files
libsynthmodem/       the software modem library, with its own README, tests and DOS builds
synthmodem2.ini      example configuration
```

## Licence

GPL-3.0-or-later, the same as libsynthmodem. See [LICENSE](LICENSE), and
[libsynthmodem/NOTICE](libsynthmodem/NOTICE) for the third-party notices that
travel with the library.
