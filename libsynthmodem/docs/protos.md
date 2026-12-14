# Protocols

What the modem underneath the AT commands speaks: the modulations, how a
call starts, and V.42 error control with V.42bis and V.44 compression.
[atcmds.md](atcmds.md) covers the AT commands that choose among them.

The protocols are ports of SynthLink's JavaScript modem, which is their
specification; the [README's status](../README.md#status) says how the port
was checked against it, and where both fail.

## Modulations

| Protocol | `+MS` | Rates (bit/s) | Line | Duplex | V.8 | V.42 | Retrain | New rate |
|---|---|---|---|---|---|---|---|---|
| Bell 103 | `B103` | 300 | FSK. Caller sends 1270/1070 Hz (mark/space), answerer 2225/2025 Hz | full | no | no | no | no |
| V.21 | `V21` | 300 | FSK. Caller on channel 1 (980/1180 Hz), answerer on channel 2 (1650/1850 Hz) | full | yes | no | no | no |
| V.23 | `V23C` | 1200 one way, 75 the other | FSK. Answerer sends 1200 bit/s on 1300/2100 Hz, caller 75 bit/s on 390/450 Hz | full | yes | no | no | no |
| V.22 | `V22` | 1200 | 600 baud, 4-phase. Caller's carrier 1200 Hz, answerer's 2400 Hz with an 1800 Hz guard tone | full | yes | yes | no | no |
| V.22bis | `V22B` | 2400 | 600 baud, 16-QAM, the same carriers | full | yes | yes | yes | no |
| V.29 | `V29` | 9600 | 2400 baud, 16 points, 1700 Hz; run half duplex in alternating bursts, as consumer V.29 modems did before V.32 | half | no | no | no | no |
| V.32 | `V32` | 4800, 9600 (and trellis-coded 9600) | 2400 baud, 1800 Hz, echo-cancelled | full | yes | yes | no | no |
| V.32bis | `V32B` | 4800, 7200, 9600, 12 000, 14 400 | as V.32, trellis-coded | full | yes | yes | yes | yes |
| V.34 | `V34` | 2400 to 33 600, in steps of 2400 | 2400, 3200 or 3429 baud, chosen in Phase 2 line probing | full | yes | yes | yes | yes |
| V.90 | `V90` | 28 000 to 56 000 down (steps of 1333⅓), up to 33 600 up | PCM codewords downstream, V.34 upstream | full | yes | yes | yes | yes |

- **Without V.42**, data is sent start-stop (V.14): eight data bits, no
  parity, one stop bit. FSK and V.29 calls are always like this.
- **V.90** needs a digital end and an analogue end. In this library the
  answering modem is the digital end (the ISP's, which sends PCM
  downstream) and the calling modem is the analogue end. The downstream
  needs a digital path to the analogue modem's line, as a G.711 trunk with
  no transcoding gives; two analogue lines in a row would not carry it.
  When the caller asks for V.34 in V.90's start-up, the call becomes V.34.
  `CONNECT` reports the downstream rate.
- **V.34** carries up to 33 600 bit/s both ways. Its symbol rate and
  carrier come from line probing, and the rate from the MP exchange.
- **Retrain** (`ATO1`, or the modem's own decision after bad reception)
  re-runs training on the same call. **New rate** (`AT+SMRN`, or the
  receiver's choice) changes rate without retraining.
- 16-bit real-mode DOS builds have Bell 103, V.21, V.23, V.22, V.22bis and
  V.29 only (`ATI4` lists what a build has).

## Starting a call

### V.8

With V.8 (automode 1, or any V.34 or V.90 call), the modems agree on a
protocol before training (V.8 Phase 1):

1. The answering modem sends ANSam, the 2100 Hz answer tone with
   amplitude modulation.
2. The caller sends CM, listing every modulation it offers and whether it
   does V.42 (LAPM).
3. The answerer replies with JM, the ones it shares; the caller ends with
   CJ.
4. Both start the best shared protocol, in this order: V.90, V.34, V.32bis,
   V.32, V.22bis, V.22, V.23, V.21.

The caller waits a second after ANSam before CM, and each side gives up
on the other's CM or JM after 5 seconds.

### V.25 automode

When V.8 times out (the far modem never answers CM, or never sends ANSam),
the modem falls back to V.25 automode, as modems of the 1990s did: it
tries the offered protocols' start-ups in turn and listens for the far
modem's, for up to 8 seconds. An answering modem also recognises a caller that starts
without V.8 (a V.22bis, V.21, Bell 103 or V.23 modem) and switches to it.
This is how a modem set to `AT+MS=V22B` reaches one set to `AT+MS=V90`: V.8
agrees on V.22bis if both ends have it, and automode covers a far end that
has no V.8 at all.

### A protocol on its own

With automode 0 (`AT+MS=V32B,0` and the like), only that protocol is offered.
For V.34 and V.90, V.8 still runs, because their start-up is part of it.
Bell 103 and V.29 have no V.8 code point, so they always start this way:
the answerer sends answer tone and the protocol's own start-up follows.

### Training and connection

Training follows each recommendation: V.22bis's scrambled-ones sequences,
V.32's echo canceller training and rate exchange, V.34's Phases 2 to 4
(line probing, equaliser and echo canceller training, MP), V.90's Phase 3
and 4 additions (Sd, TRN1d, Jd, DIL, CP). With V.42 on, `CONNECT` comes only
once error control is settled, so the terminal never sees a partial
negotiation. S7 limits the whole start-up (50 s by default).

## Error control: V.42 (LAPM)

On V.22, V.22bis, V.32, V.32bis, V.34 and V.90, with `+ES=3` (the default):

- **Detection.** The caller sends the V.42 detection pattern (ODP) and the
  answerer replies (ADP). A far modem without V.42 never replies, and the
  call goes on without error control, start-stop (V.14). V.8's CM and JM can
  already show whether both have LAPM.
- **The link.** LAPM frames are HDLC: flags, bit stuffing, a 16-bit FCS.
  SABME sets the link up and DISC takes it down. Frames are numbered modulo
  128, with up to 15 unacknowledged frames (k) of up to 128 bytes of data
  (N401). Lost or damaged frames are sent again: REJ and SREJ ask for
  them, and the T401 timer (no more than 6 s) and N400 (16 retries) bound
  the waiting.
- **Negotiation.** XID frames agree on the window, the frame size and the
  compression, each side taking the smaller of the two offers.
- **`+ES=1`** turns V.42 off, and characters go start-stop. The `+ER`
  report and `PROTOCOL:` line show `LAPM` or `NONE`.

## Compression

Both need V.42, and are negotiated in its XID exchange. V.42bis watches how
well it does: where compression stops shrinking the data, it sends that
direction transparent, and goes back to compressing when it pays again.

| | V.42bis (`+DS`) | V.44 (`+DS44`) |
|---|---|---|
| Method | a string dictionary (LZW-like) | LZJH: a dictionary of strings with a history buffer |
| Offered dictionary size (N2) | 2048 codewords | 2048 codewords |
| Offered longest string (N7) | 250 characters | 255 characters |
| Smallest accepted N2 | 512 | 256 |
| History (V.44 N8) | | 3 × N2 |

With both on (the default), V.44 is offered first and V.42bis second, and
the XID exchange settles on one that both ends have. `+DR` reports `V44`, `V42B` or `NONE`, and the
connection event's `compression` field says the same.

## Ending a call

| What happens | Why |
|---|---|
| `ATH`, or DTR off with `&D2` or `&D3` | the terminal hung up |
| The far modem's carrier is gone for longer than S10 (1.4 s by default) | carrier lost |
| 15 s of silence on the line (750 blocks; `silence_hangup_packets`) | the line went quiet |
| S7 runs out before `CONNECT` | the start-up failed |
| The application reports the line dropped (`sm_hayes_line_dropped`) | the far end hung up |

Each ends in `NO CARRIER`. With V.42 up, a modem that hangs up first sends
DISC, so the far end leaves at once instead of waiting for carrier loss.

## The line model

`sm_config.two_wire` puts a 2-wire line at the modem's edge, for testing:
hybrid echo of the modem's own signal (near echo 12 dB down after 1 ms, far
echo 24 dB down after 20 ms) and 10 dB of line loss, all adjustable. It is
off by default: the modem expects the clean 4-wire path a VoIP or G.711
trunk gives.
