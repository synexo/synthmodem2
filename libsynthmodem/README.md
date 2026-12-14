# libsynthmodem

A software modem in portable C89: the SynthLink JavaScript modem ported to a
library, with a Hayes AT command layer in front of it. It turns 8 kHz line audio
into a byte stream and back. You build the transport around it: a virtual COM
port, a TCP socket, a pipe, a telnet or SIP gateway, a sound card.

| Protocol | Rates (bit/s) | Notes |
|---|---|---|
| V.21, Bell 103 | 300 | FSK |
| V.23 | 1200 / 75 | FSK |
| V.22, V.22bis | 1200, 2400 | QAM; V.22bis retrains |
| V.29 | 9600 | started directly (no V.8 code point) |
| V.32, V.32bis | 4800 - 14 400 | trellis, echo canceller, retrain and rate renegotiation |
| V.34 | 2400 - 33 600 | full Phase 1-4 start-up, retrain, renegotiation |
| V.90 | 28 000 - 56 000 down, V.34 up | digital (answer) and analogue (call) ends |

Calls start with V.8 negotiation or V.25 automode probing, and run V.42 (LAPM)
error control with V.42bis or V.44 compression. A 2-wire line model (hybrid
echo and loss) can sit at the modem's edge for testing.

## Architecture

```
            your application (a serial port, a socket, a terminal, a BBS door)
                 |  bytes, AT commands                ^  bytes, result codes
                 v                                    |
  +-------------------------------------------------------------------------+
  | sm_hayes    hayes.c   AT parser, S registers, +++ escape, result codes, |
  |                       DCD/RI/CTS, profiles; owns at most one sm_modem   |
  +-------------------------------------------------------------------------+
                 |  payload bytes                     ^  events, received bytes
                 v                                    |
  +-------------------------------------------------------------------------+
  | sm_modem    modem.c   20 ms block staging, 2-wire model, silence and    |
  |                       carrier-loss hang-up, phase reports              |
  |  +--------------------------------------------------------------------+ |
  |  | handshake  hshake.c  V.8 (v8.c) or V.25 automode probing, picks    | |
  |  |                      and starts the pump, swaps it on fallback     | |
  |  +--------------------------------------------------------------------+ |
  |  | error control  ec.c  V.42 LAPM detection and framing (ec_link.c,   | |
  |  |                      ec_lapm.c), V.42bis / V.44 (ec_comp.c)        | |
  |  +--------------------------------------------------------------------+ |
  |  | pump: one sm_proto, an ops table (smcore.h)                        | |
  |  |   fsk.c       V.21, Bell 103, V.23                                 | |
  |  |   v22*.c      V.22, V.22bis                                        | |
  |  |   v29.c       V.29                                                 | |
  |  |   v32*.c      V.32, V.32bis (+ echo.c, the echo canceller)         | |
  |  |   v34*.c      V.34 Phases 2-4, data, retrain, renegotiation        | |
  |  |   v90*.c      V.90, built on the V.34 pump for its upstream        | |
  |  +--------------------------------------------------------------------+ |
  +-------------------------------------------------------------------------+
                 |  float samples, 8 kHz              ^  float samples
                 v                                    |
            the line: your audio path (sound card, RTP, G.711 trunk, a TCP link)
```

- **No I/O and no clock.** Every layer is driven by the audio you pass in and
  ask for. Every timer (V.8 windows, S7, S12's guard time, V.42's T401)
  counts transmitted samples. So a call is the same, to the sample, in real
  time, faster than real time (tests run whole calls in a second or two), or
  on a machine too slow for real time.
- **Callbacks.** Events (connect, data, failure, phase changes) are delivered
  synchronously from inside `sm_modem_tx`, `sm_modem_rx` or the
  `sm_hayes_*` call that caused them. You may call `sm_modem_write` (or
  `sm_hayes_from_dte`) from a callback; do not free the modem from one.
- **Instances.** Each `sm_modem` and `sm_hayes` holds all of its state, so any
  number run side by side in one process. The library is not thread-safe:
  the logger is global, a few constant tables are built on first use, and the
  V.42 framer shares a scratch buffer. Drive all modems from one thread, or
  serialise calls into the library.
- **Memory.** Everything is allocated in `sm_modem_new` and during the
  handshake, and freed by `sm_modem_free`. Allocation failure aborts (the
  library has no partial states to unwind to). Peak heap per modem:
  V.22bis about 95 KB, V.32bis 330 KB, V.34 470 KB, V.90 550 KB.
- **Sources of truth.** `src/` is a port of SynthLink's JavaScript modem
  (`vendor/src/dsp`, `vendor/src/ec`); docs/PORTING-NOTES.md maps each C file
  to its JavaScript original and lists the conventions and the deliberate
  differences.

### DOS builds

The same sources build for 16-bit DOS. What changes there, all automatic:

| | 32-bit builds | 16-bit real mode | 16-bit DOS extender (`-DSM_DOSX`) |
|---|---|---|---|
| Protocols | all | V.21, Bell 103, V.23, V.22, V.22bis, V.29 | all |
| Largest allocation | unlimited | 65 000 bytes (`SM_SEG64`) | 65 000 bytes |
| Ring buffers | full size | one segment each | one segment each |
| Memory model | flat | large (far data) | large, protected mode, up to 16 MB |
| `pow()` | the C library's | `sm_pow` (exp/log) on Borland | the same |
| Networked console | yes | no sockets | no sockets |

- `SM_SEG64` is on wherever `int` is 16 bits. It caps every allocation at one
  64 KB segment and shrinks the rings to fit (ClockPair's to 1 s, the echo
  canceller's to 8192 samples, V.34's receive window to 7680 samples).
  `-DSM_SEG64=1` turns the same limits on in a 32-bit build, so they can be
  tested on Linux; results there are bit-identical to the normal build.
- `SM_HIGH_SPEED` decides whether V.32/V.32bis, V.34 and V.90 are compiled
  in. It is off only for 16-bit builds without `SM_DOSX`, because two such
  modems need more than real mode's 640 KB. When they are left out,
  `sm_protocol_available()` says so, V.8 never offers them, and `AT+MS`
  answers ERROR to them.
- The library uses `sm_i32` for anything that can pass 32767, so it is
  correct with a 16-bit `int`. Code calling it should do the same for sample
  counts, byte counts and rates (`sm_modem_bps` returns `sm_i32`: print it
  with `%ld` and a `(long)` cast).
- A queue is one segment too, so a 16-bit build holds at most about 64 KB of
  unsent payload per modem, and writing past that aborts. Pace writes with
  `sm_modem_tx_pending` or `sm_hayes_dte_room`, as you should anyway.
- Use a large stack: Borland's default is 4 KB. The tools set
  `unsigned _stklen = 16384U;`.
- The modem is floating point throughout. Whether a DOS machine keeps up in
  real time depends on its FPU; the calls are correct either way.
- File names are 8.3 (`synthmdm.h`, `synthmdm.lib`, `smcons.exe`).

## Using the library

Include `synthmdm.h` and link the library (`libsynthmodem.a`,
`synthmodem.lib` with MSVC, `synthmdm.lib` on DOS) and the maths library.

```
cc -Iinclude myapp.c build/libsynthmodem.a -lm
```

There are two ways in:

- **`sm_modem`**, the modem alone. You decide when to start a call and in
  which role, you move the audio, and you get connect, data and hang-up events.
  Use it inside a gateway or emulator that has its own call control.
- **`sm_hayes`**, the modem behind AT commands. Existing terminal and BBS
  software talks to it as to a Hayes modem; you supply the line (dial,
  answer, hang up, audio) and the DTE (bytes in and out).

`examples/` holds two complete programs, built by `make` and run by
`make check`: `loopback.c` (two `sm_modem`s back to back) and `hayes2.c`
(two `sm_hayes` modems, one dialling the other, as an exchange would connect
them). `tools/smcons.c` is a fuller example: the interactive console, with a
TCP line between two processes.

### Example: the modem alone

From `examples/loopback.c`. Two modems in one process, A calling, B
answering; their transmit audio is each other's receive audio.

```c
#include <stdio.h>
#include <string.h>
#include "synthmdm.h"

typedef struct { const char *name; sm_modem *m; int up; } end;

static void on_event(void *ctx, const sm_modem_event *e)
{
    end *x = (end *)ctx;
    if (e->type == SM_EVT_CONNECTED) {
        printf("%s: CONNECT %ld %s\n", x->name, (long)e->info->bps, sm_protocol_name(e->info->protocol));
        x->up = 1;
    } else if (e->type == SM_EVT_DATA) {
        fwrite(e->data, 1, (size_t)e->len, stdout);
        if (x->name[0] == 'B') sm_modem_write(x->m, e->data, e->len);   /* B echoes */
    } else if (e->type == SM_EVT_FAILED || e->type == SM_EVT_CARRIER_LOST) {
        printf("%s: %s\n", x->name, e->reason ? e->reason : "");
    }
}

int main(void)
{
    static end A = { "A" }, B = { "B" };
    sm_config cfg;
    float a2b[SM_BLOCK], b2a[SM_BLOCK];
    long blk;
    int sent = 0;

    sm_config_default(&cfg, SM_V34);     /* advertise V.34 only; see sm_config_set_list */
    A.m = sm_modem_new(SM_ORIGINATE, &cfg, on_event, &A);
    B.m = sm_modem_new(SM_ANSWER, &cfg, on_event, &B);
    sm_modem_start(A.m, 0);
    sm_modem_start(B.m, 0);

    for (blk = 0; blk < 50L * 30; blk++) {         /* 30 s of line time, 20 ms a step */
        sm_modem_tx(A.m, a2b, SM_BLOCK);           /* what A puts on the line ...  */
        sm_modem_tx(B.m, b2a, SM_BLOCK);
        sm_modem_rx(B.m, a2b, SM_BLOCK);           /* ... is what B hears          */
        sm_modem_rx(A.m, b2a, SM_BLOCK);
        if (A.up && B.up && !sent) { sm_modem_write(A.m, (const sm_u8 *)"hello\r\n", 7); sent = 1; }
    }
    sm_modem_free(A.m);
    sm_modem_free(B.m);
    return 0;
}
```

With a real line, call `sm_modem_tx` when your audio device wants samples and
`sm_modem_rx` when it has them. Blocks may be any size, and the two
directions need not alternate, but the modem's notion of time is the number
of samples transmitted, so keep both directions flowing at the line's rate.
For 16-bit PCM use `sm_s16_to_float` and `sm_float_to_s16`; for G.711 lines,
`sm_linear_to_ulaw` and the others.

### Example: behind AT commands

From `examples/hayes2.c`, shortened. The application plays the telephone
exchange: `dial` rings the other modem, `answer` tells the caller the line is
up, and the main loop carries audio while a modem is off hook.

```c
static int on_dial(void *ctx, const char *number)        /* ATD<number> */
{
    port *p = ctx;
    ringing = p->other;
    sm_hayes_ring(p->other->h);            /* repeat every 6 s until answered      */
    return SM_LINE_RINGING;                /* or SM_LINE_UP, or SM_LINE_FAIL       */
}
static int on_answer(void *ctx)                           /* ATA, or S0 auto-answer */
{
    port *p = ctx;
    if (ringing == p) { ringing = NULL; line_up = 1; sm_hayes_line_up(p->other->h); }
    return 1;
}
static void on_hangup(void *ctx)                          /* ATH, or a dropped call */
{
    port *p = ctx;
    if (line_up) { line_up = 0; sm_hayes_line_dropped(p->other->h); }
}
static void to_dte(void *ctx, const sm_u8 *d, sm_i32 n)  /* echo, result codes, data */
{
    fwrite(d, 1, (size_t)n, stdout);
}

sm_hayes_io io = { on_dial, on_answer, on_hangup, to_dte, NULL };
A.h = sm_hayes_new(&io, &A);
B.h = sm_hayes_new(&io, &B);
sm_hayes_from_dte(B.h, (const sm_u8 *)"ATS0=1\r", 7);         /* B auto-answers */
sm_hayes_from_dte(A.h, (const sm_u8 *)"ATDT5551234\r", 12);

for (;;) {                                                    /* every 20 ms */
    for (k = 0; k < 2; k++)
        if (sm_hayes_offhook(P[k].h)) sm_hayes_tx(P[k].h, out[k], SM_BLOCK);
        else { memset(out[k], 0, sizeof out[k]); sm_hayes_tick(P[k].h, 20); }
    for (k = 0; k < 2; k++)
        if (sm_hayes_offhook(P[k].h))
            sm_hayes_rx(P[k].h, line_up ? out[1 - k] : silence, SM_BLOCK);
}
```

Once `CONNECT` has gone to the DTE, bytes given to `sm_hayes_from_dte` go
down the line, received bytes come out of `to_dte`, and `+++` with its guard
times returns to command mode. Stop sending payload while
`sm_hayes_dte_room()` is 0 (or `sm_hayes_cts()` is false). For a virtual
serial port, `sm_hayes_dcd()` and `sm_hayes_ri()` give circuits 109 and 125.

A call can also be a data call, where the line is already a byte stream (a
telnet or TCP connection) and no modem runs. Return `SM_LINE_RINGING` from
`dial`, or `SM_LINE_DATA` from `answer`, then call `sm_hayes_data_up(h, bps)`
once the connection is made. Payload then goes out through the `to_line`
callback, and bytes received from the far end go in with
`sm_hayes_from_line()`. Keep calling `sm_hayes_tick()` (or the audio calls)
every 20 ms so that guard times, S7 and queued payload move on. `+++`, `ATO`,
`ATH` and `sm_hayes_line_dropped()` work as for an audio call.

## API reference

Everything public is in `include/synthmdm.h`. Names start with `sm_` /
`SM_`. Integer types: `sm_i32`/`sm_u32` (32 bits on every platform),
`sm_i16`, `sm_u8`.

### Protocols and configuration

| | |
|---|---|
| `sm_protocol` | `SM_V21 SM_BELL103 SM_V22 SM_V22BIS SM_V23 SM_V29 SM_V32 SM_V32BIS SM_V34 SM_V90`, `SM_NONE` |
| `sm_protocol_name(p)` / `sm_protocol_from_name(s)` | `"V22bis"` and back (case-insensitive; `SM_NONE` if unknown) |
| `sm_protocol_available(p)` | 0 if this build left the protocol out (16-bit real mode) |
| `sm_config_default(&c, p)` | SynthLink's defaults, advertising and preferring `p` alone |
| `sm_config_set_list(&c, list, n)` | advertise and prefer several, best first: V.8 picks the best both ends share |
| `sm_version()` | version string |

`sm_config` fields you are most likely to set (the rest are documented in the
header and default sensibly):

| Field | Meaning |
|---|---|
| `prefs[]`, `nprefs`; `modes[]`, `nmodes` | preference order and the modes advertised in V.8 (set by the two functions above) |
| `enable_v8` | 0: skip V.8 and use the protocol's own start-up (V.25 automode on the answer side) |
| `force` | start this protocol directly, no negotiation (`SM_NONE` normally) |
| `ec_enabled` | V.42 LAPM error control (default 1) |
| `compression` | `SM_COMP_BOTH` (V.44 preferred, else V.42bis), `SM_COMP_V44`, `SM_COMP_V42BIS`, `SM_COMP_NONE` |
| `two_wire.enabled`, `.near_loss_db`... | put a 2-wire line model (hybrid echo, loss, delay) at the modem's edge |
| `carrier_loss_ms` | how long carrier may drop before hang-up (S10, default 1400) |
| `silence_hangup_packets` | 20 ms blocks of silence before hang-up (default 750: 15 s) |
| `v34_rate`, `v90_rate` | cap the V.34 / V.90 rate (0: best the line allows) |

### The modem

| Function | |
|---|---|
| `sm_modem_new(role, &cfg, cb, ctx)` | `SM_ORIGINATE` or `SM_ANSWER`; the config is copied |
| `sm_modem_start(m, opts)` | begin: the originator listens for answer tone and runs V.8, the answerer sends ANSam. `SM_START_SKIP_V8` goes straight to V.25 automode probes (`SM_START_SKIP_ANSAM` is accepted and has no effect yet) |
| `sm_modem_tx(m, out, n)` | fill `out` with the next `n` samples to transmit |
| `sm_modem_rx(m, in, n)` | hand over `n` received samples |
| `sm_modem_write(m, d, n)` | queue payload; returns `n`, or 0 before `SM_EVT_CONNECTED` |
| `sm_modem_tx_pending(m)` | payload bytes still queued: pace your writes with it (the queue grows as needed, to about 64 KB on 16-bit builds) |
| `sm_modem_connected(m)`, `sm_modem_protocol(m)`, `sm_modem_bps(m)` | state of the call |
| `sm_modem_retrain(m)` | ask for a retrain (V.22bis, V.32bis, V.34, V.90); 0 if the protocol cannot |
| `sm_modem_renegotiate(m, bps)` | ask for a new rate (V.32bis, V.34, V.90); 0 if it cannot |
| `sm_modem_stop(m)`, `sm_modem_free(m)` | end the call; free everything |

Events arrive at `cb(ctx, &event)`:

| `event.type` | Fields | Meaning |
|---|---|---|
| `SM_EVT_PHASE` | `phase->protocol`, `phase->phase` (1-5), `phase->signal` | the signal on the line changed (`"ANSam"`, `"CM"`, `"p4-mp"`, `"data"`...) |
| `SM_EVT_CONNECTED` | `info->protocol`, `info->bps`, `info->error_control` (`"LAPM"`/`"NONE"`), `info->compression` (`"V.44"`, `"V.42bis"` or NULL) | data mode; you may write |
| `SM_EVT_DATA` | `data`, `len` | received payload (error-corrected and decompressed when V.42 is on) |
| `SM_EVT_FAILED` | `reason` | the handshake gave up |
| `SM_EVT_CARRIER_LOST` | `reason` | the far end went away in data mode |
| `SM_EVT_SILENCE_HANGUP` | | 15 s of silence on the line |

The pointers in an event are valid only during the callback.

### Audio helpers and logging

| | |
|---|---|
| `SM_SAMPLE_RATE` (8000), `SM_BLOCK` (160 samples, 20 ms) | the modem's rate and native block |
| `sm_s16_to_float(in, out, n)`, `sm_float_to_s16(in, out, n)` | 16-bit PCM, 32768 = 1.0 (+3.17 dBm0), clipped to the 16-bit range |
| `sm_linear_to_ulaw(x)`, `sm_ulaw_to_linear(u)`, `sm_linear_to_alaw(x)`, `sm_alaw_to_linear(a)` | G.711, one sample at a time |
| `sm_set_logger(fn, ctx, level)` | `fn(ctx, level, tag, msg)` for messages at or below `level` (`SM_LOG_ERROR` ... `SM_LOG_TRACE`); global |

### The AT layer

| Function | |
|---|---|
| `sm_hayes_new(&io, ctx)` | `io` holds your callbacks (below); `ctx` is passed to each |
| `sm_hayes_set_config(h, &cfg)` | the base configuration calls start from; AT commands change only what they name, `AT&F`/`ATZ` return to it |
| `sm_hayes_config(h)` | the configuration the next call will use |
| `sm_hayes_from_dte(h, d, n)` | bytes from the user: commands in command mode, payload online |
| `sm_hayes_dte_room(h)`, `sm_hayes_cts(h)` | room in the payload queue; CTS (circuit 106) |
| `sm_hayes_ring(h)` | an incoming ring cycle (call it every ~6 s while ringing); S0 decides auto-answer |
| `sm_hayes_caller_id(h, number, name, month, day, hour, minute)` | caller ID, after the first ring: shown under `+VCID=1` or `2` |
| `sm_hayes_dtr(h, on)` | DTR from the DTE, for a serial port; acts per `AT&D` |
| `sm_hayes_line_up(h)` | the number this modem dialled has answered |
| `sm_hayes_line_busy(h)`, `sm_hayes_line_dropped(h)` | busy tone heard; the far end or the line went away |
| `sm_hayes_tx(h, out, n)`, `sm_hayes_rx(h, in, n)` | audio, while `sm_hayes_offhook(h)`; the same contract as the modem's |
| `sm_hayes_tick(h, ms)` | time passing while on hook (no audio flows then) |
| `sm_hayes_offhook(h)`, `sm_hayes_online(h)` | off hook; in data mode rather than command mode |
| `sm_hayes_dcd(h)`, `sm_hayes_ri(h)` | circuits 109 (per `AT&C`) and 125 |
| `sm_hayes_modem(h)` | the `sm_modem` of the current call, or NULL: for `sm_modem_bps` and the like |
| `sm_hayes_data_up(h, bps)` | a data call has connected: `CONNECT bps` (plain `CONNECT` when `bps` is 0) |
| `sm_hayes_from_line(h, d, n)` | bytes from the far end of a data call; passed to the DTE while online |
| `sm_hayes_data_call(h)` | non-zero while the current call is a data call |
| `sm_hayes_speaker(h, &m, &l)` | the `ATM` and `ATL` settings, for an application that plays the call's audio |
| `sm_hayes_flow(h)` | the `AT&K` setting (0 none, 3 RTS/CTS, 4 XON/XOFF), for an application to apply to its serial port |
| `sm_hayes_sreg(h, n)` | an S register's value, -1 if there is none; S6, S8 and S11 time an application's dialling sounds |
| `sm_hayes_set_dte_rate(h, bps)` | the serial rate the DTE port is locked at (0, the default, for none), which `ATW0` and `ATW1` report in CONNECT |
| `sm_hayes_profile_get(h, which, buf, len)` | a stored profile (0 or 1), or the active one (-1), as AT command text that rebuilds it from factory settings |
| `sm_hayes_profile_set(h, which, text)` | load stored profile 0 or 1 from such text (no output; dialling and the like are refused) |
| `sm_hayes_power_on(h)`, `sm_hayes_set_power_on(h, which)` | the `AT&Y` profile |
| `sm_hayes_reset(h)` | hang up and load the power-on profile, as at power-on |
| `sm_hayes_free(h)` | |

`sm_hayes_io` callbacks:

| Callback | Called for | Return |
|---|---|---|
| `int dial(ctx, number)` | `ATD`: seize the line and call `number` (the dial string, less a leading `T`/`P`; it can be a host name) | `SM_LINE_UP` (connected now), `SM_LINE_RINGING` (call `sm_hayes_line_up` later) or `SM_LINE_FAIL` (NO DIALTONE) |
| `int answer(ctx)` | `ATA`, or auto-answer: go off hook | 0 if the line can't be taken, 1 for an audio call, `SM_LINE_DATA` for a data call |
| `void hangup(ctx)` | `ATH`, carrier loss, a failed call: go on hook | |
| `void to_dte(ctx, d, n)` | echo, result codes, received payload | |
| `void event(ctx, ev)` | optional (NULL): every `sm_modem` event of the call underneath | |
| `sm_i32 to_line(ctx, d, n)` | optional (NULL): payload to send on a data call | how many bytes were taken; the rest waits |
| `void profile_saved(ctx)` | optional (NULL): `AT&W` or `AT&Y` changed the stored profiles, to keep them for the next run | |

## AT commands

A summary; the [AT command reference](docs/atcmds.md) has every command,
S register and result code in detail, and the [protocol reference](docs/protos.md)
the modulations, V.8, V.42, V.42bis and V.44 underneath.

| Command | |
|---|---|
| `ATD<string>` | dial (`T`/`P` prefix ignored, `;` tolerated). The string goes to your `dial()` as is, so it can be a host name |
| `ATA` | answer |
| `ATH` / `ATH0` | hang up |
| `ATO` / `ATO1` | back to data mode / and retrain first |
| `+++` | escape to command mode (S2, with S12's guard time either side) |
| `ATZ0/1`, `AT&W0/1`, `AT&Y0/1` | load or store profile 0 or 1; pick the power-on profile, which a plain `ATZ` loads |
| `AT&F`, `AT&V` | factory profile; show the active and both stored profiles |
| `ATM0-3`, `ATL0-3` | speaker off, on until carrier, always, on after dialling until carrier; volume. Kept for the application, which plays the audio if it can |
| `ATE`, `ATV`, `ATQ`, `ATX0-4` | echo, verbose, quiet, result-code set |
| `ATI0` `ATI3` `ATI4` | product, version, protocols in this build |
| `ATSn=v`, `ATSn?` | S0 to S31. S0 auto-answer rings, S2 escape, S3/S4/S5 CR/LF/BS, S7 connect timeout, S10 carrier-loss delay, S12 guard time; the rest are kept and stored with the profile |
| `AT&C0/1` | DCD always on / follows the carrier |
| `AT&D0-3` | when the application reports DTR off (`sm_hayes_dtr`): ignore, command mode, hang up (default), hang up and reset |
| `AT&K0/3/4` | flow control none, RTS/CTS (default), XON/XOFF. Kept for the application, which sets up its serial port |
| `ATW0-2` | CONNECT reports the locked serial rate; the same after `CARRIER <rate>` and `PROTOCOL: LAPM` or `NONE`; the line rate (default). With no locked rate, CONNECT always gives the line rate |
| `AT+MS=<carrier>[,<automode>[,<min>[,<max>]]]` | V.250 modulation: `B103 V21 V22 V22B V23C V29 V32 V32B V34 V90`. Automode 1 negotiates downward from the carrier with V.8 |
| `AT+ES=1` / `AT+ES=3,0,2` | buffered only / V.42 with detection |
| `AT+DS=0/3`, `AT+DS44=0/3` | V.42bis / V.44 off or on |
| `AT+ER=1`, `AT+DR=1` | `+ER:` and `+DR:` reports before CONNECT |
| `AT+VCID=n`, `AT#CID=n` | caller ID between the first and second ring: 0 off, 1 as `DATE`, `TIME`, `NMBR` and `NAME` lines, 2 as the MDMF message in hex; kept in a profile |
| `AT+GMI` `+GMM` `+GMR` `+GCAP` | identification |
| `AT+SMRN[=<bps>]` | (this library) renegotiate the running call's rate |

Result codes: `OK CONNECT RING NO CARRIER ERROR NO DIALTONE BUSY`, verbose or
numeric (`CONNECT <rate>` gives 5, 10, 11, 12, 13, 14 or 15 for the classic
rates, else 1). `&S &Q &R` and the dial-mode commands (`P T`) are
accepted and ignored. In online command mode, received data is discarded,
as a Hayes modem does.

## The console

`smconsole` (`smcons.exe` on DOS) runs two AT modems, A and B, on a simulated
line. Dialling from one rings the other.

```
smconsole            type at modem A; ~b switches to B, ~a back
smconsole --echo     B auto-answers and echoes: ATDT1 then type
smconsole --phases --noise -50 --twowire      handshake phases, a worse line
```

Typed at the start of a line: `~a`/`~b` choose the modem, `~+` sends the
escape with its guard times, `~w TEXT` waits until the modem has printed
TEXT, `~s N` lets N seconds pass, `~q` quits. Piped input runs as fast as the
CPU allows, so scripts such as `test/console/*.scr` are tests.

**Two instances, one call.** With a network line, each `smconsole` drives one
modem and the telephone line between them is a TCP connection, on one machine
or across a network (not on DOS, which has no sockets):

```
smconsole --listen 6400              this one answers calls on port 6400 (ATA, or ATS0=1)
smconsole --net                      then ATDT otherhost:6400 (default port 6400)
smconsole --peer otherhost:6400      any number dialled goes there: ATDT5551234
smconsole --listen 6400 --echo       an auto-answering echo to call
```

The line carries 16-bit audio in 20 ms blocks, in lockstep: each end waits
for the other's block of the same instant, so the call is exactly what it
would be inside one process, whatever the link's delay, only slower when the
link is slow. A listener that is already on a call (or off hook) answers a
second caller with BUSY, and a refused connection gives NO CARRIER.

## Building

**Prebuilt, from GitHub Actions**: *Actions → Build → Run workflow* builds every
target. Linux (GCC, static) and Windows (MSVC) run the tests on the way; Clang
builds and tests as a second compiler. Each target is an artifact, and a
*libsynthmodem-bundles* artifact holds one archive per platform (binaries,
library, `synthmdm.h`, README, LICENSE, NOTICE). Give the run an existing
release tag and the archives are attached to that release too.

| Archive | Built with | Holds |
|---|---|---|
| `linux-x86_64` | GCC, static | `smconsole smtest smpeer ecpeer`, `libsynthmodem.a` |
| `windows-x86_64-mingw`, `windows-i686-mingw` | MinGW-w64, static | the same as `.exe`, `libsynthmodem.a` |
| `windows-x86_64-msvc` | Visual C++ | the same as `.exe`, `synthmodem.lib` |
| `dos16` | Open Watcom, real mode | `smcons.exe smtest.exe`, `synthmdm.lib` (low-speed protocols) |
| `dos32` | Open Watcom, DOS/4GW | the same, every protocol, with `DOS4GW.EXE` |
| `dos16-borland` | Borland C++, real mode | `smcons.exe smtest.exe`, `synthmdm.lib` (low-speed protocols); needs the toolchain secret, see below |
| `dos16-pharlap` | Borland C++, Phar Lap 286 | the same, every protocol, with the extender's `RUN286.EXE` and `DOSCALLS.DLL` |

**Linux, macOS, BSD; Windows with MSYS2/MinGW**: `make`, then `make check`
(`make LDFLAGS=-static` for self-contained binaries).

**Cross-building for Windows**:
`make CC=x86_64-w64-mingw32-gcc AR=x86_64-w64-mingw32-ar EXE=.exe BUILD=build-win`.
With Visual C++ (from a developer prompt; the workflow's `windows-msvc` job
does the same): `cl /O2 /Iinclude /Isrc src\*.c tools\smcons.c /Fe:smconsole.exe`.

**DOS** builds three ways, all from an empty build directory with 8.3 file
names, so the tree also builds on DOS itself:

```
wmake -f ../makefile.wat               Open Watcom, 16-bit real mode: the low-speed protocols
wmake -f ../makefile.wat SYS=dos32     Open Watcom, 32-bit DOS/4GW: every protocol
make -f ..\makefile.bc                 Borland C++ 4.5x, 16-bit real mode: the low-speed protocols
make -f ..\makefile.bc -DPHARLAP       Borland C++ with Phar Lap 286|DOS-Extender: every protocol
```

Real mode has 640 KB in all. A 16-bit build keeps every allocation within
one 64 KB segment (`SM_SEG64`, automatic where `int` is 16 bits) and sizes its
rings to match, and the low-speed protocols (V.21, Bell 103, V.23, V.22,
V.22bis, V.29) then take under 100 KB of heap a modem. V.32bis takes about
330 KB, V.34 470 KB and V.90 550 KB, so with two modems in one program they
need extended memory. A 16-bit DOS extender provides it to the same
large-model code. Phar Lap's 286|DOS-Extender, which MajorBBS was built
on, runs it in 16-bit protected mode with up to 16 MB. Build with `-DSM_DOSX`
(which `-DPHARLAP` sets) and every protocol is in. Without it, a 16-bit build
leaves V.32/V.32bis, V.34 and V.90 out by itself (`SM_HIGH_SPEED`). It never
offers them in V.8, and it answers ERROR to them in `+MS`. The 32-bit
DOS/4GW build is the other route to every protocol. The modem is floating
point throughout, so whether a machine keeps up in real time depends on its
FPU.

`tools/bcbuild.sh TOOLCHAIN OUTDIR [pharlap]` builds the Borland targets
from Linux in DOSBox, headless, and runs `smtest` on every protocol and the
console scripts there. TOOLCHAIN holds `BC45\` and `RUN286\`. The workflow's
`dos-borland` job does the same when the repository has a
`DOS16_TOOLCHAIN_URL` secret, the URL of a zip of that directory (with an
optional `DOS16_TOOLCHAIN_TOKEN` sent as a bearer token). It skips otherwise,
because neither Borland C++ nor the Phar Lap SDK may be redistributed, so
neither belongs in a public repository. The Phar Lap artifact carries
`RUN286.EXE` and `DOSCALLS.DLL` beside the programs, as they need to run.
Check that your licence allows that before publishing it.

## Tests

- `make check`: data calls through the AT layer (`test/hdata.c`), profiles
  (`test/hprof.c`), then a full call on every protocol between two C modems (V.8,
  training, V.42, a banner and an echo), then the two examples, then the
  console scripts in
  `test/console/` (every `+MS` carrier, answer, busy, S7 timeout, escape and
  `ATO`, retrain, renegotiation, result-code formats), then two console
  processes calling each other over TCP (V.90 by address, V.34 through
  `--peer` to an echo, busy, refused).
- `node test/js/interop.js PROTO c-answer|c-originate [opts]` runs the C modem
  against SynthLink's JavaScript modem, in lockstep with virtual time. Needs a
  SynthLink checkout (`SYNTHLINK=`, default `../synthlink`) and `make` first.
  Options: `nov8 noec v44 v42bis nocomp kb=N noise=dBm0 loss=dB retrain=S
  reneg=BPS@S v34rate=BPS twowire`, and `jsjs` to run JavaScript at both ends
  for comparison.
- `node test/js/ecinterop.js`: the V.42/V.42bis/V.44 stack alone, C against JS.

## Status

The JavaScript is the specification, and the C port reproduces it. The interop
matrix ran every protocol, in both roles, plain, without V.8, on the 2-wire
model, under -40 dBm0 noise and with a 4 KB bulk transfer each way: 100 calls,
C against JS, each compared with the same call JS against JS. All 100 agree.
88 give the identical result line (pass or fail, connect time to the 20 ms
block, rate, bulk time). The other 12 are FSK calls whose JS peer reports its
connect one step later, from a timer that fires at the same instant. Retrains
and renegotiations on V.32bis, V.34 and V.90 match too.

Where the JavaScript fails, the port fails with it: V.23, V.29 and V.90 on the
2-wire model; V.22, V.22bis and V.90 under -40 dBm0 of white noise (V.90 holds
at -50 dBm0, at 40 000 bit/s); and bulk transfers at 300 and 1200 bit/s that
outlast the harness's time limit. C-C calls on every protocol, the console
scripts, and C-JS calls through retrain and renegotiation run clean under
AddressSanitizer and UBSan. C-C V.32bis, V.34 and V.90 calls and a console
session run clean under Valgrind, with no leaks.

The 16-bit DOS code was checked three ways: `clang --target=msp430` (16-bit
`int`) for constant overflow; a run of every call with `int` made `short`,
every 16-bit operation range-checked, under Clang's truncation sanitizer;
and real Borland C++ 4.52 binaries in DOSBox. In real mode (V.21, Bell 103,
V.22, V.22bis, V.23, V.29) and under Phar Lap 286 (those and V.32, V.32bis,
V.34, V.90), every `smtest` call gives the same result line as the Linux
build, to the 20 ms block, and the console scripts pass. Getting there took
working around two faults in that toolchain, a `pow()` that drops fractional
exponents and an `-O2` miscompile (see docs/PORTING-NOTES.md).

Not verified here: the Windows binaries are built but were not run, and the
Watcom builds were not run; the GitHub Actions workflow is the first place
both happen. Nor has DOS run on a real machine, only in DOSBox. This C port
has not yet been tested against real hardware modems; SynthLink's JavaScript
has been (see its PROTOCOLS.md).

## Repository layout

| Path | |
|---|---|
| `include/synthmdm.h` | the public API, the only header an application needs |
| `src/` | the library (docs/PORTING-NOTES.md maps each file to its JavaScript original) |
| `docs/` | [atcmds.md](docs/atcmds.md) (AT commands), [protos.md](docs/protos.md) (protocols), PORTING-NOTES.md (the port from JavaScript) |
| `examples/` | `loopback.c`, `hayes2.c`: small complete programs |
| `tools/smcons.c` | the console (two AT modems, or one on a TCP line) |
| `tools/smpeer.c`, `test/ecpeer.c` | one modem / one V.42 stack driven over stdin/stdout, for the JS interop harness |
| `tools/bcbuild.sh` | Borland/Phar Lap DOS build and test in DOSBox |
| `test/smtest.c` | C-C calls: `smtest all`, or one protocol with `-n dBm0 -l dB -2 -nov8 -noec -v` |
| `test/console/` | console scripts (`*.scr`), their runner, the network-line test |
| `test/js/` | C against SynthLink's JavaScript, in lockstep |
| `Makefile`, `makefile.wat`, `makefile.bc` | GNU make; Open Watcom; Borland |
| `.github/workflows/build.yml` | the manual build of every target |
| `CLAUDE.md` | working notes for AI-assisted development of this repository |

## Licence

GPL-3.0-or-later. Parts derive from spandsp (LGPL-2.1, carried under GPL-3.0)
and BinModem (GPL-3.0-or-later): see NOTICE, which travels with the code.
