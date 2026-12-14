# AT command reference

The full command set of `sm_hayes`, the library's Hayes AT layer
(`src/hayes.c`). It describes what this modem does, which is sometimes less
than a Hayes or V.250 modem would. Where a command is accepted but has no
effect, the table says so. [protos.md](protos.md) covers the modulations,
start-up, error control and compression underneath.

An application such as synthmodem2 adds its own meaning to a few things:
what a dial string reaches, whether the speaker can be heard, and how DTR
and flow control reach a serial port. Its README says how.

## Command lines

- A command line starts with `AT` (either case) and ends with the S3
  character (CR by default). A line that does not start with `AT` gives
  `ERROR`. A bare CR gives nothing.
- Commands follow one another with no separator (`ATE0V1X4`). Spaces are
  ignored. Letters may be in either case.
- An extended command (`+MS`, `+ES`, `#CID` and the like) runs to the next
  `;` or the end of the line, so `AT+MS=V32B;+ES=1;E0` sets both, then `E0`.
- A line holds up to 255 characters; more are dropped.
- The S5 character (backspace by default) or DEL rubs out the last
  character, and the modem echoes `BS SP BS`. LF and NUL are ignored.
- `A/` repeats the last command line at once, with no CR.
- With echo on (`E1`), every character typed in command mode is sent back.
- Commands run left to right. The first one that is wrong stops the line
  with `ERROR`; those before it have already taken effect.
- `D` and `A` end the line: anything after them is part of the dial string
  or ignored.
- While a call is being set up (dialling or training), any character from
  the terminal except LF and NUL abandons it with `NO CARRIER`. LF and NUL
  are spared so that a CR LF after `ATD`, or DOS's `ECHO ATDT>COM1`, does
  not abort every call.

## Basic commands

| Command | Default | What it does |
|---|---|---|
| `A` | | Answer: go off hook and start the answering modem. `ERROR` if already off hook. `NO CARRIER` if the application cannot take the line. |
| `D<string>` | | Dial. A leading `T` or `P` and spaces are dropped, as are trailing spaces and `;`. The rest goes to the application's `dial()` as it is, so it can be a phone number, a name or a `host:port`. `NO DIALTONE` if the application refuses it. `ERROR` if already off hook. There are no dial modifiers: `,`, `W`, `@` and `!` are passed on as part of the string. |
| `E0` `E1` | `E1` | Command echo off, on. |
| `H` `H0` | | Hang up, then `OK`. `H1` is accepted and does nothing. |
| `I0` | | Product name: `libsynthmodem`. |
| `I3` | | Version, as `sm_version()`. |
| `I4` | | The protocols this build has (16-bit real-mode builds have fewer). Other `I` numbers give `ERROR`. |
| `L0`-`L3` | `L2` | Speaker volume. Kept for the application, which plays the call's audio if it can. |
| `M0`-`M3` | `M1` | Speaker: off; on until carrier; always on; on after dialling until carrier. Kept for the application. |
| `O` `O0` | | From online command mode, back to data mode, with a fresh `CONNECT`. `ERROR` outside a call. |
| `O1` | | The same, retraining first (V.22bis, V.32bis, V.34, V.90). `ERROR` if the protocol cannot retrain, or on a data call. |
| `Q0` `Q1` | `Q0` | Result codes sent, or not. |
| `S<n>=<v>` | | Set S register `n` (0-31) to `v` (0-255). `S1` cannot be set. |
| `S<n>?` | | Show S register `n` as three digits. |
| `V0` `V1` | `V1` | Result codes as numbers, or as words. |
| `W0`-`W2` | `W2` | What a connection reports; see [CONNECT](#connect). |
| `X0`-`X4` | `X4` | Which result codes are used; see [result codes](#result-codes). |
| `Z` `Z0` `Z1` | | Hang up and load a stored profile: `Z` loads the power-on profile (`&Y`), `Z0` and `Z1` profile 0 or 1. |
| `B` `N` `P` `T` `Y` (with any number) | | Accepted and ignored. |

## Ampersand commands

| Command | Default | What it does |
|---|---|---|
| `&C0` `&C1` | `&C1` | DCD always on, or on only while a call is connected (data mode or online command mode). Reported by `sm_hayes_dcd()`. |
| `&D0`-`&D3` | `&D2` | When the application reports DTR off (`sm_hayes_dtr`): ignore it; go to online command mode (`OK`); hang up (`NO CARRIER`); hang up and load the power-on profile. With `&D2` or `&D3` and DTR off, the modem does not auto-answer. |
| `&F` | | Load factory settings into the active profile. The stored profiles are untouched. |
| `&K0` `&K3` `&K4` | `&K3` | Flow control: none, RTS/CTS, XON/XOFF. Kept for the application, which sets up its serial port (`sm_hayes_flow()`). Other values give `ERROR`. |
| `&V` | | Show the active profile and both stored profiles. The S registers above 12 are shown only where they differ from the factory value. |
| `&W` `&W0` `&W1` | | Store the active profile as profile 0 or 1. The application is told (`profile_saved`), so it can keep them. |
| `&Y0` `&Y1` | `&Y0` | Which stored profile `ATZ` and power-on load. |
| `&Q` `&R` `&S` (with any number) | | Accepted and ignored. |

## S registers

All 32 registers (S0 to S31) are kept and stored with a profile. Those this
modem acts on:

| Register | Default | Unit | Meaning |
|---|---|---|---|
| S0 | 0 | rings | Answer after this many rings; 0 never auto-answers. |
| S1 | 0 | rings | Rings heard on this call (read only). Cleared on answer, hang-up, or when the caller gives up. |
| S2 | 43 (`+`) | character | The escape character. 128 or more turns the escape off. |
| S3 | 13 (CR) | character | Ends a command line; starts and ends verbose results. |
| S4 | 10 (LF) | character | Follows S3 in verbose results. |
| S5 | 8 (BS) | character | Backspace in command mode. |
| S6 | 2 | seconds | Wait for dial tone. Not used by the library; an application that plays dial tone can read it (`sm_hayes_sreg`). |
| S7 | 50 | seconds | How long a call may take from dialling or answering to `CONNECT`. Then `NO CARRIER`. 0 waits for ever. |
| S8 | 2 | seconds | Pause for a comma. For an application that plays the dialling (synthmodem2 does). |
| S9 | 6 | 1/10 s | Carrier detect time. Kept, not used. |
| S10 | 14 | 1/10 s | How long carrier may be lost before the modem hangs up. 255: never. |
| S11 | 95 | ms | Length of each DTMF tone and gap. For an application that plays the dialling. |
| S12 | 50 | 1/50 s | Escape guard time (1 s). |

S13 to S31 are kept with no effect (S25 is 5 and S26 is 1 by default).

## The escape

In data mode, the S2 character typed three times, with the S12 guard time
of silence before the first and after the third, and less than the guard
time between each, puts the modem in online command mode: it answers `OK`,
and the call stays up. The three characters are still sent to the far end,
as on a Hayes modem. In online command mode:

- `ATO` returns to data mode, `ATO1` retrains first, `ATH` hangs up.
- Data that arrives from the far end is discarded, as a Hayes modem does.
- `ATD` and `ATA` give `ERROR`, since the modem is off hook.

## Extended commands

Each takes `?` to show its setting and `=?` to list what it accepts.

### `+MS`: modulation

`AT+MS=<carrier>[,<automode>[,<min>[,<max>]]]`

| Field | Values | Default |
|---|---|---|
| carrier | `B103` `V21` `V22` `V22B` `V23C` `V29` `V32` `V32B` `V34` `V90` | `V90` (`V22B` where the build has no high-speed protocols) |
| automode | 0: this carrier only; 1: this carrier or any slower one, negotiated | 1 (0 for `B103` and `V29`) |
| min | bit/s | 300 |
| max | bit/s | the carrier's top rate |

- With automode 1, the modem offers the carrier and every slower one on
  this ladder, best first: V.90, V.34, V.32bis, V.32, V.22bis, V.22, V.23,
  V.21. The two ends pick the best they share through V.8, or V.25 automode
  probing when the far end has no V.8.
- With automode 0, only the carrier is offered. V.34 and V.90 still start
  with V.8, which is how they begin. The others start directly.
- Bell 103 and V.29 have no V.8 code point, so they take automode 0 only.
  V.34 and V.90 take automode 1 only.
- max caps the rate: for V.34 it must be a multiple of 2400 from 2400 to
  33 600, and for V.90 from 28 000 to 56 000. For the other carriers it is
  checked against the top rate but does not change it. min is checked and
  stored, but does not hold a call above it.
- `ERROR` for a carrier the build does not have, a field that is not a
  number, max above the carrier's top rate, or min above max.

| Carrier | Top rate |
|---|---|
| `B103`, `V21` | 300 |
| `V22`, `V23C` | 1200 |
| `V22B` | 2400 |
| `V29`, `V32` | 9600 |
| `V32B` | 14 400 |
| `V34` | 33 600 |
| `V90` | 56 000 |

`AT+MS?` shows `+MS: V90,1,300,56000`.

### `+ES`: error control

`AT+ES=<orig>[,<orig fallback>[,<answer fallback>]]`

| orig | |
|---|---|
| 1 | No error control: characters are sent start-stop (V.14), as a buffered modem does. |
| 3 | V.42 (LAPM), with its detection phase (the default). A far end without V.42 gets a plain connection. |

The second field must be 0. The third is 1 or 2 and is stored only (2 by
default with 3, 1 with 1). Error control applies to the protocols that
carry V.42 (V.22 and up, except V.29); see [protos.md](protos.md).

### `+DS` and `+DS44`: compression

`AT+DS=<0|3>` sets V.42bis, and `AT+DS44=<0|3>` sets V.44: 0 off, 3 on in
both directions (the default for both). Further numeric fields are accepted
and ignored. With both on, V.44 is offered first and V.42bis second.
Compression needs V.42.

### `+ER` and `+DR`: reports

`AT+ER=1` puts `+ER: LAPM` or `+ER: NONE` before each `CONNECT`.
`AT+DR=1` puts `+DR: V44`, `+DR: V42B` or `+DR: NONE`. Both are 0 by
default.

### `+VCID` and `#CID`: caller ID

`AT+VCID=<0|1|2>`, or `AT#CID=` with the same values (the older spelling
many modems use). Off by default, and kept in a profile.

When the application hands over caller ID (`sm_hayes_caller_id`, after the
first ring), the modem shows it before the second `RING`:

- 1: as text lines. `NAME` appears only when there is a name:
  ```
  DATE = 1214
  TIME = 0930
  NMBR = 5551234
  NAME = J SMITH
  ```
  With no number the modem shows `O` (unavailable); an application can
  pass `P` for a withheld one.
- 2: the Bell 202 MDMF message as it crosses the line (Bellcore GR-30), in
  hex, checksum included.

### `+SMRN`: renegotiate

`AT+SMRN` or `AT+SMRN=<bps>`, from online command mode: asks the far modem
for a new rate on the running call (V.32bis, V.34, V.90), the best the line
allows or `bps`. `ERROR` with no call, or a protocol that cannot. This is
this library's own command.

### Identification

| Command | Answer |
|---|---|
| `AT+GMI` | `SynthLink` |
| `AT+GMM` | `libsynthmodem` |
| `AT+GMR` | the version |
| `AT+GCAP` | `+GCAP: +MS,+ES,+DS,+DS44,+ER,+DR,+VCID` |

## Result codes

| Number | Words | When |
|---|---|---|
| 0 | `OK` | a command line ran |
| 1 | `CONNECT` | a connection, with no rate shown (`X0`, or a rate this table lacks) |
| 2 | `RING` | each ring of an incoming call |
| 3 | `NO CARRIER` | a call failed, ended, or was abandoned |
| 4 | `ERROR` | a command line was wrong |
| 5, 10-15 | `CONNECT 1200`, `2400`, `4800`, `9600`, `7200`, `12000`, `14400` | a connection at that rate |
| 6 | `NO DIALTONE` | the application refused the dial string |
| 7 | `BUSY` | the far end is busy |

Code 8 (`NO ANSWER`) is defined but never sent: a call nobody answers ends
in `NO CARRIER`, when S7 runs out or the application says so. Numeric
connections faster than 14 400 give 1, with the rate in words when `V1`.

Verbose results are framed as `CR LF <words> CR LF`; numeric ones are the
number then CR. `Q1` sends none. With `X` lower than 4:

| | `CONNECT` rate | `NO DIALTONE` | `BUSY` |
|---|---|---|---|
| `X0` | no | `NO CARRIER` instead | `NO CARRIER` instead |
| `X1` | yes | `NO CARRIER` instead | `NO CARRIER` instead |
| `X2` | yes | yes | `NO CARRIER` instead |
| `X3` | yes | `NO CARRIER` instead | yes |
| `X4` | yes | yes | yes |

## CONNECT

What `CONNECT` says depends on `W` and on whether the application locked
the serial rate (`sm_hayes_set_dte_rate`):

| | Rate locked | No locked rate |
|---|---|---|
| `W0` | `CONNECT <serial rate>` | `CONNECT <line rate>` |
| `W1` | `CARRIER <line rate>`, `PROTOCOL: LAPM` or `NONE`, then `CONNECT <serial rate>` | the same, with the line rate |
| `W2` | `CONNECT <line rate>` | `CONNECT <line rate>` |

`+ER` and `+DR` lines, when on, come before all of these. V.90's line rate is
the downstream rate. A data call (no modem: the application's
`sm_hayes_data_up`) reports the rate the application gives.

## Signals for a serial port

The application reads these and drives its port:

| Function | Circuit | |
|---|---|---|
| `sm_hayes_dcd()` | 109, DCD | per `&C` |
| `sm_hayes_ri()` | 125, RI | on for 2 s from each ring |
| `sm_hayes_cts()` | 106, CTS | off while fewer than 256 bytes of the 4096-byte queue to the line are free |
| `sm_hayes_dtr(h, on)` | 108/2, DTR | from the port, acted on per `&D` |
| `sm_hayes_flow()` | | the `&K` setting, for the port to apply |

## Profiles

A profile is everything above that a command sets: `E Q V X W M L &C &D &K`,
the S registers, `+MS +ES +DS +DS44 +ER +DR +VCID`. The modem keeps the
active profile and two stored ones, and which stored one loads at power-on.
`sm_hayes_profile_get` and `sm_hayes_profile_set` give a profile as the AT
text that rebuilds it from factory settings, for an application to save
between runs, for example:

```
E1Q0V1X4&C1&D2&K3M1L2W2S0=1+MS=V32B,1,300,14400;+ES=3,0,2;+DS=3;+DS44=3;+ER=0;+DR=0
```
