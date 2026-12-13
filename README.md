# synthmodem2

An all-round virtual modem server for Windows and Linux. Anything that
speaks Hayes AT commands (a terminal program, a DOS game in DOSBox, a BBS, a
serial port on an old machine) thinks it is talking to a real modem, and
synthmodem2 connects the call to almost anything else.

Its heart is a real software modem,
[libsynthmodem](libsynthmodem/README.md) (V.21 through V.90, V.42, V.42bis
and V.44). Every call is modem audio: the modem you dial from trains against
another modem's signal at the speed your `AT+MS` settings allow, exactly as
on a phone line, and you will be able to listen to it.

## Two sides

synthmodem2 is built around the two ends of a phone call.

**The call side** is anything that dials: a modem port with its DTE (the
console, a serial port, a virtual COM port, DOSBox), or a caller from the
network, who gets a calling modem of its own. A modem port is a full Hayes
modem with two stored profiles, `AT&W`, `ATZ`, `S`-registers and the rest.

**The answer side** is anything a number reaches: services, each a pool of
answering modems (the echo, and the telnet gateway, whose modem answers your
call's audio and carries its data on to a telnet or TCP host), or modem
ports rung by name or through a hunt group, such as a multi-node BBS on
several COM ports.

**The exchange** joins the two, one call per dial, as many calls at once as
there are ends to make them, all on one 20 ms clock. A call from a COM port
to the telnet gateway is two emulated modems talking audio in one process. A
call to a real or remote modem (SIP, a sound card, another synthmodem2, in
later steps) emulates just one. A port or listener set to bypass skips the
audio and makes a plain data call, as tcpser does.

```
        call side                       exchange                  answer side
  ------------------------          ----------------          -------------------------
  console                \                                    / echo           (pool of modems)
  serial port / cable     \  modem     +----------+  modem   /  telnet gateway (pool) -> BBS host
  virtual COM (SyncTERM)   >-- port ---| calls at |--audio--<   modem ports, hunt groups
  TCP (DOSBox nullmodem)  /            |  once    |          \  SIP, sound card, peer  (later)
  network callers        /  (modem)    +----------+           \
                                            |
                                        phonebook
```

Every call has taps: anything can see each block of audio both ways, and
the call's events, which is how the speaker, recording and line noise will
plug in.

## Status

Built in steps, one pull request each:

| Step | What | State |
|---|---|---|
| 1 | Foundation: CMake build for Windows and Linux, CI, main loop, config file, phonebook, console port, a local echo modem to call | done |
| 2 | tcpser features over modem audio: serial ports, virtual COM ports, TCP for DOSBox, telnet and raw TCP through a gateway modem, network callers that ring, bypass | done |
| 3 | Two sides joined by an exchange, many calls at once, service pools, hunt groups, listeners, stored profiles, a serial port as a real external modem (flow control, locked rate), ARM builds for a Raspberry Pi | this step |
| 4 | Listening to the call: speaker output (`ATM`, `ATL`) and recording calls to WAV, through the taps | next |
| 5 | Two instances: modem audio between machines over a pipe, socket or network | |
| 6 | SIP with real phone numbers: register with a provider, dial out, answer for a BBS or the telnet gateway, several lines | |
| 7 | Sound card as the phone line | |
| 8 | PPP and SLIP for modems that dial in | |

Close behind, each with its place in the design already: caller ID, SSH and
TLS out, line noise and other impairments, and a load benchmark of calls
per CPU. DOS builds of the server are not planned for now; the library
itself still builds for DOS (see its README).

## Building

You need CMake 3.13 or later and a C compiler: GCC or Clang on Linux, Visual
Studio or MinGW-w64 on Windows.

```
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release
```

Cross-compiling for Windows, or for 32-bit ARM Linux (a Raspberry Pi), from
Linux:

```
cmake -S . -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake
cmake -S . -B build-armhf -DCMAKE_TOOLCHAIN_FILE=cmake/arm-linux-gnueabihf.cmake
```

CI builds and tests 64-bit ARM on an ARM runner and 32-bit ARM under QEMU,
and keeps the binaries as artifacts; they run on Raspberry Pi OS Bookworm
and later.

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

### A serial port as an external modem

A machine with an RS-232 port (a retro PC, a CoCo, an Amiga) can use
synthmodem2 as its external modem over a null-modem cable, for instance from
a Raspberry Pi with a USB-serial adapter. It is a WiFi modem with real modem
protocols: the machine's terminal program dials, and the call is modem audio
trained at whatever `AT+MS` allows.

```ini
[port retro]
dte = serial:/dev/serial/by-id/usb-FTDI_FT232R_USB_UART_A1234-if00-port0   ; or serial:COM3
baud = 19200          ; the serial side stays locked here, whatever the line rate
lines = yes           ; DCD on the cable follows the carrier; their DTR is read
profile = retro.profile
```

- **Flow control** follows `AT&K`: `&K3` RTS/CTS (the default), `&K4`
  XON/XOFF, `&K0` none. A cable with only TX, RX and ground needs `AT&K0`
  in `init` or the saved profile.
- **Speeds.** The serial rate stays locked at `baud`; `ATW2` (the default)
  makes CONNECT report the line rate, `ATW0` the serial rate, and `ATW1` adds
  `CARRIER` and `PROTOCOL` lines first.
- **Wiring.** A null-modem cable crossing TX/RX and RTS/CTS, with each
  side's DTR tied to the other's DSR and DCD. A PC serial port has no RI
  output, so rings come only as the RING text.
- **Adapters.** FTDI chips pass every control line reliably; PL2303 and
  CH340 work, but cheap clones may ignore hardware flow control. Use the
  stable `/dev/serial/by-id/` path.

[contrib/external-modem.ini](contrib/external-modem.ini) is a commented
example, and [contrib/synthmodem2.service](contrib/synthmodem2.service) runs
it under systemd on a headless box, with saved profiles kept in
`/var/lib/synthmodem2`.

### Callers from the network

A listener takes network callers (telnet, or another modem server's ATD).
Each caller gets a calling modem of its own, which dials the listener's
target, so a caller can ring a modem port, a hunt group of ports, or any
service. A port's own `listen` setting is a listener that rings that port:
answer with `ATA`, or set `S0` to answer on its own. A caller who finds no
free answerer hears `BUSY`.

A multi-node BBS on three COM ports, with one telnet address for callers:

```ini
[port node1]
dte = serial:/dev/ttyUSB0
init = ATS0=1
; node2 and node3 the same

[hunt nodes]
ports = node1, node2, node3

[listen bbs]
address = 2323
target = hunt:nodes
callers = 3
```

### Port to port

Dialling `port:NAME` (or a number the phonebook maps to it) rings another
modem port on the same server. Two terminal programs, or a terminal and a BBS
in DOSBox, can call each other with full modem audio.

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

Port settings (`[port NAME]`, the call side):

| Setting | |
|---|---|
| `dte` | `stdio`, `serial:DEVICE`, `pty:LINK` (Linux) or `tcp:[HOST:]PORT` (default `stdio`) |
| `init` | AT commands sent at start-up |
| `profile` | a file that keeps the two stored profiles and `AT&Y`: loaded at start, written on `AT&W` and `AT&Y` |
| `baud` | serial ports: the locked serial rate (default 38400) |
| `lines` | serial ports: `yes` to drive DCD and read DTR over a null-modem cable |
| `listen` | `[HOST:]PORT`: network callers ring this port |
| `listen_mode` | `telnet` (default) or `raw` |
| `bypass` | `yes`: every call from this port is a data call with no modem audio, as in tcpser |
| `speed` | the rate a data call reports in CONNECT (default 38400) |
| `term` | the terminal type told to telnet hosts that ask (default `ANSI`) |
| `rings` | rings before an unanswered caller is let go (default 10) |

The answer side and the network:

| Section | Settings |
|---|---|
| `[service echo]` | `nodes`: echo calls at once (default 4) |
| `[service gateway]` | `nodes`: telnet and TCP calls at once (default 8) |
| `[hunt NAME]` | `ports`: the ports `hunt:NAME` rings, first free one first |
| `[listen NAME]` | `address` (`[HOST:]PORT`), `target` (what callers dial), `mode` (`telnet` or `raw`), `callers` (at once, default 4), `bypass` |

Phonebook targets:

| Target | Answer side |
|---|---|
| `echo` | a modem from the echo pool that answers and echoes |
| `telnet:host[:port]` | a telnet host through a gateway modem (port 23 by default) |
| `tcp:host:port` | a raw TCP socket through a gateway modem |
| `port:name` | another modem port on this server |
| `hunt:name` | the first free port of a hunt group |
| `peer:host[:port]` | another synthmodem2's audio line (port 6400 by default; step 5) |
| `sip:user@host[:port]` | a SIP call (step 6) |

Numbers in the phonebook may be written with punctuation (`555-1234`,
`(555) 123-4567`); it is ignored when matching. A telnet host that refuses the
connection gives `BUSY`, and one that cannot be found gives `NO CARRIER`; a
pool or hunt group with no free answerer gives `BUSY`, and a port that rings
out gives `NO ANSWER`. `peer:` and `sip:` are parsed and checked now, and
connect in later steps.

## Repository layout

```
src/                 the server
  main.c             start-up and the command line
  loop.c             the main loop: sockets and 20 ms tickers, real or virtual time
  exchange.c         the exchange: the two sides, services, hunt groups, listeners, every call's clock
  call.h             calls, their two ends and their taps
  bridge.c           ends made of a modem and bytes: the echo, the gateway, a network caller
  port.c             a modem port: a Hayes modem and its DTE, as an end on the exchange
  far.c              the emulated modem inside a bridge
  conn.c, net.c      TCP connections, with telnet; sockets and name lookup
  dte.h, dte_*.c     DTE sides: the console; serial, pty and TCP
  config.c           the INI file
  phonebook.c        numbers and targets
  plat.c, log.c      platform layer, logging
tests/               unit tests and whole-call tests, run by ctest
cmake/               toolchain files (Windows, 32-bit ARM)
contrib/             a systemd unit and an external-modem configuration
libsynthmodem/       the software modem library, with its own README, tests and DOS builds
synthmodem2.ini      example configuration
```

## Licence

GPL-3.0-or-later, the same as libsynthmodem. See [LICENSE](LICENSE), and
[libsynthmodem/NOTICE](libsynthmodem/NOTICE) for the third-party notices that
travel with the library.
