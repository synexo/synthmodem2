# Porting notes

The source of truth is SynthLink's JavaScript (`vendor/src/dsp`, `vendor/src/ec`).
Where this port and the JavaScript disagree, the JavaScript is right. Older C
modem sources were never used.

## Where each JavaScript file went

| C | JavaScript |
|---|---|
| `smcore.c/.h` | Primitives' numerics, LineLevel, the protocol base and events |
| `fsk.c/.h` | Primitives (filters, oscillators), FskCommon, V21, Bell103, V23 |
| `v8.c/.h` | V8, V8Sequencer |
| `hshake.c/.h` | Handshake, AutomodeListen, ClockPair, TwoWire |
| `modem.c` | ModemDSP |
| `protos.c` | Handshake's protocol table |
| `v22.c/.h`, `v22dem.c`, `v22tab.c` | V22, V22Common, V22Demodulator, V22RxRRC |
| `v29.c` | V29 |
| `v32.c`, `v32sup.c`, `v32int.h` | V32, V32bis, V32Startup, V32Preface, SymbolEqualizer, Resync |
| `echo.c` | EchoCanceller |
| `v34.c`, `v34rx.c`, `v34map.c`, `v34int.h`, `v34loc.h` | V34 (split in two for 16-bit compilers), BitFrame, V34Mapper, V34Phase2/3/4 |
| `v90.c`, `v90map.c`, `v90int.h` | V90, V90Mapper, V90Dil, V90Phase2/3/4 |
| `ec.c/.h` | ErrorControl, Stack |
| `ec_link.c` | Bits, Frame, Hdlc, Detect |
| `ec_lapm.c` | Lapm, Xid |
| `ec_comp.c` | V42bis, V42bisDictionary, V44, V44Encoder, V44Decoder |
| `hayes.c` | new: the AT command layer (SynthLink's typed AT line informed +MS/+ES/+DS/+ER/+DR) |

## Conventions

- C89: declarations at block start, `/* */` comments, no VLAs, no variadic
  macros, no `stdint.h`. `-std=c89 -pedantic -Wall -Wextra` is clean.
- `sm_i32` (`i32`) for anything that may pass 32767; `int` only for what fits 16
  bits. JS Numbers are `double`; values past 2^31 (V.34/V.90 ring counts) stay
  in doubles, with `fmod` and `ldexp` where the JS used `%` and shifts.
- `Math.round` is `JSROUND`/`IROUND` (`floor(x + 0.5)`). JS sorts are stable, so
  the port uses stable insertion sorts. `null` is -1 or a `have_` flag;
  `Infinity` is `HUGE_VAL`, tested with `FINITE()`.
- Protocols are an `sm_proto` with an ops table; events go through
  `sm_proto_emit`. The handshake never frees a protocol inside its own call: it
  detaches it to a dead list and reaps it at the next top-level entry.
- JS wall-clock timers became counts of transmitted samples, so a call is
  identical in real time and in lockstep.
- No mutable global state: what the JS kept per process (V.34's front end, the
  nearest-point grids) is per modem here, so modems run side by side in one
  process. Statics left are constant tables built once and scratch buffers.

## Deliberate differences from the JavaScript

None changes what is sent or decoded:

- V.32 and V.34 build their long training runs a symbol at a time and keep
  transmit symbols in a ring; their start-up receivers drop samples the hunt
  can no longer reach. The JS builds whole runs and keeps everything. Both are
  for memory, the second for 16-bit segments.
- V.90: `bps()` reports `round(rate)`. The digital DIL-descriptor branch the JS
  never takes is not ported, nor the unused `_dilMatches`/`dilExpect`. The
  `renegotiate`, `cpError` and `mpError` events are logged only: nothing in
  the JS modem acts on them (SynthLink's development SIP tool only notes the
  first). V.90 emits no `retrained`, as in the JS.

## 16-bit builds

One switch, `SM_SEG64`, holds every object to one 64 KiB segment. It is on
automatically wherever `int` is 16 bits, and `-DSM_SEG64=1` turns it on for a
32-bit host so those limits can be tested there. Under it:

- `SM_NEWN`, `sm_alloc` and `sm_realloc` abort on anything over 65 000 bytes.
  `SM_NEWN` multiplies in `unsigned long`, because the product in a 16-bit
  `size_t` would wrap to a small block instead of failing.
- The rings shrink to one segment each: ClockPair's to 1 s, the echo
  canceller's to 8192 `float` samples with a 4000-sample reach, V.34's receive
  window to 7680 samples (it trims what its hunt can no longer reach).
- V.34's probe table is kept in four 40 KB pieces (in every build: the values
  are the same).

`SM_HIGH_SPEED` (V.32/V.32bis, V.34, V.90) is on unless `SM_SEG64` is on
without `SM_DOSX`. Those protocols need 330-550 KB of heap per modem (measured
peak: V.32bis 330, V.34 470, V.90 550; V.22bis 95), so real mode leaves them
out and a 16-bit build under a DOS extender (`-DSM_DOSX`, e.g. Phar Lap's
286|DOS-Extender) carries them. `sm_modem_new` drops what a build lacks from
the lists it negotiates, so V.8 never offers it.

With `-DSM_SEG64=1 -DSM_DOSX` on Linux, every C-C call (plain, 2-wire, under
-40 and -50 dBm0 of noise) gives the same result line as the unconstrained
build, to the 20 ms block, and the C-JS interop calls on V.32bis, V.34 and
V.90, with retrains, renegotiation, the 2-wire model and bulk transfers, match
the unconstrained build's too.

V.34 was one file of 3400 lines. Borland C++ refused it ("Too much global
data defined in file": a per-file limit its 16-bit compilers have), so it is
now `v34.c` (front end, Phase 2, transmitter) and `v34rx.c` (receiver, MP,
retrains, the operations), sharing `v34loc.h`. Names that crossed the split
took a `v34i_` prefix. The C-C and C-JS results are bit-identical to before.

Names that 16-bit compilers reserve (`far`, `near`, `interrupt`) are no longer
used as identifiers.

### What checks the 16-bit code

- **Constant expressions.** `clang --target=msp430` (a target with 16-bit
  `int`) with `-Winteger-overflow` over every source. This found the one real
  bug: V.8's `MS(x)` computed `x * SR` in `int` (5000 * 8000), so every V.8
  timer expired at once on a 16-bit build. Constant folding hid it from the
  earlier simulation.
- **Runtime arithmetic.** The library compiled with `int` as `short` (after
  the system headers, `sm_i32` kept at 32 bits), every 16-bit multiply,
  shift, add and subtract wrapped in a range check, and Clang's
  implicit-truncation sanitizer on. Every protocol's call runs clean,
  V.34 and V.90 included.
- **Real 16-bit binaries.** Borland C++ 4.52 builds, real mode and Phar Lap
  286, run in DOSBox (`tools/bcbuild.sh`). They found two faults the
  simulations could not, because neither is in our code:
  - Borland's 16-bit `pow()`, as run under DOSBox, drops the fraction of an
    exponent past 1: `pow(2, 3.375)` gives 8. V.34 sized its shell map from
    `ceil(2^(K/8))`, got 8 rings for 11, and its ring search never ended.
    V.22's one-block-late connect came from the same fault. Real mode and
    DOSBox's two CPU cores all give it. `exp`, `log`, `sin`, `cos`, `atan2`
    and `sqrt` agree with glibc to the last digit or so; `fmod` loses digits
    only far beyond the phases the modem keeps. The library calls `sm_pow`,
    which is plain `pow` everywhere except Borland's 16-bit builds, where
    non-integer powers go through `exp` and `log`.
  - Borland's `-O2` miscompiles `v34.c`: the call goes wrong just after
    INFO1a. A 32-bit x87 GCC build (`-m32 -mfpmath=387`, at -O0 and -O2)
    passes, so 80-bit precision is not the cause. `makefile.bc` builds that
    one file with `-Od`.

  With both handled, every protocol's `smtest` call under Phar Lap gives the
  same result line as the Linux build, to the 20 ms block.

## Verification

- `test/js/interop.js`: the C modem against the JS ModemDSP in lockstep, with
  JS timers on a virtual clock. A port is right when C-JS gives the same result
  line as JS-JS (`jsjs`): the same connect time to the 20 ms block, the same
  rate, the same bulk-transfer time.
- `build/smtest PROTO|all`: C-C calls, with received audio cut into random
  chunks (1-60 samples) to exercise block-size independence.
- `test/console/*.scr` through `smconsole`: the AT layer end to end.
- AddressSanitizer, UBSan and Valgrind on C-C calls and C-JS interop,
  including the retrain and renegotiation paths.
