#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Joseph Quinn
#
# End-to-end tests: the real synthmodem2 program, started as a user would
# start it, in real time, with the programs around it played by this script:
# netcat, a terminal program on a TCP serial port (as DOSBox's null modem
# connects), telnet BBSes, a SIP provider that registers accounts and relays
# calls, and a dial-up networking client.  Each scenario is one ctest test:
#
#     e2e.py PATH/TO/synthmodem2 SCENARIO     (or "list", or "all")
#
# Only the standard library, so it runs wherever Python 3 does.

import hashlib
import json
import os
import random
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

BIN = None
WORK = None
VERBOSE = bool(os.environ.get("V"))


class Fail(Exception):
    pass


class Skip(Exception):
    pass


def check(cond, what):
    if not cond:
        raise Fail(what)


def log(*a):
    if VERBOSE:
        print("  ", *a, flush=True)


def free_port(kind=socket.SOCK_STREAM):
    s = socket.socket(socket.AF_INET, kind)
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def wait_tcp(port, secs=10):
    end = time.time() + secs
    while time.time() < end:
        try:
            socket.create_connection(("127.0.0.1", port), 0.5).close()
            return
        except OSError:
            time.sleep(0.05)
    raise Fail("nothing listens on port %d" % port)


# ---------------------------------------------------------------- servers --

class Server:
    """synthmodem2 itself, with its log kept for when a test fails."""
    count = 0

    def __init__(self, *args, ini=None, ready=()):
        Server.count += 1
        self.name = "server%d" % Server.count
        self.logpath = os.path.join(WORK, self.name + ".log")
        argv = [BIN, "--no-console", "-v"]
        if ini is not None:
            path = os.path.join(WORK, self.name + ".ini")
            with open(path, "w") as f:
                f.write(ini)
            argv += ["-c", path]
        argv += list(args)
        log(" ".join(argv))
        self.logf = open(self.logpath, "w")
        self.proc = subprocess.Popen(argv, stdin=subprocess.DEVNULL, stdout=self.logf,
                                     stderr=subprocess.STDOUT, cwd=WORK)
        # ready once it logs its start line (probing a listener would ring it)
        end = time.time() + 10
        while time.time() < end and not re.search(r"server\s+synthmodem2 \S+, ", self.text()):
            if self.proc.poll() is not None:
                break
            time.sleep(0.05)
        if not re.search(r"server\s+synthmodem2 \S+, ", self.text()):
            self.stop()
            raise Fail("%s did not start; its log:\n%s" % (self.name, self.text()))
        time.sleep(0.2)

    def text(self):
        self.logf.flush()
        with open(self.logpath, errors="replace") as f:
            return f.read()

    def stop(self):
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(10)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()
        self.logf.close()


class Bbs:
    """A telnet BBS: a banner, then it echoes each line with a prefix."""

    def __init__(self, banner="WELCOME"):
        self.banner = banner
        self.sock = socket.socket()
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(8)
        self.port = self.sock.getsockname()[1]
        self.callers = 0
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        while True:
            try:
                c, _ = self.sock.accept()
            except OSError:
                return
            self.callers += 1
            threading.Thread(target=self.serve, args=(c, self.callers), daemon=True).start()

    def serve(self, c, n):
        try:
            c.sendall(("%s %d\r\n" % (self.banner, n)).encode())
            while True:
                d = c.recv(4096)
                if not d:
                    break
                d = bytes(b for b in d if b != 255 and 32 <= b < 127 or b in (13, 10))
                if d:
                    c.sendall(b"BBS:" + d)
        except OSError:
            pass
        c.close()

    def close(self):
        self.sock.close()


class Sink:
    """A program that listens and keeps what it is sent (nc -l)."""

    def __init__(self):
        self.sock = socket.socket()
        self.sock.bind(("127.0.0.1", 0))
        self.sock.listen(1)
        self.port = self.sock.getsockname()[1]
        self.data = bytearray()
        self.done = threading.Event()
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        c, _ = self.sock.accept()
        while True:
            d = c.recv(65536)
            if not d:
                break
            self.data += d
        c.close()
        self.done.set()


class Term:
    """A terminal program on a modem's serial port: a TCP connection to a
    port's tcp: DTE, as DOSBox's null modem (transparent) or a terminal on a
    virtual COM port makes."""

    def __init__(self, port):
        self.s = socket.create_connection(("127.0.0.1", port), 5)
        self.s.settimeout(0.1)
        self.buf = b""
        time.sleep(0.2)

    def send(self, data):
        self.s.sendall(data.encode() if isinstance(data, str) else data)

    def pump(self):
        try:
            d = self.s.recv(65536)
            if d == b"":
                return False
            self.buf += d
        except socket.timeout:
            pass
        return True

    def expect(self, what, secs=30):
        end = time.time() + secs
        w = what.encode()
        while time.time() < end:
            if w in self.buf:
                i = self.buf.index(w) + len(w)
                seen, self.buf = self.buf[:i], self.buf[i:]
                return seen
            if not self.pump():
                break
        raise Fail("waited %d s for %r, saw %r" % (secs, what, self.buf[-400:]))

    def at(self, cmd, want="OK", secs=10):
        self.send(cmd + "\r")
        return self.expect(want, secs)

    def hangup(self):
        time.sleep(1.2)
        self.send("+++")
        self.expect("OK", 5)
        self.at("ATH")

    def close(self):
        self.s.close()


def dashboard(port):
    with urllib.request.urlopen("http://127.0.0.1:%d/api/status" % port, timeout=5) as r:
        return json.loads(r.read())


# ------------------------------------------------------- a SIP provider ---

class SipProvider:
    """A SIP registrar and stateless proxy, as a provider runs: accounts
    register with digest authentication, and a call to an account's number
    is relayed to where that account registered.  Calls must authenticate
    too (407).  Audio flows between the two ends directly."""

    REALM = "e2e.test"

    def __init__(self, users):
        self.users = dict(users)            # number -> password
        self.where = {}                     # number -> (host, port)
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.port = self.sock.getsockname()[1]
        self.invites = 0
        self.log = []
        threading.Thread(target=self.run, daemon=True).start()

    @staticmethod
    def headers(msg):
        head = msg.split("\r\n\r\n", 1)[0].split("\r\n")
        return head[0], head[1:]

    @staticmethod
    def get(lines, name):
        for l in lines:
            k, _, v = l.partition(":")
            if k.strip().lower() == name.lower():
                return v.strip()
        return None

    def respond(self, msg, addr, code, reason, extra=""):
        first, lines = self.headers(msg)
        keep = [l for l in lines if l.split(":", 1)[0].strip().lower() in ("via", "from", "to", "call-id", "cseq")]
        to = [i for i, l in enumerate(keep) if l.lower().startswith("to:")]
        if to and code >= 200 and ";tag=" not in keep[to[0]]:
            keep[to[0]] += ";tag=prov%d" % random.randint(1, 1 << 30)
        out = "SIP/2.0 %d %s\r\n%s\r\n%sContent-Length: 0\r\n\r\n" % (code, reason, "\r\n".join(keep), extra)
        self.sock.sendto(out.encode(), addr)

    def authorised(self, msg, lines, number, header):
        auth = self.get(lines, header)
        if not auth or number not in self.users:
            return False
        p = dict(re.findall(r'(\w+)="?([^",]*)"?', auth))
        method = msg.split(" ", 1)[0]
        ha1 = hashlib.md5(("%s:%s:%s" % (p.get("username"), self.REALM, self.users[number])).encode()).hexdigest()
        ha2 = hashlib.md5(("%s:%s" % (method, p.get("uri"))).encode()).hexdigest()
        if p.get("qop"):
            want = hashlib.md5(("%s:%s:%s:%s:%s:%s" % (ha1, p.get("nonce"), p.get("nc"), p.get("cnonce"),
                                                        p.get("qop"), ha2)).encode()).hexdigest()
        else:
            want = hashlib.md5(("%s:%s:%s" % (ha1, p.get("nonce"), ha2)).encode()).hexdigest()
        return p.get("username") == number and p.get("response") == want

    @staticmethod
    def user_of(uri):
        m = re.search(r"sips?:([^@;>]+)@", uri)
        return m.group(1) if m else None

    def run(self):
        while True:
            try:
                data, addr = self.sock.recvfrom(65536)
            except OSError:
                return
            msg = data.decode(errors="replace")
            if not msg.strip() or "\r\n" not in msg:
                continue                        # a keep-alive
            first, lines = self.headers(msg)
            if len(first.split(" ")) < 3:
                continue
            self.log.append(first)
            if first.startswith("SIP/2.0"):
                self.relay_response(msg, lines)
                continue
            method, uri = first.split(" ")[0:2]
            frm = self.get(lines, "From") or ""
            caller = self.user_of(frm)
            challenge = 'Digest realm="%s", nonce="%08x", algorithm=MD5, qop="auth"' % (
                self.REALM, random.randint(0, 1 << 31))
            if method == "REGISTER":
                if not self.authorised(msg, lines, caller, "Authorization"):
                    self.respond(msg, addr, 401, "Unauthorized", "WWW-Authenticate: %s\r\n" % challenge)
                    continue
                contact = self.get(lines, "Contact") or ""
                m = re.search(r"@([\d.]+):(\d+)", contact)
                self.where[caller] = (m.group(1), int(m.group(2))) if m else addr
                self.respond(msg, addr, 200, "OK", "Contact: %s;expires=600\r\nExpires: 600\r\n" % contact)
                continue
            if method == "INVITE" and not self.authorised(msg, lines, caller, "Proxy-Authorization"):
                self.respond(msg, addr, 407, "Proxy Authentication Required",
                             "Proxy-Authenticate: %s\r\n" % challenge)
                continue
            if method == "ACK" and self.user_of(uri) not in self.where and ("%d" % self.port) in uri:
                continue                    # the ACK for our own 407
            self.relay_request(msg, addr, uri)

    def relay_request(self, msg, addr, uri):
        callee = self.user_of(uri)
        if callee in self.where:
            dest = self.where[callee]
        else:
            m = re.search(r"@([\d.]+):(\d+)", uri)
            if not m:
                self.respond(msg, addr, 404, "Not Found")
                return
            dest = (m.group(1), int(m.group(2)))
        if msg.startswith("INVITE"):
            self.invites += 1
        head, body = msg.split("\r\n\r\n", 1)
        lines = head.split("\r\n")
        # mark where the request came from, as a proxy must, then our own Via
        for i, l in enumerate(lines):
            if l.lower().startswith("via:"):
                if ";received=" not in l:
                    lines[i] = l + ";received=%s" % addr[0]
                lines[i] = re.sub(r";rport(?!=)", ";rport=%d" % addr[1], lines[i])
                break
        branch = "z9hG4bKprov%d" % random.randint(1, 1 << 30)
        lines.insert(1, "Via: SIP/2.0/UDP 127.0.0.1:%d;branch=%s" % (self.port, branch))
        for i, l in enumerate(lines):
            if l.lower().startswith("max-forwards:"):
                lines[i] = "Max-Forwards: %d" % (int(l.split(":")[1]) - 1)
        self.sock.sendto(("\r\n".join(lines) + "\r\n\r\n" + body).encode(), dest)

    def relay_response(self, msg, lines):
        head, body = msg.split("\r\n\r\n", 1)
        hl = head.split("\r\n")
        vias = [i for i, l in enumerate(hl) if l.lower().startswith("via:")]
        if not vias or ("127.0.0.1:%d" % self.port) not in hl[vias[0]]:
            return
        del hl[vias[0]]
        if len(vias) < 2:
            return
        nxt = hl[vias[1] - 1]
        host = re.search(r"received=([\d.]+)", nxt)
        port = re.search(r"rport=(\d+)", nxt)
        sent = re.search(r"UDP ([\d.]+):(\d+)", nxt)
        dest = (host.group(1) if host else sent.group(1), int(port.group(1)) if port else int(sent.group(2)))
        self.sock.sendto(("\r\n".join(hl) + "\r\n\r\n" + body).encode(), dest)

    def close(self):
        self.sock.close()


# ------------------------------------------------------------ PPP client ---

def fcs16(data):
    fcs = 0xFFFF
    for b in data:
        fcs ^= b
        for _ in range(8):
            fcs = (fcs >> 1) ^ 0x8408 if fcs & 1 else fcs >> 1
    return fcs ^ 0xFFFF


def hdlc(proto, payload):
    body = b"\xff\x03" + struct.pack(">H", proto) + payload
    body += struct.pack("<H", fcs16(body))
    out = bytearray(b"\x7e")
    for b in body:
        if b in (0x7E, 0x7D) or b < 0x20:
            out += bytes((0x7D, b ^ 0x20))
        else:
            out.append(b)
    return bytes(out + b"\x7e")


def unhdlc(stream):
    frames = []
    for raw in stream.split(b"\x7e"):
        if len(raw) < 4:
            continue
        f, esc = bytearray(), False
        for b in raw:
            if esc:
                f.append(b ^ 0x20)
                esc = False
            elif b == 0x7D:
                esc = True
            else:
                f.append(b)
        if fcs16(bytes(f[:-2])) != struct.unpack("<H", bytes(f[-2:]))[0]:
            continue
        f = bytes(f[:-2])
        if f[:2] == b"\xff\x03":
            f = f[2:]
        proto = f[0] if f[0] & 1 else struct.unpack(">H", f[:2])[0]
        frames.append((proto, f[1:] if f[0] & 1 else f[2:]))
    return frames


class PppClient:
    """Just enough of a PPP client to bring the link up: LCP, then IPCP for
    an address, then a ping to the gateway."""
    LCP, IPCP, IP = 0xC021, 0x8021, 0x0021

    def __init__(self, term):
        self.t = term
        self.raw = b""
        self.seen = []

    def frames(self, secs):
        end = time.time() + secs
        while time.time() < end:
            self.t.pump()
            if b"\x7e" in self.t.buf:
                cut = self.t.buf.rindex(b"\x7e")
                chunk, self.t.buf = self.t.buf[:cut + 1], self.t.buf[cut + 1:]
                got = unhdlc(self.raw + chunk)
                self.raw = b""
                if got:
                    return got
        return []

    def run(self):
        ident = 1
        self.t.send(hdlc(self.LCP, bytes((1, ident, 0, 4))))           # Configure-Request, no options
        lcp_up = ip = None
        acked_ipcp = False
        end = time.time() + 20
        while time.time() < end and not (lcp_up and ip and acked_ipcp):
            for proto, p in self.frames(2):
                code, pid = p[0], p[1]
                log("ppp in", hex(proto), code)
                if proto == self.LCP and code == 1:                   # their request: agree
                    self.t.send(hdlc(self.LCP, bytes((2,)) + p[1:]))
                elif proto == self.LCP and code == 2:
                    lcp_up = True
                    self.t.send(hdlc(self.IPCP, bytes((1, 9, 0, 10, 3, 6, 0, 0, 0, 0))))
                elif proto == self.IPCP and code == 1:
                    self.t.send(hdlc(self.IPCP, bytes((2,)) + p[1:]))
                    self.gateway = p[4 + 2:4 + 6] if len(p) >= 10 and p[4] == 3 else None
                    acked_ipcp = True
                elif proto == self.IPCP and code == 3:                # Nak: here is your address
                    ip = p[6:10]
                    self.t.send(hdlc(self.IPCP, bytes((1, 10, 0, 10, 3, 6)) + ip))
                elif proto == self.IPCP and code == 2:
                    ip = p[6:10]
        return lcp_up, ip, getattr(self, "gateway", None)

    def ping(self, src, dst):
        def csum(b):
            if len(b) % 2:
                b += b"\0"
            s = sum(struct.unpack("!%dH" % (len(b) // 2), b))
            s = (s >> 16) + (s & 0xFFFF)
            s += s >> 16
            return ~s & 0xFFFF
        icmp = struct.pack("!BBHHH", 8, 0, 0, 0x1234, 1) + b"e2e ping"
        icmp = icmp[:2] + struct.pack("!H", csum(icmp)) + icmp[4:]
        iph = struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(icmp), 1, 0, 64, 1, 0, src, dst)
        iph = iph[:10] + struct.pack("!H", csum(iph)) + iph[12:]
        self.t.send(hdlc(self.IP, iph + icmp))
        end = time.time() + 10
        while time.time() < end:
            for proto, p in self.frames(2):
                if proto == self.IP and p[9] == 1 and p[20] == 0 and b"e2e ping" in p:
                    return True
        return False


# ------------------------------------------------------------- scenarios ---

def scenario_pipe():
    """Two programs joined by two modems over a peer line, set up entirely
    on the command line: machine A's calling modem takes what is piped into
    its port, machine B's answering modem hands it to netcat. The dashboard
    on A shows the call while it runs."""
    sink = Sink()
    peer, inp, dash = free_port(), free_port(), free_port()
    b = Server("--peer", "%d=tcp:127.0.0.1:%d" % (peer, sink.port), ready=[peer])
    a = Server("--listen", "%d=peer:127.0.0.1:%d,raw" % (inp, peer), "--dashboard", str(dash), ready=[inp, dash])
    try:
        payload = bytes(random.getrandbits(8) for _ in range(6000))
        c = socket.create_connection(("127.0.0.1", inp), 5)
        c.sendall(payload)                      # at once: held until the modems connect
        seen = None
        end = time.time() + 40
        while time.time() < end and len(sink.data) < len(payload):
            st = dashboard(dash)
            if st["calls"] and st["calls"][0]["state"] == "up":
                seen = st["calls"][0]
            time.sleep(0.5)
        c.shutdown(socket.SHUT_WR)
        sink.done.wait(10)
        c.close()
        check(bytes(sink.data) == payload, "B received %d of %d bytes intact" % (len(sink.data), len(payload)))
        check(seen is not None, "the dashboard showed the call")
        check(seen["caller_mod"] == "V90" and seen["caller_bps"] > 0, "the call ran at V.90: %r" % seen)
    finally:
        a.stop()
        b.stop()


def scenario_terminal():
    """A terminal program on a modem port's TCP serial line, as DOSBox's null
    modem connects: AT commands, dialling a telnet BBS through the gateway
    modem, data both ways, +++ and ATH, a busy number, and a recording."""
    bbs = Bbs()
    dte = free_port()
    rec = os.path.join(WORK, "rec")
    os.makedirs(rec, exist_ok=True)
    s = Server("--port", "dos=tcp:127.0.0.1:%d" % dte, "-n", "1=telnet:127.0.0.1:%d" % bbs.port,
               "-n", "2=telnet:127.0.0.1:%d" % free_port(), "--record", rec, ready=[dte])
    try:
        t = Term(dte)
        t.at("ATZ")
        t.at("ATI3", "OK")
        t.at("AT+MS=V32B")
        t.send("ATDT1\r")
        t.expect("CONNECT", 40)
        t.expect("WELCOME 1", 10)
        t.send("hello there\r")
        t.expect("BBS:hello there", 10)
        t.hangup()
        t.at("ATDT2", "BUSY", 15)
        t.close()
        time.sleep(0.5)
        wavs = [f for f in os.listdir(rec) if f.endswith(".wav")]
        check(wavs and os.path.getsize(os.path.join(rec, wavs[0])) > 8000, "the call was recorded: %r" % wavs)
    finally:
        s.stop()
        bbs.close()


def scenario_sip_direct():
    """A terminal on machine A dials over SIP, with no provider, straight to
    machine B, whose SIP line rings a BBS through its gateway modem.  Both
    modems emulated, the audio in RTP between two real processes."""
    bbs = Bbs()
    dte, sa, sb = free_port(), free_port(socket.SOCK_DGRAM), free_port(socket.SOCK_DGRAM)
    b = Server("--sip", "%d=telnet:127.0.0.1:%d" % (sb, bbs.port))
    a = Server("--sip", str(sa), "--port", "t=tcp:127.0.0.1:%d" % dte,
               "-n", "*=sip:%%s@127.0.0.1:%d" % sb, ready=[dte])
    try:
        time.sleep(0.5)
        t = Term(dte)
        t.at("AT+MS=V32B")
        t.send("ATDT1\r")
        t.expect("CONNECT", 40)
        t.expect("WELCOME", 10)
        t.send("over sip\r")
        t.expect("BBS:over sip", 10)
        t.hangup()
        t.close()
    finally:
        a.stop()
        b.stop()
        bbs.close()


def scenario_menu():
    """The telnet gateway's menu, as a real modem behind an ATA reaches it.
    Machine A's phonebook plays the ATA's dial plan, sending whatever is
    dialled to sip:modem@B with none of the digits.  Machine B (SIP on,
    nothing else set) answers with its banner and CONNECT> prompt, the caller
    types a host:port, talks to the BBS, is back at the prompt when the BBS
    hangs up, and QUIT hangs up."""
    bbs = Bbs()
    dte, sa, sb = free_port(), free_port(socket.SOCK_DGRAM), free_port(socket.SOCK_DGRAM)
    b = Server("--sip", str(sb))
    a = Server("--sip", str(sa), "--port", "t=tcp:127.0.0.1:%d" % dte,
               "-n", "*=sip:modem@127.0.0.1:%d" % sb, ready=[dte])
    try:
        time.sleep(0.5)
        t = Term(dte)
        t.at("AT+MS=V32B")
        t.send("ATDT 555-1234\r")
        t.expect("CONNECT", 40)
        t.expect("Telnet Gateway", 15)
        t.expect("CONNECT> ", 10)
        t.send("help\r")
        t.expect("host:port", 10)
        t.expect("CONNECT> ", 10)
        t.send("127.0.0.1:%d\r" % bbs.port)
        t.expect("Connected.", 15)
        t.expect("WELCOME 1", 10)
        t.send("through the menu\r")
        t.expect("BBS:through the menu", 10)
        time.sleep(1.5)
        t.send(b"\x1d")
        t.expect("Back at the gateway.", 10)
        t.expect("CONNECT> ", 10)
        t.send("127.0.0.1:%d\r" % bbs.port)
        t.expect("WELCOME 2", 15)
        t.send("quit\r")
        t.expect("BBS:quit", 10)
        time.sleep(1.5)
        t.send(b"\x1d")
        t.expect("CONNECT> ", 10)
        t.send("quit\r")
        t.expect("Goodbye.", 10)
        t.expect("NO CARRIER", 15)
        t.close()
    finally:
        a.stop()
        b.stop()
        bbs.close()


SIP_PROVIDER_A = """\
[sip]
listen = {sa}

[sip account prov]
server = 127.0.0.1:{prov}
user = 5550100
password = alice-secret
register = yes

[port t1]
dte = tcp:127.0.0.1:{d1}
[port t2]
dte = tcp:127.0.0.1:{d2}

[phonebook]
* = sip:%s@prov
"""

SIP_PROVIDER_B = """\
; a two-line BBS on a phone number: callers to 5550199 hunt over two nodes
[sip]
listen = {sb}

[sip account prov]
server = 127.0.0.1:{prov}
user = 5550199
password = bbs-secret
register = yes
target = hunt:nodes

[hunt nodes]
ports = node1 node2

[port node1]
dte = tcp:127.0.0.1:{n1}
init = S0=1
[port node2]
dte = tcp:127.0.0.1:{n2}
init = S0=1
"""


def scenario_sip_provider():
    """Two callers on machine A dial a multi-line BBS's phone number through
    a SIP provider: both accounts register with digest authentication, each
    call authenticates, the provider relays it to where the BBS registered,
    and each caller reaches its own BBS node."""
    prov = SipProvider({"5550100": "alice-secret", "5550199": "bbs-secret"})
    d1, d2, n1, n2 = free_port(), free_port(), free_port(), free_port()
    sa, sb = free_port(socket.SOCK_DGRAM), free_port(socket.SOCK_DGRAM)
    b = Server(ini=SIP_PROVIDER_B.format(sb=sb, prov=prov.port, n1=n1, n2=n2), ready=[n1, n2])
    a = Server(ini=SIP_PROVIDER_A.format(sa=sa, prov=prov.port, d1=d1, d2=d2), ready=[d1, d2])
    try:
        end = time.time() + 10
        while time.time() < end and len(prov.where) < 2:
            time.sleep(0.1)
        check(len(prov.where) == 2, "both accounts registered: %r" % prov.where)
        node1, node2 = Term(n1), Term(n2)
        c1, c2 = Term(d1), Term(d2)
        for c in (c1, c2):
            c.at("AT+MS=V32B")
        c1.send("ATDT 555-0199\r")
        node1.expect("CONNECT", 40)
        c1.expect("CONNECT", 10)
        c2.send("ATDT 555-0199\r")
        node2.expect("CONNECT", 40)
        c2.expect("CONNECT", 10)
        node1.send("node one here\r\n")
        node2.send("node two here\r\n")
        c1.expect("node one here", 10)
        c2.expect("node two here", 10)
        c1.send("from caller one")
        node1.expect("from caller one", 10)
        check(prov.invites >= 2, "the provider relayed both calls")
        c1.hangup()
        node1.expect("NO CARRIER", 15)
        c2.hangup()
        node2.expect("NO CARRIER", 15)
        for t in (node1, node2, c1, c2):
            t.close()
    finally:
        a.stop()
        b.stop()
        prov.close()


def scenario_bbs_network():
    """A BBS whose nodes are modem ports answers callers from the network:
    each caller to the listener gets a calling modem of its own, and the
    hunt group gives each one a free node."""
    n1, n2, lst = free_port(), free_port(), free_port()
    s = Server("--port", "node1=tcp:127.0.0.1:%d" % n1, "--port.node1.init=S0=1+MS=V32B",
               "--port", "node2=tcp:127.0.0.1:%d" % n2, "--port.node2.init=S0=1+MS=V32B",
               "--hunt.nodes.ports=node1 node2", "--listen", "%d=hunt:nodes" % lst, ready=[n1, n2, lst])
    try:
        node1, node2 = Term(n1), Term(n2)
        c1 = socket.create_connection(("127.0.0.1", lst), 5)
        c2 = socket.create_connection(("127.0.0.1", lst), 5)
        node1.expect("CONNECT", 40)
        node2.expect("CONNECT", 40)
        node1.send("welcome to node 1\r\n")
        node2.send("welcome to node 2\r\n")
        got = {}
        for c in (c1, c2):
            c.settimeout(15)
            buf = b""
            while b"welcome to node" not in buf:
                buf += c.recv(4096)
            got[c] = buf
        check(len({bytes(re.search(rb"node \d", v).group()) for v in got.values()}) == 2,
              "each caller reached its own node")
        c1.close()
        c2.close()
        node1.expect("NO CARRIER", 30)
        node2.expect("NO CARRIER", 30)
    finally:
        s.stop()


def scenario_ppp():
    """Dial-up networking: a computer's modem dials the PPP service, the link
    comes up with an address given out, and a ping reaches the gateway."""
    dte = free_port()
    s = Server("--port", "pc=tcp:127.0.0.1:%d" % dte, "-n", "1=ppp", ready=[dte])
    try:
        t = Term(dte)
        t.at("AT+MS=V32B")
        t.send("ATDT1\r")
        t.expect("CONNECT", 40)
        ppp = PppClient(t)
        up, ip, gw = ppp.run()
        check(up, "LCP came up")
        check(ip and ip != b"\0\0\0\0", "IPCP gave an address")
        check(gw, "the server told its own address")
        log("address", socket.inet_ntoa(ip), "gateway", socket.inet_ntoa(gw))
        check(ppp.ping(ip, gw), "a ping to the gateway came back")
        t.close()
    finally:
        s.stop()


def scenario_ppp_sip():
    """Dial-up networking answered on a SIP line: a computer's modem on
    machine A reaches machine B as a real modem behind an ATA would (to
    sip:modem@B, no digits), and B's line, set to ppp, answers with PPP."""
    dte, sa, sb = free_port(), free_port(socket.SOCK_DGRAM), free_port(socket.SOCK_DGRAM)
    b = Server("--sip", "%d=ppp" % sb)
    a = Server("--sip", str(sa), "--port", "pc=tcp:127.0.0.1:%d" % dte,
               "-n", "*=sip:modem@127.0.0.1:%d" % sb, ready=[dte])
    try:
        time.sleep(0.5)
        t = Term(dte)
        t.at("AT+MS=V32B")
        t.send("ATDT 555-0100\r")
        t.expect("CONNECT", 40)
        ppp = PppClient(t)
        up, ip, gw = ppp.run()
        check(up, "LCP came up")
        check(ip and ip != b"\0\0\0\0", "IPCP gave an address")
        check(ppp.ping(ip, gw), "a ping to the gateway came back")
        t.close()
    finally:
        a.stop()
        b.stop()


DOSBOX_CONF = """\
[sdl]
output=surface
[dosbox]
quit warning=false
[serial]
serial1=nullmodem server:127.0.0.1 port:{dte} transparent:1
[autoexec]
MOUNT C "{work}"
C:
MODE COM1:9600,N,8,1
ECHO AT+MS=V32B>COM1
ECHO ATDT1>COM1
FOR %%i IN ({first}) DO COPY COM1 C:\\A%%i.TXT
ECHO hello from dos>COM1
FOR %%i IN (1 2 3 4 5) DO COPY COM1 C:\\B%%i.TXT
EXIT
"""


def scenario_dosbox():
    """DOSBox-X itself, when it is installed: DOS's COM1 is a null modem to
    the port's TCP serial line; a batch file dials a BBS with ECHO ATDT1>COM1,
    reads what comes back with COPY COM1, and sends a line once connected."""
    exe = shutil.which("dosbox-x")
    if not exe:
        raise Skip("DOSBox-X is not installed")
    bbs = Bbs()
    dte = free_port()
    s = Server("--port", "dos=tcp:127.0.0.1:%d" % dte, "-n", "1=telnet:127.0.0.1:%d" % bbs.port)
    conf = os.path.join(WORK, "dosbox.conf")
    with open(conf, "w") as f:
        f.write(DOSBOX_CONF.format(dte=dte, work=WORK, first=" ".join(str(i) for i in range(1, 31))))
    env = dict(os.environ, SDL_VIDEODRIVER="dummy", SDL_AUDIODRIVER="dummy")
    try:
        subprocess.run([exe, "-conf", conf, "-silent"], env=env, cwd=WORK, timeout=150,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        def read(prefix, n):
            out = b""
            for i in range(1, n + 1):
                p = os.path.join(WORK, "%s%d.TXT" % (prefix, i))
                if os.path.exists(p):
                    with open(p, "rb") as f:
                        out += f.read()
            return out
        first, second = read("A", 30), read("B", 5)
        log("DOS saw", first + second)
        check(b"OK" in first and b"CONNECT" in first, "DOS saw the modem connect: %r" % first)
        check(b"WELCOME" in first, "DOS saw the BBS: %r" % first)
        check(b"BBS:hello from dos" in second, "the BBS got DOS's line and answered: %r" % second)
    finally:
        s.stop()
        bbs.close()


def scenario_config_clash():
    """A file and the command line together: they add up, and a setting given
    two ways is refused before anything starts."""
    ini = os.path.join(WORK, "clash.ini")
    with open(ini, "w") as f:
        f.write("[peer]\nlisten = 6400\n")
    r = subprocess.run([BIN, "--check", "-c", ini, "-n", "1=echo"], capture_output=True, text=True)
    check(r.returncode == 0 and "configuration OK" in r.stdout, "file and command line add up: %s" % r.stderr)
    r = subprocess.run([BIN, "--check", "-c", ini, "--peer", "6401"], capture_output=True, text=True)
    check(r.returncode != 0 and "6400" in r.stderr and "6401" in r.stderr, "a clash is an error: %s" % r.stderr)


SCENARIOS = {name[9:]: fn for name, fn in sorted(globals().items()) if name.startswith("scenario_")}


def run(name):
    global WORK
    WORK = tempfile.mkdtemp(prefix="sm2e2e-")
    t0 = time.time()
    servers_before = Server.count
    try:
        SCENARIOS[name]()
    except Skip as e:
        print("skip %s: %s" % (name, e))
        return None
    except Fail as e:
        print("FAIL %s: %s" % (name, e))
        for i in range(servers_before + 1, Server.count + 1):
            p = os.path.join(WORK, "server%d.log" % i)
            if os.path.exists(p):
                with open(p, errors="replace") as f:
                    print("---- server%d log (last 60 lines) ----" % i)
                    print("".join(f.readlines()[-60:]))
        return False
    finally:
        if not VERBOSE:
            shutil.rmtree(WORK, ignore_errors=True)
    print("ok   %s (%.1f s)" % (name, time.time() - t0))
    return True


def main():
    global BIN
    if len(sys.argv) != 3:
        print("usage: e2e.py SYNTHMODEM2 SCENARIO|all|list")
        print("scenarios: " + ", ".join(SCENARIOS))
        return 2
    BIN = os.path.abspath(sys.argv[1])
    if sys.argv[2] == "list":
        for n, f in SCENARIOS.items():
            print("%-14s %s" % (n, " ".join(f.__doc__.split())))
        return 0
    names = list(SCENARIOS) if sys.argv[2] == "all" else [sys.argv[2]]
    for n in names:
        if n not in SCENARIOS:
            print("no scenario %s" % n)
            return 2
    results = [run(n) for n in names]
    if False in results:
        return 1
    return 77 if results == [None] else 0     # 77: ctest's "skipped"


if __name__ == "__main__":
    sys.exit(main())
