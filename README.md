# synthmodem2

An all-round virtual modem server for Windows and Linux. Anything that
speaks Hayes AT commands (a terminal program, a DOS game in DOSBox, a BBS, a
serial port on an old machine) thinks it is talking to a real modem, and
synthmodem2 connects the call to almost anything else.

Its heart is a real software modem,
[libsynthmodem](libsynthmodem/README.md) (V.21 through V.90, V.42, V.42bis
and V.44). Every call is modem audio: the modem you dial from trains against
another modem's signal at the speed your `AT+MS` settings allow, exactly as
on a phone line, and you will be able to listen to it. Services sit on top
of that audio path:

- **Telnet gateway.** Dial a telnet BBS and two modems run: yours, and a
  gateway modem inside synthmodem2 that answers, trains with yours, and
  carries the data to the BBS. No phone line, SIP or VM needed. Callers who
  connect over the network ring your port the same way.
- **Phone lines** (later steps): SIP with real phone numbers (register with a
  provider, dial out, answer calls for a BBS), a sound card, or another
  synthmodem2 over a pipe or the network. On those, the far modem is real or
  remote, so synthmodem2 emulates just one.
- **Bypass.** A port set to bypass skips the audio for telnet and TCP and
  connects at once, as tcpser does.

```
  your side (AT commands)                          the line (where ATD goes)
  -----------------------                          -------------------------
  console                 \   +---------+         /  telnet / TCP, via a gateway modem
  serial port              \  | modem   |  modem  /   callers from the network (ring)
  virtual COM (SyncTERM)    >-| port    |=audio=<    SIP: real phone numbers  (step 5)
  TCP (DOSBox nullmodem)   /  +---------+         \   another synthmodem2      (step 4)
                          /        |                \  sound card               (step 6)
                               phonebook
```

## Status

Built in steps, one pull request each:

| Step | What | State |
|---|---|---|
| 1 | Foundation: CMake build for Windows and Linux, CI, main loop, config file, phonebook, console port, a local echo modem to call | done |
| 2 | tcpser features over modem audio: serial ports, virtual COM ports, TCP for DOSBox, telnet and raw TCP through a gateway modem, network callers that ring, bypass | this step |
| 3 | Listening to the call: speaker output (`ATM`, `ATL`) and recording calls to WAV | next |
| 4 | Two instances: modem audio between machines over a pipe, socket or network | |
| 5 | SIP with real phone numbers: register with a provider, dial out, answer for a BBS or the telnet gateway | |
| 6 | Sound card as the phone line | |
| 7 | PPP and SLIP for modems that dial in | |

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
type back to you, and `ATDT host:port` calls a telnet BBS through the
gateway modem:

```
$ synthmodem2
ATDT bbs.example.com:23
CONNECT 56000
```

The CONNECT takes as long as a real modem's handshake (about 8 seconds for
V.90, less with `AT+MS=V32B` and the like). `+++` (with a second's pause
either side) returns to command mode, and `ATH` hangs up. The modem's AT
commands are listed in
[libsynthmodem's README](libsynthmodem/README.md#at-commands).

```
synthmodem2 -c synthmodem2.ini     use a configuration file
synthmodem2 --check -c FILE        check a configuration file and exit
synthmodem2 -v                     more logging (-q for errors only)
synthmodem2 --fast                 virtual time: calls run as fast as the CPU allows
```

### DOSBox

Give the port a TCP DTE, and point a DOSBox serial port at it as a null
modem:

```ini
[port dosbox]
dte = tcp:127.0.0.1:5000
```

```
# dosbox.conf
[serial]
serial1 = nullmodem server:127.0.0.1 port:5000 transparent:1
```

In DOS, the program's modem on COM1 dials with ATDT as usual. While DOSBox is
connected the modem sees DTR on; when it disconnects, DTR drops and the call
hangs up (per `AT&D`).

### Terminal programs (virtual COM port)

On Linux, a `pty:` DTE makes a pseudo-terminal and a symlink to it, which
SyncTERM, minicom or an emulator's serial port opens as if it were a modem:

```ini
[port vcom]
dte = pty:/tmp/vmodem0
```

On Windows, install [com0com](https://com0com.sourceforge.net/), which makes a
pair of linked virtual COM ports. Give synthmodem2 one end and your program the
other:

```ini
[port vcom]
dte = serial:CNCA0      ; your program opens CNCB0 (or the COM names you gave them)
```

### Serial ports

```ini
[port retro]
dte = serial:/dev/ttyUSB0     ; or serial:COM3
baud = 19200
lines = yes                   ; null-modem wiring: DCD out on our DTR, their DTR in on our DSR
```

### Callers from the network

`listen` makes a port ring when someone connects (with telnet, or another
modem server's ATD). Answer with `ATA`, or set `S0` to answer on its own; the
caller's side gets a gateway modem that trains with yours. A caller who
reaches a port in use hears `BUSY`.

```ini
[port bbs]
dte = serial:/dev/ttyS0       ; a BBS waiting for calls on its modem
init = ATS0=1
listen = 2323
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

Port settings:

| Setting | |
|---|---|
| `dte` | `stdio`, `serial:DEVICE`, `pty:LINK` (Linux) or `tcp:[HOST:]PORT` (default `stdio`) |
| `init` | AT commands sent at start-up |
| `baud`, `lines` | serial ports: line rate (default 38400); `yes` to use DTR/DCD over a null-modem cable |
| `listen` | `[HOST:]PORT`: network callers ring this port |
| `listen_mode` | `telnet` (default) or `raw` |
| `bypass` | `yes`: telnet and TCP calls connect at once with no modem audio, as in tcpser |
| `speed` | the rate a bypass call reports in CONNECT (default 38400) |
| `term` | the terminal type told to telnet hosts that ask (default `ANSI`) |
| `rings` | rings before an unanswered caller is let go (default 10) |

Phonebook targets:

| Target | Line |
|---|---|
| `echo` | a local modem that answers and echoes |
| `telnet:host[:port]` | a telnet host through the gateway modem (port 23 by default) |
| `tcp:host:port` | a raw TCP socket through the gateway modem |
| `peer:host[:port]` | another synthmodem2's audio line (port 6400 by default) |
| `port:name` | another modem port on this server |
| `sip:user@host[:port]` | a SIP call |

Numbers in the phonebook may be written with punctuation (`555-1234`,
`(555) 123-4567`); it is ignored when matching. A telnet host that refuses the
connection gives `BUSY`, and one that cannot be found gives `NO CARRIER`.
`peer:`, `port:` and `sip:` are parsed and checked now, and connect in later
steps.

## Repository layout

```
src/                 the server
  main.c             start-up and the command line
  loop.c             the main loop: sockets and 20 ms tickers, real or virtual time
  port.c             a modem port: an AT modem, its DTE, its line, its callers
  line.h, line_*.c   lines: the echo, and TCP services through a gateway modem
  far.c              the far-end (gateway) modem that lines use
  conn.c, net.c      TCP connections, with telnet; sockets and name lookup
  dte.h, dte_*.c     DTE sides: the console; serial, pty and TCP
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
