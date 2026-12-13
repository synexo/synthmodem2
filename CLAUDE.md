# CLAUDE.md

Working notes for AI-assisted development of synthmodem2. Read README.md
first. The library under `libsynthmodem/` has its own CLAUDE.md, whose rules
apply to every change inside that folder (C89, 16-bit safety, 8.3 names, the
JavaScript as its specification).

## What this is

A virtual modem server modelled on tcpser: modem ports (virtual Hayes modems,
driven by `sm_hayes` from libsynthmodem) joined per call to lines (telnet,
SIP, sound card, another instance, another port). See README's status table
for which steps exist.

## Rules for the server (`src/`, `tests/`)

- **C99**, portable to MSVC, MinGW-w64, GCC and Clang. No compiler
  extensions without a guard. Builds clean with `-Wall -Wextra` and `/W3`.
- **Windows and Linux.** Platform code lives in `plat.c` (and in a DTE or
  line's own `#ifdef _WIN32` branch when it is about that device). No DOS for
  now.
- **One thread drives the modems.** libsynthmodem is not thread-safe. Devices
  that cannot be polled on Windows (the console, serial ports, sound cards)
  get a reader thread that feeds a socket pair the main loop watches; only the
  loop thread calls into the library.
- **Time.** Modems count samples. Ports and audio lines are driven from 20 ms
  loop tickers; `--fast` (virtual time) must give the same calls as real time.
  Never read the wall clock inside a line or port; use `sm2_loop_now`.
- **Headers on every file**: `SPDX-License-Identifier: GPL-3.0-or-later` and
  `Copyright (C) 2026 Joseph Quinn`.
- **Comments** say why, in a line or two.
- Do not put AI model names or identifiers in code, comments, commits or docs.
- New lines implement `sm2_line_ops` (line.h); new DTE sides call
  `sm2_port_set_dte` and `sm2_port_from_dte` (port.h).

## Build and test

```
cmake -S . -B build && cmake --build build -j && ctest --test-dir build --output-on-failure
cmake -S . -B build-win -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake && cmake --build build-win
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS="-fsanitize=address,undefined"
make -C libsynthmodem check        # the library's own suite, after any change in libsynthmodem/
```

`tests/test_echo.c` shows how to run a whole call in virtual time against a
port with a captured DTE; new lines and DTE sides should get a test like it.

CI (`.github/workflows/ci.yml`) runs on pushes to main and on pull requests:
Linux GCC and Clang with tests, the library's `make check`, Windows MSVC with
tests, and a MinGW cross-build. The MSVC job is the only place the Windows
code runs.
