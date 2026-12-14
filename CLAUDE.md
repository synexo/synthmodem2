# CLAUDE.md

Working notes for AI-assisted development of synthmodem2. Read README.md
first. The library under `libsynthmodem/` has its own CLAUDE.md, whose rules
apply to every change inside that folder (C89, 16-bit safety, 8.3 names, the
JavaScript as its specification).

## What this is

A virtual modem server modelled on tcpser, built around **two sides** of a
phone call, joined by an **exchange** (`exchange.c`):

- **Call side**: what dials. Modem ports (full Hayes modems, `sm_hayes`, with
  a DTE: console, serial, pty, TCP) and network callers (a bridge with a
  calling modem).
- **Answer side**: what a number reaches. Services as pools of answering
  modems (echo, the telnet gateway and its menu (`menu.c`), dial-up
  networking), modem ports by
  name, hunt groups.
- The exchange makes one `sm2_call` per dial, joining a caller `sm2_end` to
  an answerer `sm2_end` (`call.h`), and steps every call from one 20 ms
  ticker. **Many calls at once is the architecture**, not a feature: nothing
  may assume one call, one port or one gateway.

**An end user, not a telephone company.** We emulate modems and the
services behind them. Digits matter only when a modem here dials out (a
port's ATD, a real modem's tones on a sound line): the phonebook turns them
into a destination. A call that comes in (SIP, a provider account, a peer
line, a listener) is a ring on one of our lines and rings that line's
`target`, the telnet gateway's menu by default (`sm2_inbound_target`). The
address an incoming SIP call comes to only says which account's line rang;
the caller's number is caller ID for the DTE to read, never something to act
on. Tests must place calls the way a real ATA, provider or modem would, not
by writing digits into a field that only our own calling side fills in.

See README's status table for which steps exist.

**Audio first.** Every call is modem audio: the port's modem always trains
against a modem signal. TCP services (telnet out, network callers) sit behind
an emulated modem in a bridge (`bridge.c`, `far.c`), so those calls emulate
two modems; SIP, a
sound card or another instance carry audio to a real or remote modem, so
they emulate one. Byte-stream bypass (the library's data calls) is an opt-in
setting on a port or listener (a data call), never the default. Being able to listen to the call
matters as much as the call.

## Rules for the server (`src/`, `tests/`)

- **C99**, portable to MSVC, MinGW-w64, GCC and Clang. No compiler
  extensions without a guard. Builds clean with `-Wall -Wextra` and `/W3`.
- **Windows and Linux.** Platform code lives in `plat.c` (and in a DTE or
  line's own `#ifdef _WIN32` branch when it is about that device). No DOS for
  now.
- **One thread drives the modems.** libsynthmodem is not thread-safe. Devices
  that cannot be polled on Windows (the console, serial ports, sound cards)
  get a reader thread that feeds a socket pair the main loop watches; only the
  loop thread calls into the library. The sound device's own thread
  (miniaudio's) only takes finished blocks from a lock-free ring
  (`audio_ma.c`).
- **Time.** Modems count samples. Ports and audio lines are driven from 20 ms
  loop tickers; `--fast` (virtual time) must give the same calls as real time.
  Never read the wall clock inside a line or port; use `sm2_loop_now`.
- **Headers on every file**: `SPDX-License-Identifier: GPL-3.0-or-later` and
  `Copyright (C) 2026 Joseph Quinn`.
- **Comments** say why, in a line or two.
- Do not put AI model names or identifiers in code, comments, commits or docs.
- **Extension points.** A new answerer or line is an `sm2_end` with its
  `sm2_end_ops` (audio `tx`/`rx`, or `data`/`room` for data calls; `ring`,
  `answered`, `ended`), offered by the exchange (a service pool, or
  `sm2_exchange_add_port`). Anything that watches a call (speaker, WAV
  recording, line noise, a meter) is an `sm2_tap` added with
  `sm2_call_add_tap` or an exchange `on_call` hook. New DTE sides call
  `sm2_port_set_dte` and `sm2_port_from_dte` and read no more than
  `sm2_port_dte_room` (port.h).
- **Notifications come from the tick.** Ring, answered and ended reach an
  end from the exchange's tick, never from inside another end's callback, and
  calls are freed only once both ends have been told.
- **Peer lines** (`peer.c`) carry 16-bit audio frames between instances
  over TCP; each side has a jitter buffer, so the two loops' clocks never
  need to agree. Change the wire only with a new version number in the
  call frame.
- **SIP lines** (`sip.c`, with `sipmsg.c`, `md5.c`, `g711.c`, `jbuf.c`) are
  UDP only, one socket for SIP and one per call for RTP, all on the loop.
  Lessons kept from synthlink's SIP.md: reply to a request's source and add
  received/rport, latch RTP to the first packet's source, offer PCMU then
  PCMA at ptime 20, answer a re-INVITE with the same SDP, ignore scanners,
  retransmit a 200 until its ACK. The playout buffer (`jbuf.c`) is pure: it
  is told how long since the last read when a packet lands, and its PI loop
  and sinc interpolator follow the far clock; while clocks agree it is
  bit-exact. Transmit is not resampled.
- **Sound lines** (`sound.c`, with `dtmf.c`, `resamp.c`, the duplex device
  in `audio_ma.c`) register with the exchange as answerers named
  `sound:NAME`, like ports. The card's clock is read as "frames run so
  far" extrapolated from its last callback; a second-order tracking loop
  on that gives its rate, and capture is read and playback written through
  `sm2_interp` at that rate. The fake card in `tests/test_sound.c` runs
  its own modem on its own clock. An end with `analog` set makes bridges
  leave V.90 out.
- **Dial-up networking** (`ppp.c`, `nat.c`) is a bridge kind: its bytes go
  to a PPP or SLIP server instead of a connection. The network behind it is
  user mode (slirp style: no root, no tun) and each call has its own.
  `nat.c` is a small server-side TCP (in-order only, immediate ACKs, an
  RFC 6298 timer) whose far ends are `sm2_conn`s, plus UDP sockets, a DNS
  answerer and ping for the gateway. DNS names are looked up on a thread
  (`lookup.c`, a socketpair back to the loop), the one place the server uses
  a second thread; the loop itself stays single-threaded. PPP sends packets only while the line
  has less than `BUDGET` bytes waiting, so TCP's round trip stays short on
  a slow modem. The scripted client in `tests/test_ppp.c` sends on the next
  tick, never from inside the server's write: neither side is re-entrant.
- **Listening.** Taps and local sounds are mixed by the exchange's block
  number (`sm2_exchange_block`), not by `now`: the loop runs one ticker's
  catch-up in full before the next, so blocks of one moment can see
  different `now`s. A port's speaker gate is read every block, so `ATM`,
  `ATL` and carrier take effect at once. Call-progress tones live in
  `tones.c` and are switched off by `[line] tones = no`.
- **A worse line** (`impair.c`, `[line]` loss, noise, band, echo, hits) is
  the first tap on every audio call, added by the exchange before any hook,
  so the speaker and recordings hear what the modems hear. Its echo takes
  one way's talker into the other way; both ways run in turn each block.
- **TLS and SSH out** (`secure.h`, `tls.c` on OpenSSL, `ssh.c` on libssh)
  sit under an `sm2_conn` once TCP connects; the rest of the server sees an
  ordinary connection. Both libraries are optional and found at configure
  time (`SM2_HAVE_OPENSSL`, `SM2_HAVE_LIBSSH`): code must build and refuse
  the call cleanly without them. An SSH login is driven over the line after
  CONNECT; passwords are never logged and are wiped once used. libssh reads
  the socket inside its other calls, so a secure end's `pending()` must
  report data it has buffered; the socket alone will not wake the loop.
- **`--bench`** (`bench.c`) measures calls per CPU core on the echo service.
  Run it on a release build before and after any change to a modulation's
  DSP; V.32bis is the dearest by far.
- **The dashboard** (`dash.c`) is a small HTTP/1.1 server on the loop, one
  request per connection. Its page is `src/dash.html`, ASCII only: after
  editing it run `python3 tools/dashpage.py` to rebuild `src/dashpage.h`, and
  commit both. Ends report their modulation through the optional `rate` op;
  answerers give the page their state through `sm2_answerer.state`.
- **Third-party code** is kept unmodified under `third_party/` and compiled
  with warnings off in its own target.
- **Caller ID** travels with the call: an end sets `cid_number` and
  `cid_name`, the exchange copies them when it dials, and the rung port
  hands them to `sm_hayes_caller_id` 2.5 s after the first ring (the
  library decides what the DTE sees, under `+VCID`). SIP reads and writes
  them in `From` (and `P-Asserted-Identity`, `Privacy`); peer lines append
  them to the call frame after a 0, which older peers ignore.
- **Hayes behaviour belongs in the library** (`libsynthmodem/src/hayes.c`):
  AT commands, S-registers, profiles. The server only applies what the
  library decides (`sm_hayes_flow`, `sm_hayes_speaker`, `sm_hayes_sreg`, profile text).

## Build and test

```
cmake -S . -B build && cmake --build build -j && ctest --test-dir build --output-on-failure
cmake -S . -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake && cmake --build build-win
cmake -S . -B build-armhf -DCMAKE_TOOLCHAIN_FILE=cmake/arm-linux-gnueabihf.cmake   # tests run under qemu-arm
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS="-fsanitize=address,undefined"
cmake -S . -B build-noaudio -DSM2_AUDIO=OFF                        # no sound device
make -C libsynthmodem check        # the library's own suite, after any change in libsynthmodem/
```

`tests/harness.h` drives a port with a captured DTE in virtual time;
`tests/test_echo.c` and `tests/test_net.c` show whole calls with it, and
`tests/test_exchange.c` several calls at once, hunt groups, taps and
profiles, `tests/test_peer.c` two exchanges on one loop joined by a real peer line,
`tests/test_sip.c` the same over SIP plus a hand-written caller and registrar,
`tests/test_jbuf.c` the playout buffer against drifting clocks and jitter,
`tests/test_sound.c` a sound line with a fake card 300 ppm fast and a modem on it,
`tests/test_ppp.c` a scripted PPP and SLIP client with a server on 127.0.0.1,
and `tests/test_listen.c` the speaker (a captured mixer, checked
with Goertzel filters), tones and WAV recording. New lines
and DTE sides should get a test like them. A TCP connect takes a loop hold
(`sm2_loop_hold`) so virtual time waits for the network.

`tests/e2e/e2e.py` runs the real program end to end, in real time, with the
programs around it played by Python's standard library: netcat, a terminal on
a TCP serial line, telnet BBSes, a SIP provider (digest registrar and
stateless proxy), network callers and a PPP client; and DOSBox-X itself when
it is installed (skipped otherwise). Each scenario is a ctest test labelled
`e2e` (`ctest -L e2e`, or `-LE e2e` to leave them out; `-DSM2_E2E=OFF` drops
them). `python3 tests/e2e/e2e.py build/synthmodem2 list` names them, and `V=1`
keeps their logs. A new use case should get a scenario.

CI (`.github/workflows/ci.yml`) runs on pushes to main and on pull requests:
Linux GCC and Clang with tests, 64-bit ARM on an ARM runner and 32-bit ARM
under QEMU (both on Ubuntu 22.04, so the binaries run on Raspberry Pi OS
Bookworm), the library's `make check`, Windows MSVC with tests, and a MinGW
cross-build. The MSVC job is the only place the Windows
code runs.
