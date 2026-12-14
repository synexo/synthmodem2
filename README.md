# synthmodem2

A software modem server for Windows and Linux. Anything that speaks Hayes AT
commands thinks it has a real modem: a terminal program, a DOS game in
DOSBox, a BBS, or an old computer on a serial cable. synthmodem2 connects
its calls to telnet BBSes, real phone numbers over SIP, other modems, a
dial-up internet link, or any program you point it at.

Every call is real modem audio. The modems come from
[libsynthmodem](libsynthmodem/README.md), a software modem library (V.21
through V.90, with V.42, V.42bis and V.44) that lives in this repository and
can be used on its own. The modem you dial from trains against the far
modem's signal, exactly as on a phone line, and you can listen to the call
or record it. A bypass mode skips the audio for plain data calls, as tcpser
does.

## What you can use it for

| You want to | Start here |
|---|---|
| Use the modem straight from a terminal window, with no other program | [A modem on the console](#a-modem-on-the-console) |
| Join two programs, or two machines, with a modem link (netcat at each end) | [Two programs over a modem link](#two-programs-over-a-modem-link) |
| Give DOSBox or DOSBox-X a modem that dials BBSes | [A modem for DOSBox and DOSBox-X](#a-modem-for-dosbox-and-dosbox-x) |
| Give SyncTERM, minicom or an emulator a modem on a virtual COM port | [A modem for a terminal program](#a-modem-for-a-terminal-program) |
| Use a Raspberry Pi as an external modem for a retro computer | [An external modem on a serial cable](#an-external-modem-on-a-serial-cable) |
| Dial real phone numbers from any of the above | [Dialling real numbers over SIP](#dialling-real-numbers-over-sip) |
| Let a real modem (a C64 through an ATA, say) reach telnet BBSes, picking from a prompt | [A telnet gateway for real modems](#a-telnet-gateway-for-real-modems) |
| Run a dial-up BBS with several lines, on a phone number or the network | [A dial-up BBS with several lines](#a-dial-up-bbs-with-several-lines) |
| Put a dialling computer on the internet with PPP or SLIP | [Dial-up internet](#dial-up-internet) |
| Plug a real modem into a sound card as its phone line | [A real modem on a sound card](#a-real-modem-on-a-sound-card) |
| Reach your own service (an FTP gateway, a game server) with no code | [Your own service, without code](#your-own-service-without-code) |
| Hear, record or watch the calls | [Listening, recording and watching](#listening-recording-and-watching) |
| Build on it in C | [Extending synthmodem2](#extending-synthmodem2) |

Fax is out of scope: the library has no fax protocols, so fax machines are
left to an ATA's own passthrough.

## Quick start

Ready-built programs for Windows (64-bit) and Linux (x86_64, and 64-bit and
32-bit ARM for a Raspberry Pi) are on the
[Releases page](https://github.com/synexo/synthmodem2/releases), with the
README, licence and example settings; see [Downloads](#downloads). Or
[build it yourself](#building).

With no settings at all, one modem runs on the console. Type AT commands:
`ATDT echo` calls a local modem that answers and echoes what you type, and
`ATDT host:port` calls a telnet BBS through a gateway modem:

```
$ synthmodem2
ATDT bbs.example.com:23
CONNECT 56000
```

The CONNECT takes as long as a real modem's handshake: about 8 seconds for
V.90, less with `AT+MS=V32B` and the like. `+++` (with a second's pause
either side) returns to command mode, and `ATH` hangs up. The modem's AT
commands are in the [AT command reference](libsynthmodem/docs/atcmds.md),
and what synthmodem2 adds to them in [the modem ports](#the-modem-ports).

Everything can be set up on the command line, in a configuration file, or
both. The recipes below use whichever is shorter; any setting can move from
one to the other (see [settings on the command line](#settings-on-the-command-line)).

## Use cases

### A modem on the console

`synthmodem2` on its own is a plain text terminal with a modem behind it:
what you type goes to the modem, and what the modem receives is printed.
Only basic ASCII is needed, so any terminal window does, including Windows'
console. While the console is the terminal, the program keeps its own log
lines to warnings, so the screen shows only the modem's side of the call;
`-v` brings the log back.

```
$ synthmodem2
AT+MS=V32B
OK
ATDT bbs.example.com
CONNECT 14400
```

Dialling a number the phonebook doesn't list, such as `ATDT1`, reaches the
telnet gateway's `CONNECT>` prompt, where you type a host to reach.

The modem echoes what you type, as a real one does (`ATE0` turns that off),
so the terminal itself does not. `+++` and `ATH` hang up, and Ctrl-C quits.
To keep the console modem alongside a configuration file that has its own
ports, add one for it: `synthmodem2 -c bbs.ini --port me`.

### Two programs over a modem link

A calling modem on machine A and an answering modem on machine B, with V.90
audio between them over the network. Whatever connects to A's port 2001
gets the calling modem. B's answering modem passes the data on to whatever
listens on B's port 9000. No SIP is needed.

```
B$ nc -l -p 9000 > received.txt &
B$ synthmodem2 --no-console --peer 6400=tcp:127.0.0.1:9000
A$ synthmodem2 --no-console --listen 2001=peer:b.example.net:6400,raw
A$ nc -N 127.0.0.1 2001 < file.txt
```

`raw` passes bytes untouched (the default is telnet). A raw listener holds
what the program sends until the modems have connected (about 10 seconds),
so it can start piping at once. Both machines can be the same one. The
[peer lines](#two-instances-peer-lines) section has the details, and a
listener can also ring a modem port so a program on the far end answers
with `ATA`.

### A modem for DOSBox and DOSBox-X

DOSBox and DOSBox-X can open a serial port to a TCP address as a null
modem. Point it at a port with a TCP serial line:

```
synthmodem2 --port dosbox=tcp:127.0.0.1:5000 -n '1=telnet:bbs.example.com'
```
```
# dosbox.conf or dosbox-x.conf
[serial]
serial1 = nullmodem server:127.0.0.1 port:5000 transparent:1
```

In DOS, the terminal program or game dials COM1's modem with `ATDT` as
usual. `ATDT1` uses the phonebook line above, and `ATDT bbs.example.com:23`
works too. Even a batch file can dial with `ECHO ATDT1>COM1`. While DOSBox
is connected the modem sees DTR on. When it disconnects, DTR drops and the
call hangs up (per `AT&D`). Keep `transparent:1`, so DOSBox passes bytes
unchanged.

DOSBox's other serial mode, `serial1 = modem`, is DOSBox's own simple modem,
which opens a telnet connection itself: no modem audio, no synthmodem2. Use
`nullmodem` to get a real modem. DOSBox-X's `directserial` mode needs a real
serial port, so on one machine `nullmodem` is the way. A real DOSBox-X
dialling a BBS this way is one of the [end-to-end tests](#tests).

### A modem for a terminal program

On Linux, a `pty:` serial line makes a pseudo-terminal and a link to it,
which SyncTERM, minicom, or an emulator's serial port opens as if it were a
modem:

```
synthmodem2 --port vcom=pty:/tmp/vmodem0
```

The program then has a full Hayes modem: `AT` commands, `ATDT` to any
number in the phonebook or any `host:port`, two stored profiles with
`AT&W`, and the speaker. In SyncTERM, set the modem device to
`/tmp/vmodem0` under Program Settings, and give a BBS entry the connection
type Modem with its phone number or `host:port` as the address.

**On Windows**, a terminal program needs a virtual COM port, which Windows
does not have built in. [com0com](https://sourceforge.net/projects/com0com/)
is a free driver that makes pairs of linked ports: what one end sends, the
other receives. synthmodem2 opens one end of a pair and the terminal
program opens the other.

1. Install com0com with its signed package
   (`com0com-3.0.0.0-i386-and-x64-signed.zip`), as administrator. It makes
   one pair, `CNCA0` and `CNCB0`.
2. Give the terminal's end a COM name, since many programs list only
   `COMn` ports. In com0com's "Setup Command Prompt":
   ```
   change CNCB0 PortName=COM5
   ```
   (any free number will do).
3. Start synthmodem2 on the other end:
   ```
   synthmodem2 --port vcom=serial:CNCA0
   ```
   Or in a file, with the console modem kept too:
   ```ini
   [port vcom]
   dte = serial:CNCA0

   [port console]
   dte = stdio

   [phonebook]
   1 = telnet:bbs.example.com
   ```

Then in SyncTERM for Windows:

1. Program Settings: set the modem or COM device to `COM5`, and its rate
   to 38400 or 115200 (a virtual port takes any rate).
2. Add a directory entry with the connection type **Modem** and the address
   `1`, or a `host:port`, or any phonebook number.
3. Connect. SyncTERM sends its init string and `ATDT`, the modems train
   (you hear them if a speaker is set up), and the BBS appears.

The same pair serves any Windows program that wants a modem on a COM port,
such as a DOS emulator's serial setting or an old Windows terminal.

On some recent Windows 10 and 11 machines with Secure Boot, Windows still
refuses com0com's driver (Device Manager shows Code 52 on the ports). If
that happens, skip the COM port: SyncTERM can reach the modem over TCP
instead, with a connection type of **Raw** to the address of a `tcp:` port,
and you type the AT commands yourself:

```
synthmodem2 --port vcom=tcp:127.0.0.1:2323    # SyncTERM: Raw, 127.0.0.1:2323
```

### An external modem on a serial cable

A machine with an RS-232 port (a retro PC, a CoCo, an Amiga) can use
synthmodem2 as its external modem over a null-modem cable, for instance
from a Raspberry Pi with a USB-serial adapter. It works like a WiFi modem,
but with real modem protocols: the machine's terminal program dials, and the
call is modem audio trained at whatever `AT+MS` allows.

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
- **Speeds.** The serial rate stays locked at `baud`. `ATW2` (the default)
  makes CONNECT report the line rate, `ATW0` the serial rate, and `ATW1`
  adds `CARRIER` and `PROTOCOL` lines first.
- **Wiring.** Use a null-modem cable crossing TX/RX and RTS/CTS, with each
  side's DTR tied to the other's DSR and DCD. A PC serial port has no RI
  output, so rings come only as the RING text.
- **Adapters.** FTDI chips pass every control line reliably. PL2303 and
  CH340 work, but cheap clones may ignore hardware flow control. Use the
  stable `/dev/serial/by-id/` path.

[contrib/external-modem.ini](contrib/external-modem.ini) is a commented
example, and [contrib/synthmodem2.service](contrib/synthmodem2.service) runs
it under systemd on a headless box, with saved profiles kept in
`/var/lib/synthmodem2`.

### Dialling real numbers over SIP

Any of the modems above can dial real phone numbers through a SIP
provider's account, and reach real modems anywhere:

```ini
[port vcom]
dte = pty:/tmp/vmodem0       ; or tcp:, serial:, as above

[sip account voip]
server = sip.example.net
user = 15551234567
password = secret

[phonebook]
* = sip:%s@voip              ; every number not listed goes out through the account
```
```
synthmodem2 -c dial-out.ini
```

`ATDT 15559876543` now dials that number, and CONNECT comes once the far
modem has trained. Numbers listed in the phonebook still go where they say,
so `1 = telnet:bbs.example.com` can sit beside the `*` line. An ATA on your
own network can be dialled straight, with no provider:
`2 = sip:modem@192.168.1.50`. The [SIP](#sip-real-phone-numbers-and-atas)
section has every setting.

### A telnet gateway for real modems

A real modem plugs into an ATA's phone socket. The ATA sends its calls to
synthmodem2, whose gateway modem answers every call, whatever number was
dialled, and asks the caller where to go, as the original synthmodem did.
Up to eight callers at once by default.

```
synthmodem2 --no-console --sip 5060
```

The gateway modem answers with a banner and a prompt, and the caller types
a host:

```
CONNECT 14400

+-----------------------------------+
|      S Y N T H M O D E M  2       |
|          Telnet Gateway           |
+-----------------------------------+

Connected at 14400 bps (V32bis).

Type a host or host:port to connect, HELP for more, QUIT to hang up.
CONNECT> bbs.example.net:6400
Connecting to bbs.example.net:6400 ...
Connected.  Ctrl+] on its own returns to the gateway.
```

A host alone means port 23, and `ssh:`, `telnets:`, `tls:` and `tcp:` work as
in the phonebook. When the BBS hangs up, the caller is back at the prompt
with the modem still connected; Ctrl+] on its own, with a second's pause
either side, leaves a BBS early. `QUIT` hangs up. The `[menu]` settings
change the banner and the prompt and can keep callers to a list of hosts;
by default they can reach anything the machine can, except link-local
addresses, so set `block` (for example `10.0.0.0/8 192.168.0.0/16
127.0.0.0/8`) to keep them off the local network.

The SIP line is a phone line: it rings the gateway whatever number the
caller dialled, because the answering modem cannot know that. To send
every call somewhere else instead, give the line a target
(`--sip 5060=telnet:bbs.example.net`, or a BBS's hunt group).

Set the ATA to send calls straight to this machine's address with no
registration (often called the outbound proxy, and "make calls without
registration"). Give it G.711 mu-law as its only codec, and turn silence
suppression and echo cancellation off. On a Commodore 64, any `ATDT` then
reaches the prompt. More callers at once: raise `[service gateway] nodes` and `[sip]
calls`. With a provider account (`register = yes`) the gateway
gets a real phone number that any modem can call.

### A dial-up BBS with several lines

The BBS's nodes are modem ports: each node program opens one, as it would a
real modem, and answers when it rings. Callers come from a phone number
through a SIP provider, from the network, or both, and a hunt group gives
each caller the first free node.

```ini
[port node1]
dte = tcp:127.0.0.1:5001   ; node 1's door: a TCP serial line, a COM port or a pty
init = S0=1                ; answer on the first ring
[port node2]
dte = tcp:127.0.0.1:5002
init = S0=1

[hunt nodes]
ports = node1 node2

[sip account voip]          ; callers dialling the BBS's phone number
server = sip.example.net
user = 15551234567
password = secret
register = yes
target = hunt:nodes

[listen bbs]                ; and callers from the network, each with a modem of its own
address = 2323
target = hunt:nodes
```

A caller who finds every node busy hears `BUSY`. Network callers can be a
telnet client, another modem server's `ATDT`, or anything that opens a TCP
connection: each one gets a calling modem, so the BBS always sees a real
modem call. Two callers through a SIP provider, each reaching its own node,
are one of the [end-to-end tests](#tests).

### Dial-up internet

A computer that dials a `ppp` or `slip` number gets on the network, as it
did with an ISP: Windows Dial-Up Networking, Linux `pppd`, Trumpet Winsock
or any SLIP client.

```
synthmodem2 --port pc=serial:/dev/ttyUSB0 -n 5550100=ppp
```

A real modem calling in gets the same when the line it calls on answers with
PPP: `synthmodem2 --sip 5060=ppp` for a modem behind an ATA, or
`target = ppp` on a provider account for a phone number of its own.

The network runs in user mode, like slirp: no root and no setup on the host.
The caller gets 10.0.2.15, and this machine is at 10.0.2.2.
[Dial-up networking](#dial-up-networking-ppp-and-slip) has the details.

### A real modem on a sound card

A sound card can be the phone line for a real modem, through a line
simulator or a phone line interface. The modem dials out with DTMF, or is
rung, at V.34 speeds:

```ini
[sound card]
playback = USB Audio
capture = USB Audio

[phonebook]
5551234 = telnet:bbs.example.com
```

See [a sound card as the phone line](#a-sound-card-as-the-phone-line).

### Your own service, without code

Any program that listens on a TCP port can be what a number reaches. The
gateway modem answers, and the call's bytes go to the program untouched:

```
synthmodem2 --port vcom=pty:/tmp/vmodem0 -n 21=tcp:127.0.0.1:2121 -n 7=telnet:127.0.0.1:2323
```

`tcp:` is raw bytes, and `telnet:` speaks telnet. A program that reads stdin
and writes stdout becomes a service with socat:

```
socat TCP-LISTEN:2121,reuseaddr,fork EXEC:./my-ftp-gateway
```

Each caller to number 21 gets its own copy of the program, talking to the
modem's DTE. A line can answer with the program too, so a real modem calling
in reaches it: `--sip 5060=tcp:127.0.0.1:2121`. The other direction works too. A raw listener
(`--listen 2001=hunt:nodes,raw`) gives any program that connects a calling
modem, so a script can place calls into your BBS or test it. The
dashboard's JSON (`/api/status`) lets a program watch the calls and hang
them up.

### Listening, recording and watching

```
synthmodem2 --port vcom=pty:/tmp/vmodem0 --record calls --dashboard
```

- **The speaker** plays each port's call as a real modem's speaker does,
  under `ATM` and `ATL`, with dial tone, DTMF and ring-back. `[speaker]
  calls = all` plays every call. See [listening](#listening).
- **Recordings** are a WAV file per audio call, the caller on the left
  channel and the answerer on the right.
- **The dashboard** at <http://127.0.0.1:8080/> shows every call, port, line
  and pool, refreshed each second, and can hang a call up. See [operator
  dashboard](#operator-dashboard).
- **A worse line** (`[line]` loss, noise, echo, hits) shows how the modems
  cope. See [a worse line](#a-worse-line-noise-loss-echo-and-hits).

## How it works

synthmodem2 emulates modems and the services behind them. It is an end user
of the phone line, never a telephone company: it knows the numbers its own
modems dial, and a call that comes in is a ring on one of its lines, which
answers with whatever that line is set to. Who is calling is caller ID, for
a terminal program or BBS to read; nothing in an incoming call decides
where it goes.

**The call side** is anything that dials: a modem port with its DTE (the
console, a serial port, a virtual COM port, DOSBox), or a caller from the
network, who gets a calling modem of its own. A modem port is a full Hayes
modem with two stored profiles, `AT&W`, `ATZ`, `S`-registers and the rest.
A call that comes in on a line (SIP, a peer line, a listener) joins here
too: its far modem is the caller, and the line rings its target.

**The answer side** is anything a dialled number or a line's target
reaches: services, each a pool of
answering modems (the echo; the telnet gateway, whose modem answers your
call's audio and carries its data on to a telnet or TCP host; and dial-up
networking, a PPP or SLIP server that puts the calling computer on the
network), or modem ports rung by name or through a hunt group, such as a
multi-node BBS on several COM ports.

**The exchange** joins the two, one call per dial, as many calls at once as
there are ends to make them, all on one 20 ms clock. A call from a COM port
to the telnet gateway is two emulated modems talking audio in one process. A
call to a real or remote modem (over SIP, another synthmodem2, or a sound
card) emulates just one. A port or listener set to bypass skips the
audio and makes a plain data call, as tcpser does.

```
        call side                       exchange                  answer side
  ------------------------          ----------------          -------------------------
  console                \                                    / echo           (pool of modems)
  serial port / cable     \  modem     +----------+  modem   /  telnet gateway (pool) -> BBS host
  virtual COM (SyncTERM)   >-- port ---| calls at |--audio--<   dial-up networking (PPP, SLIP)
                                       |          |          |  modem ports, hunt groups
  TCP (DOSBox nullmodem)  /            |  once    |          \  another synthmodem2 (peer line)
  network callers        /  (modem)    +----------+           \  SIP: ATAs, real numbers
  another synthmodem2   /                                         sound card: a real modem
  SIP callers          /
  a modem on a sound card
                                            |
                                        phonebook
```

Every call has taps: anything can see each block of audio both ways, and
the call's events. The speaker, the recorder and the line impairments are
taps.

## Running

The options; any [setting](#configuration) can also be given on the
command line ([how](#settings-on-the-command-line)).

```
synthmodem2 -c synthmodem2.ini     use a configuration file
synthmodem2 --check -c FILE        check a configuration file and exit
synthmodem2 -v                     more logging (-q for errors only)
synthmodem2 --fast                 virtual time: calls run as fast as the CPU allows
synthmodem2 --list-audio           list the sound devices the speaker and sound lines can use
synthmodem2 --no-console           no console modem when the file has no [port]: a background service
synthmodem2 --dashboard [[HOST:]PORT]   serve the operator dashboard (default 127.0.0.1:8080)
synthmodem2 --port vcom=pty:/tmp/vmodem0 -n 1=echo   any setting on the command line
synthmodem2 --bench [CALLS[,MOD[,SECS]]]   how many calls at once one CPU core carries
```

## More about each part

### The modem ports

Each modem port is a full Hayes modem from libsynthmodem. Its commands,
S registers and result codes are in the
[AT command reference](libsynthmodem/docs/atcmds.md), and the modulations,
V.8, V.42 and compression under them in the
[protocol reference](libsynthmodem/docs/protos.md). What synthmodem2 adds:

- **What `ATD` reaches.** The dial string is looked up in the phonebook,
  with punctuation ignored (`ATDT 555-1234`). A phone number that is not
  listed goes to the `*` entry if there is one, and otherwise to the telnet
  gateway's `CONNECT>` prompt. Anything else is read as a
  [target](#configuration) itself: `ATDT bbs.example.com:2323` (a
  `host:port`, or a name with a dot, is telnet), `ATDT echo`,
  `ATDT ssh:shell.example.com`, `ATDT menu`. A string that is none of these
  gives `NO DIALTONE` (`NO CARRIER` under `X0`, `X1` or `X3`).
- **Dialling sounds.** A phone number is dialled as a phone line hears it:
  dial tone, then DTMF digits S11 ms long, with an S8-second pause for each
  comma. A host name is dialled at once. `[line] tones = no` turns the
  sounds off.
- **Results.** A busy number, a full pool or a refused host gives `BUSY`.
  A number nobody answers (after the answering port's `rings`) and a call
  that fails give `NO CARRIER`.
- **CONNECT** gives the line rate (`ATW2`, the default). A serial port's
  `baud` is a locked serial rate, which `ATW0` and `ATW1` report instead. A
  bypass port's data calls report its `speed`.
- **The speaker** follows `ATM` and `ATL` when a `[speaker]` is set up:
  `ATM0` silent, `ATM1` until carrier, `ATM2` always, `ATM3` after dialling
  until carrier.
- **Stored profiles.** With `profile = FILE`, `AT&W` and `AT&Y` are written
  to that file and loaded at the next start, as a real modem keeps them.
  `init` runs its commands at every start, after the profile.
- **Answering.** An incoming call rings the port (`RING`); `ATA` answers,
  and `ATS0=n` answers after n rings. `AT+VCID=1` shows the caller's number
  between the first two rings.
- **A serial cable.** With `lines = yes`, DCD follows `AT&C` and DTR is read
  and acted on per `AT&D`, over a null-modem cable. `AT&K` sets the port's
  flow control (RTS/CTS by default, `AT&K0` none, `AT&K4` XON/XOFF).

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

### Two instances: peer lines

Two synthmodem2 servers, on one machine or on two across a network, can
call each other with modem audio between them and no SIP. Each side runs
one modem; the line carries the audio as a phone line would, 20 ms at a
time, so V.34 and V.90 train across it as they do across a real one. Machine
B takes peer calls. A peer line is a phone line: every call on it rings
its `target`, whatever number A's modem dialled, and the gateway's menu
when none is set:

```ini
; machine B: the BBS
[peer]
listen = 6400           ; [HOST:]PORT
target = port:bbs       ; what calls ring (default: the gateway's menu)
;calls = 4              ; peer calls at once

; machine A: the caller
[phonebook]
5551234 = peer:b.example.net    ; port 6400 unless given
```

A busy line on B comes back to A's modem as `BUSY`, and an unanswered
one, or a target that leads nowhere, as `NO CARRIER`. Each side's speaker and recorder work
as for any call. Peer lines carry audio calls only: a bypass port gets `NO
CARRIER` there.

Peer lines have no password: anyone who can reach B's port can place calls
through B's line, the telnet gateway's prompt by default. Listen on a
private address (`listen = 192.168.1.10:6400`), or over a VPN or an SSH
tunnel, and set `target` to keep callers to one place. Each call takes about 130 kbit/s
each way.

### SIP: real phone numbers and ATAs

SIP puts a real modem on the other end of the call. An ATA (an analogue
telephone adapter, such as a Linksys or Grandstream box) with a modem
plugged into its phone socket can dial synthmodem2, or be dialled by it; and
a SIP provider's account gives the server a real phone number, so a real
modem anywhere can call the telnet gateway or a BBS, and a modem port can
dial real numbers. Each call emulates one modem here; the audio is G.711
(mu-law, or A-law where the far side only offers that), 20 ms a packet,
with nothing in the way: V.34 and V.90 need every sample.

```ini
[sip]
listen = 5060           ; [HOST:]PORT, UDP
;public = 203.0.113.7   ; the address to give callers, behind a NAT you set up for it
;rtp = 10000-10999      ; UDP ports for the audio
target = hunt:bbs       ; what calls in ring (default: the gateway's menu)
;calls = 8              ; SIP calls at once
;calls_per_source = 4   ; from one address at once
;jitter = 60            ; ms of audio held against the network's jitter

[sip account voip]      ; a provider: a phone number of your own
server = sip.example.net
user = 15551234567
password = secret
register = yes          ; so calls to the number reach us
;proxy = HOST[:PORT]    ; send through here instead of the server
;target = echo          ; what this account's calls ring (default: [sip] target)

[phonebook]
1 = sip:5550100@voip            ; through the account
2 = sip:modem@192.168.1.50      ; straight to an ATA (port 5060 unless given)
* = sip:%s@voip                 ; any number not listed, through the account
```

synthmodem2 is an end of each call, not a provider: every SIP line rings
what it is set to ring, as a phone line rings whatever is plugged into it.
Each account is a line of its own, its phone number, and its calls ring its
`target`; calls from an ATA or anything else with no account ring the
`[sip]` target; and with no target set, a line rings the telnet gateway's
prompt. The number a call is addressed to only says which account's line
rang, never where the call goes, so a BBS's number can ring its nodes while
calls from an ATA get the gateway. Registrations renew before
they lapse, back off when refused, and keep a NAT's mapping open; replies go
back to wherever a request came from, and the audio goes back to wherever it
comes from, so ATAs and providers behind NAT work without settings. A busy
number gives `BUSY` on the modem, and an unanswered or unknown one `NO
CARRIER`, as for any call.

The two machines' sample clocks differ by up to a few hundred parts per
million, which no fixed buffer survives for long: the playout buffer
follows the far clock and plays the audio at its rate, so long calls stay
up. What leaves here is not resampled, so a provider or ATA that does not
follow our clock may slip once in a long call; a modem retrains or carries
on through it.

SIP here runs over UDP; TCP, TLS and an offer that comes only in the ACK
are not taken yet. A call that offers no G.711 is refused. Scanners that
probe SIP ports are ignored, and one address gets ten new calls a minute at
most: keep `listen` off the open internet unless you mean it, and set
`target` so callers reach only what you choose.

### Dial-up networking: PPP and SLIP

A computer can dial in and get on the network, as it did with an ISP:
Windows Dial-Up Networking, Linux `pppd`, Trumpet Winsock or any SLIP
client. Point a number at `ppp` or `slip`:

```ini
[phonebook]
5550100 = ppp
5550101 = slip

[service ppp]
;nodes = 4               ; PPP and SLIP calls at once
;address = 10.0.2.15     ; the caller's address
;gateway = 10.0.2.2      ; reaches this machine's 127.0.0.1
;dns = 10.0.2.3          ; answers name lookups
;localhost = yes         ; no: the gateway reaches nothing
;internet = yes          ; no: only the gateway and DNS
;login = none            ; pap: ask for a user name and password
;user =                  ; with no user, any login is taken
;password =
```

The network is in user mode, as slirp and QEMU's user networking are: no
root, no tun device and no routes on the host, so it works the same on
Linux, a Pi and Windows. The caller's TCP connections are made from this
machine with its own sockets, UDP goes out the same way, name lookups are
answered from this machine's resolver, and the gateway and DNS addresses
answer ping. A BBS or web server on this machine is at 10.0.2.2. Nothing
can connect in to the caller, as behind a home router, and each call has
a network of its own, so every caller can be 10.0.2.15 at once.

PPP negotiates LCP, then PAP when `login = pap`, then IPCP, which gives
the address and both DNS servers. Van Jacobson compression, CHAP, CCP and
IPv6 are refused, and clients carry on without them. SLIP has no
negotiation: when the modems connect the server prints a line such as
`SLIP: your address is 10.0.2.15, gateway 10.0.2.2, DNS 10.0.2.3, MTU 1006.`
and then carries packets; compressed SLIP is not offered. Ping reaches the
gateway and DNS addresses only, since ICMP to the internet needs
privileges here.

### A sound card as the phone line

A sound card can be a phone line for a real modem: the card's output goes
to the modem's line and the modem's line comes back to the card's input,
through a line simulator, a telephone hybrid or a phone line interface
that presents a line with loop current. The modem then calls through
synthmodem2 like any other caller, and numbers can ring it.

```ini
[sound card]
;playback = default      ; output device: part of its name (--list-audio)
;capture = default       ; input device
;target = telnet:bbs.example.com   ; where the modem's calls go (default: the digits it dialled)
;dialtone = yes          ; dial tone while the line is idle
;gain_in = 0             ; dB, what the card hears
;gain_out = 0            ; dB, what it plays
;hangup = 10             ; seconds of quiet that end a call (0: never)
;latency = 60            ; ms of audio held each way

[phonebook]
5551234 = echo
7 = sound:card           ; a port's ATDT7 rings the modem on the card
```

While the line is idle it plays dial tone and listens for DTMF; two
seconds after the last digit it dials, so `ATDT5551234` on the real modem
reaches the echo, a BBS or anything the phonebook names. A call to
`sound:NAME`, or to a hunt group with it in, picks the line up at once:
the modem on it has to answer by itself, with `ATA` or `ATS0=1` and a line
simulator that rings it. A line takes one call at a time; a second caller
hears `BUSY`.

The card's 8 kHz differs from ours by a few hundred parts per million. The
line follows the card's clock with a slow tracking loop, and reads what it
captures and writes what it plays through a 64-tap interpolator at that
rate, so the delay each way stays steady and V.34 holds 33600 bps. A sound
card is an analogue line: the modems synthmodem2 runs against it leave out
V.90, as a real analogue line would. A line ends a call after `hangup`
seconds of quiet once the modem was heard, so a modem that drops carrier
without the far end noticing frees the line.

### Caller ID

A port that is rung shows who is calling between the first and second ring,
as a modem on a phone line does, once its software asks with `AT+VCID=1`
(or `AT#CID=1`, as many modems spell it):

```
RING

DATE = 1213
TIME = 1945
NMBR = 5551234
NAME = ALICE

RING
```

`AT+VCID=2` gives the same as the raw Bell 202 MDMF message in hex, for
software that decodes it itself, and `AT+VCID=0` (the factory setting) turns
it off. Like other settings it is kept by `AT&W`. A port that answers on the
first ring (`ATS0=1`) answers before the caller ID comes, as on a real line.

Where the number and name come from:

| Caller | Number | Name |
|---|---|---|
| a port | its `caller_number` | its `caller_name` |
| a SIP call | the user of `P-Asserted-Identity` or `From` | its display name |
| another instance (peer line) | the calling port's, passed along | the calling port's |
| a network caller | none (`NMBR = O`) | its IP address |

A number of `P` is withheld (`NMBR = P`), as is a SIP call with
`Privacy: id` or from `anonymous`. Calling out through SIP, a port's name
(and its number, when no account is used) goes in `From`, so an ATA shows
it to the phone or modem it rings; through an account the provider sets the
number, and `caller_number = P` asks it to withhold it.

### Listening

A modem port plays its calls on the computer's speaker the way a real
modem's speaker does: from the dial tone, through the ringing and the
handshake, until the modems connect (`ATM1`, the factory setting). `ATM0`
keeps it quiet, `ATM2` leaves it on for the whole call, and `ATM3` stays
quiet while dialling. `ATL0` to `ATL3` set the loudness, under the
`[speaker] volume`.

A port dials a phone number as a phone line hears it: dial tone, then each
digit in DTMF (tone length from `S11`, a comma pauses for `S8` seconds), and
the call is placed when the last digit has gone. While the far end rings,
the caller hears ring-back; a busy number plays the busy tone after `BUSY`.
Host names and addresses (`ATDT bbs.example.com:23`) are not dialled with
tones, and nor are bypass ports' data calls.

```ini
[speaker]
device = default      ; part of a device's name (see --list-audio), or none
calls = ports         ; each port by its ATM; all: every audio call at once
volume = 60           ; 0 to 100
latency = 100         ; ms of sound held ahead of the device

[record]
dir = calls           ; record every audio call: calls/call-20261213-061502-7.wav
```

The speaker works on Windows (WASAPI, DirectSound), Linux (PulseAudio,
ALSA, JACK) and macOS, found when synthmodem2 starts; nothing extra is needed
to build. On a machine with no sound card, such as a headless Raspberry Pi,
set `device = none`. With `calls = all` you hear every audio call the server
carries, which suits a server whose callers come from the network.
Recordings are 8 kHz 16-bit stereo WAV: the caller's modem on the left, the
answerer's on the right, from the first ring to the hang-up. Data calls have
no audio and are not recorded. In virtual time (`--fast`) the speaker is off;
recording still works.

### A worse line: noise, loss, echo and hits

Every audio call runs over a perfect line unless `[line]` says otherwise.
Real lines were never perfect, and how a modem copes is half the story:
whether it trains at 14400 or falls back, whether error correction saves
the data. The impairments apply to both ways of every audio call, each way
with its own noise:

| Setting | |
|---|---|
| `loss` | the line's loss, 0 to 40 dB |
| `noise` | white noise at this level, -90 to 0 dBm0 (`off` by default; -50 is a quiet line, -30 a bad one) |
| `band` | `yes`: only 300 to 3400 Hz gets through, as on an analog phone line |
| `echo` | the far end's echo, this many dB below the talker (6 to 60; `off` by default) |
| `echo_delay` | how late the echo comes back, 20 to 500 ms (default 30); the modems' echo cancellers have to deal with it |
| `hits` | impulse hits a minute: short bursts of noise that cost a few bits |

```
[line]
loss = 10
noise = -45
band = yes
echo = 15
echo_delay = 60
hits = 6
```

The speaker and recordings hear the impaired line, as the modems do.
Without error correction (`AT+ES=1`) a hit shows up as garbage on the
screen; with V.42 the damaged frame is sent again.

### Dialling out over TLS and SSH

The gateway modem can carry a call's data to a host over TLS or SSH as
well as plain telnet. The modem side is the same: your terminal program
dials, two modems train, and CONNECT comes once the host has taken the
connection.

```ini
[phonebook]
1 = telnets:bbs.example.com        ; telnet inside TLS, port 992
2 = tls:bbs.example.com:6023       ; raw bytes inside TLS
3 = ssh:bbs.example.com            ; asks "login as:" over the line
4 = ssh:guest@bbs.example.com:2222 ; asks the password, if the host wants one
5 = ssh:joe:secret@shell.example.com
```

Or dial one straight: `ATDT ssh:bbs.example.com`.

**TLS** checks the host's certificate against the system's trusted
authorities (on Windows, the Windows store), and that it is for the name
dialled. Many BBSes use a certificate they made themselves: give it to
`[tls] ca_file` (a PEM file) to trust just that one, or set `verify = no` to
take any certificate, which still encrypts the line but no longer proves
who is at the other end. A refused certificate gives NO CARRIER, with the
reason in the log.

**SSH** logs in the way a terminal program does, over the line once the
modems connect: `login as:` if the number gives no user (or `[ssh] user`
sets one), then the password, or the host's own questions, with three tries.
What you type at the password prompt is not echoed. The host gets a terminal
of the port's `term` type (or `[ssh] term`), 80 by 24. A password written in
the phonebook is sent as is and never shown in the log, but keep the file
private.

A host's key is remembered in `[ssh] known_hosts` (`ssh_known_hosts` in the
working directory) the first time; with `new_hosts = refuse` only hosts
already in the file are called. If a known host's key changes, the call is
refused and the caller is told why: remove the host's line from the file if
the change is expected. Logging in with a key file is not supported yet.

```ini
[tls]
verify = yes
ca_file = mybbs.pem

[ssh]
known_hosts = /var/lib/synthmodem2/ssh_known_hosts
new_hosts = accept
```

### Operator dashboard

The server can serve a web page that shows what it is doing, refreshed
every second: each call in progress (its number, the two ends, caller ID,
how long it has rung and been up, and the modulation and speed each modem
reached), every port and sound line with its state and what it is attached
to, how busy the echo, gateway and dial-up pools are, the listeners and how
many callers each has, the hunt groups, and the SIP accounts and peer
line. Each call has a button that hangs it up.

```
synthmodem2 -c synthmodem2.ini --dashboard
```

and open <http://127.0.0.1:8080/>. In the configuration file:

```ini
[dashboard]
listen = 127.0.0.1:8080   ; [HOST:]PORT; a bare port means this machine only
;password = something     ; the browser asks for it (any user name)
```

With no password the page answers this machine only, and only requests
that name it (`localhost`, `127.0.0.1` or `[::1]`), so a page on another
site cannot read it through a DNS trick. Listening on any other address
needs a password; the server refuses to start otherwise. A password is sent
with HTTP Basic authentication, in the clear, so on a network you do not
trust put the page behind a TLS proxy or reach it through an SSH tunnel.
`--dashboard` on the command line sets `listen`, and `--check` shows where
the page will be.

Programs can read the same data: `GET /api/status` returns it as JSON, and
`POST /api/hangup?id=N` with the header `X-Synthmodem: 1` hangs call `N`
up. The header is there so that another site's page cannot send the
request from your browser.

### How many calls a machine carries

Every audio call runs one or two whole modems in software, so the number of
calls at once is set by the CPU. `--bench` measures it on the machine at
hand: it places CALLS calls (8 by default) to the echo service at once, with
both modems held to MOD (`V32B` by default), waits until every call has
connected, then sends data through them all for SECS seconds of line time (20)
and times the CPU it took. No configuration file, network or sound card is
used.

```
$ synthmodem2 --bench 8,V34,10
all connected (CONNECT 33600) after 12.0 s of line, 3.30 s of CPU
10 s of line took 0.72 s of CPU: 13.9x real time
one core keeps up with about 110 such calls at once (220 modems)
data: 250368 bytes sent, 245776 echoed back; 8 of 8 calls carried it
```

On one core of a small cloud machine (a release build), a call with both
modems emulated costs very different amounts by modulation:

| Modulation | Calls per core |
|---|---|
| V.22bis (2400) | about 330 |
| V.34 (33600) | about 110 |
| V.32bis (14400) | about 8 |

V.32bis is by far the dearest, at about 14 times the CPU of a V.34 call. Training costs more than data: V.34's first 12 seconds take
about four times the CPU of the same time carrying data, so many calls that
connect at the same moment need headroom. A call to a real modem (a SIP line,
a sound card, a serial port in bypass) runs one emulated modem, not two, so it
should cost about half. All calls run on the one loop thread, so a machine with more
cores carries no more calls yet.

## Configuration

An INI file; [synthmodem2.ini](synthmodem2.ini) is a commented example. A
`;` or `#` at the start of a line, or after a blank, starts a comment.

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
| `caller_number` | the number this port shows when it calls: digits, `+ * #` (spaces and dashes are dropped), or `P` to withhold it |
| `caller_name` | the name it shows: up to 15 plain characters |

The answer side and the network:

| Section | Settings |
|---|---|
| `[service echo]` | `nodes`: echo calls at once (default 4) |
| `[service gateway]` | `nodes`: telnet, TCP and menu calls at once (default 8) |
| `[menu]` | `banner` (`\n` for a line break, `{bps}` and `{protocol}` for the connection), `prompt` (default `CONNECT>`), `port` (for a host typed alone, default 23), `allow` and `block` (names, `*.domain`, or `a.b.c.d/bits`; block defaults to `169.254.0.0/16`), `idle` (seconds at the prompt before hanging up, default 300, 0 for never), `escape` (`no` to turn Ctrl+] off); see [the telnet gateway](#a-telnet-gateway-for-real-modems) |
| `[hunt NAME]` | `ports`: the ports `hunt:NAME` rings, first free one first |
| `[listen NAME]` | `address` (`[HOST:]PORT`), `target` (what callers dial), `mode` (`telnet` or `raw`), `callers` (at once, default 4), `bypass` |
| `[peer]` | `listen` (`[HOST:]PORT`), `target` (what peer calls ring; default the gateway's menu), `calls` (at once, default 4); see [peer lines](#two-instances-peer-lines) |
| `[sip]` | `listen`, `public`, `rtp`, `target` (what calls in ring; default the gateway's menu), `calls`, `calls_per_source`, `jitter`; see [SIP](#sip-real-phone-numbers-and-atas) |
| `[sip account NAME]` | `server`, `user`, `password`, `domain`, `proxy`, `register`, `expires` (default 600 s), `target` |
| `[tls]` | `verify` (default `yes`), `ca_file`; see [TLS and SSH](#dialling-out-over-tls-and-ssh) |
| `[ssh]` | `known_hosts` (default `ssh_known_hosts`), `new_hosts` (`accept` or `refuse`), `user`, `term` |
| `[line]` | `tones`: `no` for silence instead of dial tone, DTMF and ring-back (default `yes`); `loss`, `noise`, `band`, `echo`, `echo_delay`, `hits`: see [a worse line](#a-worse-line-noise-loss-echo-and-hits) |
| `[speaker]` | `device`, `calls`, `volume`, `latency` (see [Listening](#listening)) |
| `[record]` | `dir`: record every audio call to WAV files here |
| `[service ppp]` | `nodes` (PPP and SLIP calls at once, default 4), `address`, `gateway`, `dns`, `localhost`, `internet`, `login` (`none` or `pap`), `user`, `password`; see [dial-up networking](#dial-up-networking-ppp-and-slip) |
| `[sound NAME]` | `playback`, `capture`, `target`, `dialtone`, `gain_in`, `gain_out`, `hangup`, `latency`; see [sound card](#a-sound-card-as-the-phone-line) |

Phonebook targets:

| Target | Answer side |
|---|---|
| `echo` | a modem from the echo pool that answers and echoes |
| `telnet:host[:port]` | a telnet host through a gateway modem (port 23 by default) |
| `tcp:host:port` | a raw TCP socket through a gateway modem |
| `telnets:host[:port]` | a telnet host over TLS (port 992 by default) |
| `tls:host:port` | a raw TCP socket over TLS |
| `ssh:[user[:password]@]host[:port]` | an SSH login with a terminal (port 22 by default) |
| `menu` | a gateway modem that asks the caller which host to reach |
| `port:name` | another modem port on this server |
| `hunt:name` | the first free port of a hunt group |
| `peer:host[:port]` | another synthmodem2's peer line, which rings its target there (port 6400 by default) |
| `sip:NUMBER@ACCOUNT` | a SIP call through an account |
| `sip:user@host[:port]` | a SIP call straight to a host, such as an ATA (port 5060 by default) |
| `sound:name` | the real modem on a sound line |
| `ppp` | dial-up networking: a PPP server for the calling computer |
| `slip` | the same with SLIP |

Numbers in the phonebook may be written with punctuation (`555-1234`,
`(555) 123-4567`); it is ignored when matching. A telnet host that refuses the
connection gives `BUSY`, and one that cannot be found gives `NO CARRIER`; a
pool or hunt group with no free answerer gives `BUSY`, and a port that rings
out gives `NO CARRIER`, as a real modem's unanswered call does (a network
caller is told `NO ANSWER`). An entry numbered `*` takes every phone number that is
not listed, with `%s` in its target standing for the number dialled. With no
`*` entry, a phone number that is not listed reaches the gateway's menu, so
`ATDT` and any number gets the prompt.

### Settings on the command line

Every setting can be given on the command line instead of in a file, as
`--SECTION.KEY=VALUE`, with a dot for each word of the section's name:

```
synthmodem2 --port.vcom.dte=pty:/tmp/vmodem0 --port.vcom.init=ATE0 \
            --sip.account.voip.server=sip.example.net --sip.account.voip.user=15551234567
```

(`--set SECTION.KEY=VALUE` is the same.) The common ones have short forms:

| Option | Same as |
|---|---|
| `--port NAME[=DTE]` | `[port NAME]` with `dte = DTE` (default `stdio`) |
| `-n`, `--number NUMBER=TARGET` | a phonebook line `NUMBER = TARGET` |
| `--listen [HOST:]PORT=TARGET[,raw][,bypass][,callers=N]` | a `[listen]` section: callers to that address reach `TARGET` |
| `--peer [HOST:]PORT[=TARGET]` | `[peer]` with `listen` and `target` |
| `--sip [HOST:]PORT[=TARGET]` | `[sip]` with `listen` and `target` |
| `--log LEVEL` | `[general] log` |
| `--record DIR` | `[record] dir` |
| `--dashboard [[HOST:]PORT]` | `[dashboard] listen` |

A file and the command line work together: the command line adds to what
the file says. A setting given in both with different values is an
error, as is one given twice on the command line, so neither ever quietly
wins. A misspelt section is an error too. Passwords are better kept in the
file, since other users of the machine can see a command line.

## Extending synthmodem2

There are three levels, from no code at all to a new kind of line.

**No code.** Most new services are a program on a TCP port: point a
phonebook number at it with `tcp:` or `telnet:`, and the gateway modem
connects each call to it ([your own service](#your-own-service-without-code)).
socat turns a program on stdin and stdout into such a port. A raw listener
gives any program a calling modem, and the dashboard's JSON API lets a
program watch and hang up calls. An FTP gateway, a door game or a test
harness can be built this way in any language.

**The modem library.** [libsynthmodem](libsynthmodem/README.md) is the
modem itself, kept separate and usable on its own: C89, no dependencies,
building for Linux, Windows and DOS. Its API takes 8 kHz audio blocks in and
out, with a Hayes AT layer (`sm_hayes`) on top, so any program can be a
modem: a softmodem driver, an emulator's serial port, or a test tool. Its
README documents the API and the AT commands. synthmodem2 uses only that
public API.

**The server, in C.** Everything in a call is an *end* (`src/call.h`): a set
of callbacks that send and hear audio blocks or bytes, ring, answer and end.
The exchange (`src/exchange.c`) joins a calling end to an answering end,
whatever each one is. Ends that already exist show the pattern:

| To add | Start from |
|---|---|
| A service that answers with a modem and handles the bytes, like the telnet gateway or PPP | `src/bridge.c` (the gateway and echo), `src/ppp.c` |
| A new phonebook target | `src/phonebook.c` (parse it), then a case in `sm2_exchange_dial` (`src/exchange.c`) |
| A new way to reach the far end with audio, like SIP or peer lines | `src/peer.c` (simplest), `src/sip.c` |
| A new kind of serial line for a port | `src/dte_dev.c` |
| A new place to watch calls | taps in `src/call.h`; the speaker, recorder and line impairments are taps |

An end never calls into another end. The exchange drives every call from
one 20 ms clock, on one thread, so new code needs no locks. Each new part
should get a unit test like those in `tests/` (`tests/harness.h` drives a
modem port in virtual time) and an end-to-end scenario in `tests/e2e/e2e.py`.
[CLAUDE.md](CLAUDE.md) holds the code's conventions and architecture notes.

## Tests

`ctest` runs the unit and whole-call tests in virtual time, which take
seconds. With Python 3 present, it also runs end-to-end tests of the real
program in real time, with every program around it played by
[tests/e2e/e2e.py](tests/e2e/e2e.py) (`list` names them):

- **pipe:** two instances joined by a peer line, with netcat at each end,
  and the dashboard showing the call.
- **terminal:** a terminal on a TCP serial line dials a telnet BBS, hangs up,
  gets BUSY, and the call is recorded.
- **sip_direct:** a terminal dials over SIP from one instance straight to
  another, whose SIP line rings a BBS through its gateway modem.
- **sip_provider:** a SIP provider (a registrar and proxy with digest
  authentication) carries two callers to a two-line BBS.
- **bbs_network:** two network callers each reach their own BBS node.
- **ppp:** a dial-up client brings PPP up, gets an address and pings.
- **ppp_sip:** the same, answered by a SIP line set to `ppp`, called as a
  modem behind an ATA would call it.
- **dosbox:** a real DOSBox-X dials a BBS from a batch file (skipped when it
  isn't installed).
- **menu:** a terminal dials over SIP, as a modem behind an ATA would with
  no digits passed on, into a line with nothing set: the gateway's menu. It
  picks a BBS by typing its address, leaves with Ctrl+], and quits.
- **config_clash:** the file and the command line add up, and a clash is
  refused.

They take a few minutes; `ctest -LE e2e` leaves them out.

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


`-DSM2_AUDIO=OFF` builds without the sound device (and without
third_party/miniaudio); recording still works.

Dialling out over TLS needs OpenSSL (1.1.1 or later), and over SSH, libssh
(0.9 or later). Both are found when you configure, and the build goes ahead
without either; `synthmodem2 --version` says which it has. On Debian, Ubuntu
and Raspberry Pi OS:

```
sudo apt install libssl-dev libssh-dev
```

On Windows, install them with [vcpkg](https://vcpkg.io)
(`vcpkg install openssl libssh`) and configure with
`-DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake`.
`-DSM2_TLS=OFF` and `-DSM2_SSH=OFF` leave them out on purpose.

## Downloads

Each release on the [Releases page](https://github.com/synexo/synthmodem2/releases)
has one package per system, each with the program, this README, the
licence and the example `synthmodem2.ini`:

| Package | For |
|---|---|
| `synthmodem2-<version>-windows-x86_64.zip` | 64-bit Windows; one `.exe`, nothing to install |
| `synthmodem2-<version>-linux-x86_64.tar.gz` | 64-bit Linux on a PC |
| `synthmodem2-<version>-linux-arm64.tar.gz` | 64-bit Raspberry Pi OS and other ARM64 Linux |
| `synthmodem2-<version>-linux-armhf.tar.gz` | 32-bit Raspberry Pi OS |

`SHA256SUMS` lists each package's checksum. The Linux programs are built on
Ubuntu 22.04, so they run on it, Debian 12, Raspberry Pi OS Bookworm and
anything newer. The x86_64 and arm64 programs can dial out over TLS and SSH
when OpenSSL 3 and libssh are installed
(`sudo apt install libssl3 libssh-4`); the Windows and 32-bit ARM programs
are built without them (`synthmodem2 --version` says which a program has).
The Linux packages also hold `contrib/`: a systemd unit and the settings for
[an external modem](#an-external-modem-on-a-serial-cable).

Every push to `main` and every pull request also builds all of them; the
builds are under **Artifacts** at the bottom of that run's page on the
[Actions tab](https://github.com/synexo/synthmodem2/actions) for 90 days.

To make a release, set `SM2_VERSION` in `src/version.h`, merge it, and push
a tag named `v` and that version:

```
git tag v0.1.0
git push origin v0.1.0
```

The Release workflow builds and tests every package and puts them on a new
release for that tag, with notes made from the pull requests since the last
one. It stops if the tag and `SM2_VERSION` differ.

## Status

Built in steps, one pull request each:

| Step | What | State |
|---|---|---|
| 1 | Foundation: CMake build for Windows and Linux, CI, main loop, config file, phonebook, console port, a local echo modem to call | done |
| 2 | tcpser features over modem audio: serial ports, virtual COM ports, TCP for DOSBox, telnet and raw TCP through a gateway modem, network callers that ring, bypass | done |
| 3 | Two sides joined by an exchange, many calls at once, service pools, hunt groups, listeners, stored profiles, a serial port as a real external modem (flow control, locked rate), ARM builds for a Raspberry Pi | done |
| 4 | Listening to the call: each port's speaker under `ATM` and `ATL`, dial tone, DTMF, ring-back and busy tones, every call to the speaker if you like, and recording calls to WAV | done |
| 5 | Two instances: modem audio between machines over TCP, on one machine or across a network, with no SIP | done |
| 6 | SIP with real phone numbers: register with a provider, dial out, answer for a BBS or the telnet gateway, several lines, a playout buffer that follows the far clock | done |
| 7 | Sound card as the phone line: a real modem wired to the card dials out with DTMF or is called, at V.34 speeds, with the card's clock followed both ways | done |
| 8 | Dial-up networking: PPP and SLIP servers that put a computer that dials in on the network, through this machine's own sockets, with no root | done |
| 9 | Caller ID: every call carries the caller's number and name, which a rung port shows between the first and second ring under `AT+VCID` | done |
| 10 | A worse line: loss, noise, the telephone band, echo and impulse hits on every audio call | done |
| 11 | Dialling out over TLS and SSH: the gateway modem's data to a telnet BBS over TLS, or an SSH login with a terminal | done |
| 12 | A load benchmark: how many calls at once one CPU core carries, for each modulation | done |
| 13 | An operator dashboard: a web page with the calls in progress, ports and lines, service pools, listeners, hunt groups and SIP and peer lines, and a button to hang a call up | done |
| 14 | Every setting on the command line as well as in the file; end-to-end tests of the real program, SIP, PPP and DOSBox-X included; a recipe in this README for each use | done |

DOS builds of the server are not planned for now; the library itself still
builds for DOS (see its README).

### Checked only in software so far

CI and the tests run every call in software, one emulated modem against
another. These still want a run on real equipment:

| Area | What to try |
|---|---|
| Speaker | `ATM1` on a port, and `--list-audio` picking an output device |
| Windows serial | a real COM port, and a com0com pair for a terminal program |
| DOSBox | DOSBox (the e2e test uses DOSBox-X), and either one on Windows; DOSBox-X's `directserial` on a real serial port |
| Serial external modem | a Raspberry Pi with a USB serial adapter serving a retro or modern PC |
| Peer line | two machines on a network calling each other |
| SIP | an ATA with a real modem plugged in; inbound calls from a provider; outbound V.34 and V.90 over a provider |
| Caller ID | an ATA, or a real modem behind one, showing the caller's number and name |
| Sound card | a real modem wired to the card, dialling and answering |
| Dial-up networking | a real PC dialling in with PPP and with SLIP |
| TLS and SSH | real BBSes over TLS and SSH; on Windows, TLS checked against the system certificate store |

## Repository layout

```
src/                 the server
  main.c             start-up and the command line
  loop.c             the main loop: sockets and 20 ms tickers, real or virtual time
  exchange.c         the exchange: the two sides, services, hunt groups, listeners, every call's clock
  call.h             calls, their two ends and their taps
  callerid.c         caller ID numbers and names, as configured and as networks give them
  bridge.c           ends made of a modem and bytes: the echo, the gateway, dial-up networking, a network caller
  ppp.c              PPP and SLIP servers
  nat.c              the user-mode network behind them: TCP, UDP, DNS and ping
  lookup.c           name lookups on a thread, so a slow resolver stalls no call
  peer.c             peer lines: modem audio to and from another instance, with a jitter buffer
  sip.c              SIP lines: calls in and out, accounts and registration, RTP
  sipmsg.c, md5.c    SIP messages, SDP and digest authentication
  jbuf.c             the playout buffer that follows the far end's clock, and the interpolator
  sound.c            a sound card as a phone line, with dtmf.c and resamp.c
  impair.c           a worse line: loss, noise, band, echo and hits
  g711.c             mu-law and A-law
  port.c             a modem port: a Hayes modem and its DTE, as an end on the exchange
  far.c              the emulated modem inside a bridge
  speaker.c, audio.c the speaker: ATM and ATL, one mixer for every call
  audio_ma.c         the sound devices, through miniaudio (audio_none.c without it)
  tones.c            dial tone, DTMF, ring-back and busy
  record.c           recording calls to WAV
  bench.c            --bench: calls per CPU core
  dash.c             the operator dashboard: a small web server, the status as JSON, and hang-ups
  dash.html          the dashboard's page; tools/dashpage.py turns it into dashpage.h
  conn.c, net.c      TCP connections, with telnet; sockets and name lookup
  tls.c, ssh.c       TLS and SSH under a connection (secure.h), each optional
  dte.h, dte_*.c     DTE sides: the console; serial, pty and TCP
  config.c           the INI file
  cli.c              settings on the command line, and laying them over the file
  phonebook.c        numbers and targets
  plat.c, log.c      platform layer, logging
tests/               unit tests and whole-call tests, run by ctest
tests/e2e/           end-to-end tests: the real program with terminals, BBSes, a SIP provider,
                     a PPP client and DOSBox-X around it
cmake/               toolchain files (Windows, 32-bit ARM)
tools/               dashpage.py, which builds src/dashpage.h from src/dash.html
contrib/             a systemd unit and an external-modem configuration
libsynthmodem/       the software modem library, with its own README, tests and DOS builds
third_party/         miniaudio, for the sound device
synthmodem2.ini      example configuration
```

## Licence

GPL-3.0-or-later, the same as libsynthmodem. See [LICENSE](LICENSE), and
[libsynthmodem/NOTICE](libsynthmodem/NOTICE) for the third-party notices that
travel with the library. [miniaudio](third_party/miniaudio/README.md), which
plays the speaker, is public domain (Unlicense) or MIT No Attribution, at
your choice.
