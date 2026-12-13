# CLAUDE.md

Working notes for AI-assisted development of libsynthmodem. Read README.md
(architecture, API) and docs/PORTING-NOTES.md (file map, conventions,
16-bit notes) before changing code.

## What this is

A software modem library in C89: V.21, Bell 103, V.22, V.22bis, V.23, V.29,
V.32, V.32bis, V.34, V.90, with V.8 / V.25 automode, V.42 LAPM, V.42bis /
V.44, and a Hayes AT layer. It is a port of SynthLink's JavaScript modem
(`vendor/src/dsp`, `vendor/src/ec` in the synthlink repository).

**The JavaScript is the specification.** When C and JS disagree, the JS is
right, and a fix makes the C behave as the JS does. Do not port from, or
consult, older C modem sources (spandsp's or others' own modem code): the
port was deliberately made from the JS alone. Code derived from spandsp and
BinModem came in through the JS and is credited in NOTICE.

## Rules for every change

- **C89.** Declarations at the top of a block, `/* */` comments, no `//`, no
  VLAs, no variadic macros, no `stdint.h`, no `inline`. Every build must stay
  clean under `-std=c89 -pedantic -Wall -Wextra`.
- **16-bit `int`.** Use `sm_i32` (`i32` inside `src/`) for anything that can
  pass 32767: sample counts, sample indices, byte counts, rates, products.
  Constant expressions too: `x * SR` with `int` x overflows on DOS (this bug
  happened: V.8's `MS()` macro). Cast to `double` or `i32` first. Values past
  2^31 stay in `double`.
- **64 KB objects.** No allocation or static object over 65 000 bytes. Use
  `SM_NEWN(type, n)` (it checks the product in `unsigned long`), never
  `malloc(n * size)`. Large tables are split (see `probe_peak` in
  `v34map.c`). Keep each source file's static data small: Borland refused
  the single-file V.34 ("Too much global data defined in file"), hence
  `v34.c` / `v34rx.c`.
- **No `far`, `near`, `huge`, `interrupt`, `cdecl`, `pascal` as identifiers**:
  16-bit compilers reserve them.
- **No mutable global state** beyond the logger and constant tables built
  once. Every modem's state lives in its own structs, so modems run side by
  side.
- **`pow` is `sm_pow`** inside `src/`. Borland's 16-bit `pow()` drops
  fractional exponents past 1 (`pow(2, 3.375)` = 8). `sm_pow` is plain `pow`
  everywhere else. Tools and tests use their own `POW` macro the same way.
- **Timing counts samples**, never wall-clock time. Nothing in `src/` reads a
  clock or does I/O beyond the logger.
- **Headers on every file**: `SPDX-License-Identifier: GPL-3.0-or-later` and
  `Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)`, plus the
  spandsp / BinModem attribution where the code derives from them, matching
  NOTICE. If you move derived code between files, move its NOTICE entry and
  header note with it.
- **Comments** say why, in a line or two. The JS file a function comes from
  is named in each file's header comment.
- **File names are 8.3** (DOS builds the tree natively). New files in `src/`
  must also be added to `makefile.wat` and `makefile.bc` (both list objects
  explicitly; `makefile.bc`'s TLIB response list too). `Makefile` picks up
  `src/*.c` by itself.
- Do not put AI model names or identifiers in code, comments, commits or docs.
- Do not commit Borland C++, the Phar Lap SDK, or their binaries: they are not
  redistributable. CI fetches them from a private URL secret.

## Build and test

```
make                       # library, tools, examples into build/
make check                 # C-C calls on all protocols, examples, console scripts, TCP line
make CC=clang BUILD=build-clang check
make CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar EXE=.exe BUILD=build-win
make CFLAGS="-O2 -DSM_SEG64=1 -DSM_DOSX" BUILD=build-seg check   # 16-bit limits on a 32-bit host
build/smtest V34 -v        # one call, verbose; -n -45 (noise dBm0), -l 6 (loss dB), -2 (2-wire), -nov8, -noec
```

Interop with the JavaScript (needs a synthlink checkout at `../synthlink` or
`SYNTHLINK=...`, Node, and `make` first):

```
node test/js/interop.js V34 c-answer               # C answers, JS calls
node test/js/interop.js V90 c-originate retrain=12 # options: nov8 noec v44 v42bis nocomp kb=N noise=dBm0 loss=dB reneg=BPS@S twowire jsjs
node test/js/ecinterop.js                          # V.42 stack alone
```

A port change is right when C-JS gives the same result line as JS-JS
(`jsjs`), to the 20 ms block.

What to run for which change:

| Change | Run |
|---|---|
| anything | `make check` (gcc), then clang |
| a protocol's DSP or state machine | `make check`, interop for that protocol in both roles (plus `nov8`, `twowire`, `noise=-40`), the SEG64 build's `smtest all` |
| arithmetic, buffers, allocation | the SEG64 build; ASan/UBSan (`CFLAGS="-O1 -g -fsanitize=address,undefined"`) |
| `hayes.c` or the console | `make check` (console scripts in `test/console/*.scr`, `test/console/net.sh`) |
| public header | `examples/` and `tools/` still build; README API reference still true |
| DOS-specific code | `tools/bcbuild.sh TOOLCHAIN OUT [pharlap]` if the Borland kit is available (below) |

Console scripts: lines are typed at the console; `~a`/`~b` pick the modem,
`~w TEXT` waits for TEXT (a timeout fails the script), `~s N` waits N seconds,
`~+` sends the escape, `~q` quits. `#args:` gives console options.

## DOS

- `SM_SEG64` (automatic when `UINT_MAX <= 65535`): 65 000-byte allocation
  cap and smaller rings. `SM_HIGH_SPEED` is 0 for 16-bit builds without
  `SM_DOSX`, leaving out V.32/V.32bis, V.34, V.90 (`#if SM_HIGH_SPEED` guards
  in `protos.c` and the pumps). A Phar Lap build passes `-DSM_DOSX`.
- Build files: `makefile.wat` (Open Watcom: `SYS=dos16` real mode, `SYS=dos32`
  DOS/4GW) and `makefile.bc` (Borland: real mode, or `-DPHARLAP` for bcc286).
  Both run from an empty build directory one level below the root.
- `makefile.bc` compiles `v34.c` with `-Od`: Borland 4.52's `-O2` miscompiles
  it (V.34 fails just after INFO1a). A 32-bit x87 GCC build passes, so it is
  not precision. Re-check if the file changes much.
- `tools/bcbuild.sh` builds and tests under DOSBox, headless. Things it works
  around, which you will hit if you script DOSBox yourself:
  - DOS cuts command lines at 127 characters: compiler options go in
    `TURBOC.CFG` (bcc286 wants the model, `-ml`, on its own command line).
  - DOSBox runs nothing more in a session after a DPMI tool (TLIB) exits:
    one session per step.
  - Borland's 32-bit `MAKE.EXE` crashes in DOSBox: use `MAKER.EXE`.
  - DOSBox writes new file names in upper case, and only flushes a
    redirected file when the program exits.
  - COMMAND.COM cannot redirect stderr. It creates an `IF ... > FILE` target
    even when the condition is false, so test file contents, not existence.
  - bcc286 needs `LIB` set to find `EMU.LIB`.
  - Borland's default stack is 4 KB: programs set `unsigned _stklen = 16384U;`.
- DOSBox is slow: a V.34 `smtest` call (13 s of line time) takes about a
  minute at `-O2`, far longer with everything at `-Od`, and the whole Phar
  Lap run about 15 minutes. Output files appear only when a program exits.
- Checking 16-bit arithmetic without DOS: compile `src/` with
  `clang --target=msp430 -Winteger-overflow -fsyntax-only` (16-bit `int`;
  needs stub system headers) to catch constant overflow. For runtime checks,
  rebuild with `int` replaced by `short` and Clang's
  `-fsanitize=implicit-conversion`. Neither catches library faults like the
  `pow` one; only real 16-bit binaries do.

## CI

`.github/workflows/build.yml`, manual (`workflow_dispatch`, optional
`release_tag` input). Jobs: linux-gcc (static, `make check`), linux-clang,
windows-mingw (x86_64, i686), windows-msvc, dos (Open Watcom dos16/dos32),
dos-borland (real / Phar Lap, needs secret `DOS16_TOOLCHAIN_URL`, optional
`DOS16_TOOLCHAIN_TOKEN`; skips with a notice otherwise), bundle (per-platform
archives, attached to the release when a tag is given). The Windows and
Watcom builds have only ever run in CI.

## Known gaps

- Windows and Watcom binaries have not been run outside CI; DOS has run only
  in DOSBox; no tests against hardware modems yet.
- `SM_START_SKIP_ANSAM` is accepted and ignored.
- The library is single-threaded: shared scratch buffers in the V.42 framer
  (`ec.c`, `ec_lapm.c`) and lazily built tables (`v34map.c`, `v22dem.c`).
- Where the JS fails (V.23/V.29/V.90 on the 2-wire model; V.22, V.22bis and
  V.90 under -40 dBm0 noise) the C fails identically. That is correct for a
  port; improving it means changing the JS behaviour first or deliberately
  diverging, and documenting it in PORTING-NOTES.
