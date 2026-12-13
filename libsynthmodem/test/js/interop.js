'use strict';
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The C port against the JavaScript original: SynthLink's ModemDSP on one end,
// build/smpeer on the other, in lockstep 20 ms steps over two FIFOs. The
// JavaScript's timers run on a virtual clock advanced 20 ms a step, so the
// whole call is deterministic and runs as fast as the CPUs allow.
//
//   node test/js/interop.js PROTO[,PROTO..] c-originate|c-answer [secs] [opts]
//   opts: nov8 noec v44 v42bis nocomp kb=N (bulk both ways after the echo)
//         log (C log on stderr) jslog noise=dBm0 loss=dB retrain=S reneg=BPS@S v34rate=BPS
//         twowire
//
// SYNTHLINK=<path to the SynthLink checkout> (default ../synthlink beside this repo).

const fs = require('fs');
const path = require('path');
const os = require('os');
const { spawn, execFileSync } = require('child_process');

const ROOT = path.resolve(__dirname, '..', '..');
const SYN = process.env.SYNTHLINK || path.resolve(ROOT, '..', 'synthlink');

// ---- virtual time, installed before the modem is loaded ----------------------
let NOW = 1e12;
const timers = new Map(); let tid = 1;
const realDateNow = Date.now;
Date.now = () => NOW;
global.setTimeout = (fn, ms, ...a) => { const id = tid++; timers.set(id, { at: NOW + Math.max(1, +ms || 0), fn, a, every: 0 }); return { id, unref() {}, ref() {} }; };
global.setInterval = (fn, ms, ...a) => { const id = tid++; const e = Math.max(1, +ms || 0); timers.set(id, { at: NOW + e, fn, a, every: e }); return { id, unref() {}, ref() {} }; };
global.clearTimeout = global.clearInterval = (h) => { if (h) timers.delete(h.id); };
function runTimers() {
  for (;;) {
    let best = null, bid = 0;
    for (const [id, t] of timers) if (t.at <= NOW && (!best || t.at < best.at)) { best = t; bid = id; }
    if (!best) return;
    if (best.every) best.at += best.every; else timers.delete(bid);
    best.fn(...best.a);
  }
}

const args = process.argv.slice(2);
const protos = (args[0] || 'V21').split(',');
const cRole = (args[1] || 'c-answer').replace('c-', '');
const jsRole = cRole === 'answer' ? 'originate' : 'answer';
let secs = 0;
const opt = {};
for (const a of args.slice(2)) {
  if (/^[0-9.]+$/.test(a)) secs = +a;
  else { const [k, v] = a.split('='); opt[k] = v === undefined ? true : v; }
}
const BUDGET = { Bell103: 25, V21: 25, V23: 15, V22: 15, V22bis: 15, V32: 24, V32bis: 24, V34: 22, V90: 20, V29: 15 };
if (!secs) secs = (BUDGET[protos[0]] || 15) + (opt.kb ? 60 : 0);

const config = require(path.join(SYN, 'vendor/synthlink-config'));
config.logging.level = opt.jslog ? 'info' : 'error';
config.modem.native.protocolPreference = protos.slice();
config.modem.native.v8ModulationModes = protos.slice();
if (opt.nov8) config.modem.native.enableV8 = false;
if (opt.noec) config.modem.native.errorControl.enabled = false;
if (opt.v44) config.modem.native.errorControl.compression = 'v44';
if (opt.v42bis) config.modem.native.errorControl.compression = 'v42bis';
if (opt.nocomp) config.modem.native.errorControl.compression = 'none';
if (opt.twowire) config.modem.native.twoWire.enabled = true;
if (opt.v34rate) config.modem.native.v34Rate = +opt.v34rate;
const { ModemDSP } = require(path.join(SYN, 'vendor/src/dsp/ModemDSP'));

// ---- the peer: the C modem over FIFOs, or (jsjs) a second JS modem as baseline --
let writeAll, readExact, readLine, closePeer;
if (!opt.jsjs) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'smpeer-'));
  const fin = path.join(dir, 'in'), fout = path.join(dir, 'out');
  execFileSync('mkfifo', [fin, fout]);
  const peerArgs = [cRole, protos.join(',')];
  for (const k of ['nov8', 'noec', 'v44', 'v42bis', 'nocomp', 'log', 'debug', 'twowire']) if (opt[k]) peerArgs.push(k);
  if (opt.v34rate) peerArgs.push(`v34rate=${opt.v34rate}`);
  const sh = spawn('/bin/sh', ['-c', `exec "${path.join(ROOT, 'build', 'smpeer')}" ${peerArgs.join(' ')} <"${fin}" >"${fout}"`],
    { stdio: ['ignore', 'ignore', 'inherit'] });
  const wfd = fs.openSync(fin, 'w');
  const rfd = fs.openSync(fout, 'r');

  let rbuf = Buffer.alloc(0);
  readExact = function(n) {
    while (rbuf.length < n) {
      const b = Buffer.alloc(65536);
      const k = fs.readSync(rfd, b, 0, b.length, null);
      if (k <= 0) throw new Error('peer closed');
      rbuf = Buffer.concat([rbuf, b.subarray(0, k)]);
    }
    const out = rbuf.subarray(0, n); rbuf = rbuf.subarray(n);
    return out;
  }
  readLine = function() {
    for (;;) {
      const i = rbuf.indexOf(10);
      if (i >= 0) { const l = rbuf.subarray(0, i).toString('latin1'); rbuf = rbuf.subarray(i + 1); return l; }
      const b = Buffer.alloc(65536);
      const k = fs.readSync(rfd, b, 0, b.length, null);
      if (k <= 0) throw new Error('peer closed');
      rbuf = Buffer.concat([rbuf, b.subarray(0, k)]);
    }
  }
  writeAll = function (buf) { let o = 0; while (o < buf.length) o += fs.writeSync(wfd, buf, o, buf.length - o); }


  closePeer = () => { try { fs.closeSync(wfd); fs.closeSync(rfd); } catch (_) {} try { fs.rmSync(dir, { recursive: true }); } catch (_) {} };
} else {
  // the same record protocol, served in-process by a second ModemDSP
  const peer = new ModemDSP(cRole);
  let pout = null, evs = [], inq = Buffer.alloc(0), outq = [];
  peer.on('audioOut', (f) => { pout = f; });
  peer.on('connected', (i) => evs.push(`EV connected ${i.protocol} ${i.bps} ${i.errorControl} ${i.compression || '-'}`));
  peer.on('data', (d) => evs.push(`EV data ${Buffer.from(d).toString('hex')}`));
  peer._handshake.on('handshake-failed', (e) => evs.push(`EV failed ${e && e.reason}`));
  peer.on('carrierLost', (e) => evs.push(`EV lost ${e.why}`));
  peer.start({ txClock: 'external' });
  const pump = () => {
    for (;;) {
      if (!inq.length) return;
      const t = inq[0];
      if (t === 0x41) {
        if (inq.length < 641) return;
        const f = new Float32Array(inq.buffer.slice(inq.byteOffset + 1, inq.byteOffset + 641));
        inq = inq.subarray(641);
        pout = null;   /* evs keeps what timers raised since the last step (FSK connects on one) */
        peer.clockTx(160);
        const o = pout || new Float32Array(160);
        peer.receiveAudio(f);
        evs.push(`EV pending ${peer.txPending}`);
        outq.push(Buffer.from(o.buffer.slice(0)), Buffer.from(evs.join('\n') + '\nEND\n', 'latin1'));
        evs = [];
      } else if (t === 0x57) {
        if (inq.length < 3) return;
        const n = inq.readUInt16LE(1);
        if (inq.length < 3 + n) return;
        peer.write(Buffer.from(inq.subarray(3, 3 + n))); inq = inq.subarray(3 + n);
      } else if (t === 0x52) { if (peer._handshake._protocol && peer._handshake._protocol.retrain) peer._handshake._protocol.retrain(); inq = inq.subarray(1); }
      else if (t === 0x4e) {
        if (inq.length < 5) break;
        const bps = inq.readUInt32LE(1);
        if (peer._handshake._protocol && peer._handshake._protocol.renegotiate) peer._handshake._protocol.renegotiate(bps);
        inq = inq.subarray(5);
      }
      else inq = inq.subarray(1);
    }
  };
  writeAll = (buf) => { inq = Buffer.concat([inq, buf]); pump(); };
  let ob = Buffer.alloc(0);
  const fill = () => { if (outq.length) { ob = Buffer.concat([ob, ...outq]); outq = []; } };
  readExact = (n) => { fill(); const o = ob.subarray(0, n); ob = ob.subarray(n); return o; };
  readLine = () => { fill(); const i = ob.indexOf(10); const l = ob.subarray(0, i).toString('latin1'); ob = ob.subarray(i + 1); return l; };
  closePeer = () => {};
}

// ---- the two ends ----------------------------------------------------------------
const C = { up: false, rx: [], how: '', pending: 0, failed: null, lost: null, line: '' };
const J = { up: false, rx: [], how: '', failed: null, lost: null, line: '' };
const js = new ModemDSP(jsRole);
let jsOut = null;
js.on('audioOut', (f) => { jsOut = f; });
js.on('connected', (i) => { J.up = true; J.how = `${i.protocol} ${i.bps} ${i.errorControl}${i.compression ? '/' + i.compression : ''}`; if (jsRole === 'answer') js.write(Buffer.from(BANNER, 'latin1')); });
js.on('data', (d) => { for (const b of d) J.rx.push(b); if (jsRole === 'answer') bbs(J, d, (s) => js.write(Buffer.from(s, 'latin1'))); });
js._handshake.on('handshake-failed', (e) => { J.failed = e && e.reason; });
js.on('carrierLost', (e) => { J.lost = e.why; });

const BANNER = '\x1b[2J\x1b[H  +======================================+\r\n  |  SYNTHLINK TEST BBS                  |\r\n' +
  '  +======================================+\r\nType anything; I echo it.\r\nBBS> ';
function bbs(E, d, send) {
  if (E.bulk) return;
  for (const b of d) {
    if (b === 13 || b === 10) { send('\r\nyou said: ' + E.line + '\r\nBBS> '); E.line = ''; }
    else if (b >= 32) E.line += String.fromCharCode(b);
  }
}
function cWrite(buf) {
  for (let o = 0; o < buf.length; o += 60000) {
    const part = buf.subarray(o, Math.min(buf.length, o + 60000));
    const h = Buffer.alloc(3); h[0] = 0x57; h.writeUInt16LE(part.length, 1);
    writeAll(Buffer.concat([h, part]));
  }
}

// noise and loss on both directions
let seed = 99;
const rnd = () => { seed = (seed * 1103515245 + 12345) >>> 0; return (seed >>> 8) / 16777216; };
const gauss = () => Math.sqrt(-2 * Math.log(rnd() + 1e-12)) * Math.cos(2 * Math.PI * rnd());
const noiseAmp = opt.noise !== undefined ? Math.SQRT1_2 * Math.pow(10, (+opt.noise - 3.17) / 20) : 0;
const gain = opt.loss !== undefined ? Math.pow(10, -opt.loss / 20) : 1;
function line(f) {
  if (!noiseAmp && gain === 1) return f;
  const o = new Float32Array(f.length);
  for (let i = 0; i < f.length; i++) o[i] = f[i] * gain + noiseAmp * gauss();
  return o;
}

const strip = (a) => Buffer.from(a).toString('latin1');
const t0 = realDateNow();
const steps = Math.round(secs * 50);
let typedAt = -1, upAt = -1, ok = false, step = 0;
const KB = opt.kb ? +opt.kb : 0;
let bulk = null;
const reneg = opt.reneg ? { bps: +opt.reneg.split('@')[0], at: +opt.reneg.split('@')[1] } : null;
const retrainAt = opt['retrain@'] ? +opt['retrain@'] : (typeof opt.retrain === 'string' ? +opt.retrain : 0);
js.start({ txClock: 'external' });
try {
  for (step = 0; step < steps; step++) {
    jsOut = null;
    js.clockTx(160);
    const a = jsOut || new Float32Array(160);
    const hdr = Buffer.from([0x41]);
    writeAll(Buffer.concat([hdr, Buffer.from(line(a).buffer.slice(0))]));
    const cb = readExact(640);
    const cOut = new Float32Array(cb.buffer.slice(cb.byteOffset, cb.byteOffset + 640));
    for (;;) {
      const l = readLine();
      if (l === 'END') break;
      const p = l.split(' ');
      if (p[1] === 'connected') { C.up = true; C.how = `${p[2]} ${p[3]} ${p[4]}${p[5] !== '-' ? '/' + p[5] : ''}`; if (cRole === 'answer') cWrite(Buffer.from(BANNER, 'latin1')); }
      else if (p[1] === 'data') { const d = Buffer.from(p[2], 'hex'); for (const b of d) C.rx.push(b); if (cRole === 'answer') bbs(C, d, (s) => cWrite(Buffer.from(s, 'latin1'))); }
      else if (p[1] === 'failed') C.failed = p[2];
      else if (p[1] === 'lost') C.lost = p.slice(2).join(' ');
      else if (p[1] === 'pending') C.pending = +p[2];
      else if (p[1] === 'phase' && opt.phases) console.log(`  ${(step / 50).toFixed(2)}s C phase ${p.slice(2).join(' ')}`);
    }
    js.receiveAudio(line(cOut));
    NOW += 20; runTimers();

    if (C.up && J.up && typedAt < 0) { typedAt = step + 60; upAt = step; }
    if (step === typedAt) { if (cRole === 'originate') cWrite(Buffer.from('hi\r')); else js.write(Buffer.from('hi\r')); }
    const O = cRole === 'originate' ? C : J;
    const echoed = /SYNTHLINK TEST BBS/.test(strip(O.rx)) && /you said: hi/.test(strip(O.rx));
    if (retrainAt && step === Math.round(retrainAt * 50)) writeAll(Buffer.from('R'));
    if (reneg && step === Math.round(reneg.at * 50)) { const b = Buffer.alloc(5); b[0] = 0x4e; b.writeUInt32LE(reneg.bps, 1); writeAll(b); }
    if (echoed && !KB) { ok = true; break; }
    if (echoed && KB && !bulk) {
      // bulk: KB of pseudo-random bytes each way, checked exactly
      const mk = (s) => { const b = Buffer.alloc(KB * 1024); let x = s; for (let i = 0; i < b.length; i++) { x = (x ^ (x << 13)) >>> 0; x = (x ^ (x >>> 17)) >>> 0; x = (x ^ (x << 5)) >>> 0; b[i] = x & 0xff; } return b; };
      bulk = { toC: mk(1), toJ: mk(2), sentC: 0, sentJ: 0, c0: C.rx.length, j0: J.rx.length };
      C.bulk = J.bulk = true;
    }
    if (bulk) {
      if (bulk.sentC < bulk.toC.length && js.txPending < 256) { const n = Math.min(256, bulk.toC.length - bulk.sentC); js.write(bulk.toC.subarray(bulk.sentC, bulk.sentC + n)); bulk.sentC += n; }
      if (bulk.sentJ < bulk.toJ.length && C.pending < 256) { const n = Math.min(256, bulk.toJ.length - bulk.sentJ); cWrite(bulk.toJ.subarray(bulk.sentJ, bulk.sentJ + n)); bulk.sentJ += n; C.pending += n; }
      const gotC = C.rx.length - bulk.c0, gotJ = J.rx.length - bulk.j0;
      if (gotC >= bulk.toC.length && gotJ >= bulk.toJ.length) {
        const okC = Buffer.from(C.rx.slice(bulk.c0, bulk.c0 + bulk.toC.length)).equals(bulk.toC);
        const okJ = Buffer.from(J.rx.slice(bulk.j0, bulk.j0 + bulk.toJ.length)).equals(bulk.toJ);
        bulk.result = `bulk ${KB}kB toC=${okC ? 'exact' : 'DAMAGED'} toJS=${okJ ? 'exact' : 'DAMAGED'} in ${((step - upAt) / 50).toFixed(1)}s`;
        ok = okC && okJ;
        break;
      }
    }
    if (C.failed || J.failed) break;
  }
} catch (e) { console.log('error: ' + e.message); }
const O = cRole === 'originate' ? C : J;
console.log(`RESULT(${protos.join(',')}${opt.jsjs ? ' JSJS' : ''} C=${cRole}${opt.nov8 ? ' nov8' : ''}${opt.noec ? ' noec' : ''}): ${ok ? 'PASS' : 'FAIL'}` +
  `  up[C=${C.up} JS=${J.up}] banner=${/SYNTHLINK TEST BBS/.test(strip(O.rx))} echo=${/you said: hi/.test(strip(O.rx))}` +
  ` ${(step / 50).toFixed(2)}s(sim) up@${(upAt / 50).toFixed(2)}s  C:${C.how || '-'} JS:${J.how || '-'}` +
  `${C.failed ? ' Cfail=' + C.failed : ''}${J.failed ? ' JSfail=' + J.failed : ''}${C.lost ? ' Clost=' + C.lost : ''}${J.lost ? ' JSlost=' + J.lost : ''}` +
  `${bulk && bulk.result ? '  ' + bulk.result : (bulk ? `  bulk incomplete C=${C.rx.length - bulk.c0} JS=${J.rx.length - bulk.j0}` : '')}` +
  `  [${((realDateNow() - t0) / 1000).toFixed(1)}s wall]`);
try { writeAll(Buffer.from('Q')); } catch (_) {}
closePeer();
process.exit(ok ? 0 : 1);
