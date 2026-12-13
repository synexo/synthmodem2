'use strict';
// SPDX-License-Identifier: GPL-3.0-or-later
// C sm_ec (build/ecpeer) against SynthLink's JavaScript ErrorControl over a bare
// bit link, 20 ms lockstep at 9600 bit/s, bulk data both ways compared exactly.
//   node test/js/ecinterop.js c-originate|c-answer [v44|v42bis|nocomp] [jsnocomp] [kb=N] [errors=PPM] [cdeclared] [jsdeclared]
const path = require('path');
const fs = require('fs');
const { spawnSync, spawn } = require('child_process');
const os = require('os');
const SYNTH = process.env.SYNTHLINK || path.join(__dirname, '../../../synthlink');
const { ErrorControl } = require(path.join(SYNTH, 'vendor/src/ec/ErrorControl'));

const args = process.argv.slice(2);
const cRole = args[0] === 'c-answer' ? 'answer' : 'originate';
const jsRole = cRole === 'answer' ? 'originate' : 'answer';
const opt = (k) => args.includes(k);
const kv = (k, d) => { const a = args.find((x) => x.startsWith(k + '=')); return a ? Number(a.split('=')[1]) : d; };
const comp = opt('v44') ? 'v44' : opt('v42bis') ? 'v42bis' : opt('nocomp') ? 'none' : 'both';
const jsComp = opt('jsnocomp') ? 'none' : comp;
const KB = kv('kb', 8), PPM = kv('errors', 0);

let seed = 7; const rnd = () => { seed = (seed * 1103515245 + 12345) >>> 0; return (seed >>> 16) & 0x7fff; };
function payload(n, text) {
  const words = ['the ', 'modem ', 'line ', 'carrier ', 'data ', 'train ', 'V.42 ', '\r\n'];
  const out = [];
  while (out.length < n) { if (text) for (const ch of words[rnd() % 8]) { if (out.length < n) out.push(ch.charCodeAt(0)); } else out.push(rnd() & 0xff); }
  return Buffer.from(out);
}

const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'ecint-'));
const fin = path.join(dir, 'in'), fout = path.join(dir, 'out');
spawnSync('mkfifo', [fin, fout]);
const cargs = [cRole, comp === 'none' ? 'nocomp' : comp === 'both' ? '' : comp];
if (opt('cdeclared')) cargs.push('declared');
const child = spawn('/bin/sh', ['-c', `${path.join(__dirname, '../../build/ecpeer')} ${cargs.join(' ')} < ${fin} > ${fout}`], { stdio: ['ignore', 'inherit', 'inherit'] });
const wfd = fs.openSync(fin, 'w'), rfd = fs.openSync(fout, 'r');

let link = null;
const proto = { setBitLink(l) { link = l; }, carrying: true };
const ec = new ErrorControl({ role: jsRole, protocol: proto, bps: 9600, compression: jsComp, declaredLapm: opt('jsdeclared') });
let jsRx = [], jsHow = null;
ec.on('data', (b) => { for (const x of b) jsRx.push(x); });
ec.on('settled', (s) => { jsHow = `${s.errorControl} ${s.compression || '-'}`; });

let rbuf = Buffer.alloc(0);
function readUntilEnd(nbits) {
  for (;;) {
    const idx = rbuf.indexOf('END\n', nbits);
    if (rbuf.length >= nbits && idx >= 0) { const bits = rbuf.slice(0, nbits); const text = rbuf.slice(nbits, idx).toString(); rbuf = rbuf.slice(idx + 4); return [bits, text]; }
    const chunk = Buffer.alloc(65536); const n = fs.readSync(rfd, chunk, 0, chunk.length, null);
    if (!n) throw new Error('ecpeer closed');
    rbuf = Buffer.concat([rbuf, chunk.slice(0, n)]);
  }
}
const cData = []; let cHow = null;
const toC = payload(KB * 1024, true), toJs = Buffer.concat([payload(KB * 512, true), payload(KB * 512, false)]);
const N = 192;
let step;
for (step = 0; step < 50 * 300; step++) {
  const out = Buffer.alloc(N);
  for (let i = 0; i < N; i++) { let b = link.nextBit(); if (PPM && (rnd() % 10000) * 100 < PPM) b ^= 1; out[i] = b; }
  const hdr = Buffer.from([0x53, N & 0xff, N >> 8]);
  fs.writeSync(wfd, Buffer.concat([hdr, out]));
  const [bits, text] = readUntilEnd(N);
  for (let i = 0; i < N; i++) { let b = bits[i]; if (PPM && (rnd() % 10000) * 100 < PPM) b ^= 1; link.feedBit(b); }
  ec.tick(20);
  for (const line of text.split('\n')) {
    if (line.startsWith('EV data ')) for (const h of line.slice(8).match(/../g) || []) cData.push(parseInt(h, 16));
    else if (line.startsWith('EV settled ')) cHow = line.slice(11);
  }
  if (step === 10) {
    ec.write(toC);
    for (let o = 0; o < toJs.length; o += 4096) { const part = toJs.slice(o, o + 4096); fs.writeSync(wfd, Buffer.concat([Buffer.from([0x57, part.length & 0xff, part.length >> 8]), part])); }
  }
  if (cData.length >= toC.length && jsRx.length >= toJs.length) break;
}
fs.writeSync(wfd, Buffer.from('Q'));
const okC = cData.length === toC.length && Buffer.from(cData).equals(toC);
const okJ = jsRx.length === toJs.length && Buffer.from(jsRx).equals(toJs);
console.log(`ECINTEROP(c-${cRole} ${comp}${jsComp !== comp ? '/js ' + jsComp : ''}${PPM ? ' err ' + PPM + 'ppm' : ''}): ${okC && okJ ? 'PASS' : 'FAIL'} C[${cHow}] JS[${jsHow}] js->c ${cData.length}/${toC.length} c->js ${jsRx.length}/${toJs.length} ${(step / 50).toFixed(2)}s`);
fs.rmSync(dir, { recursive: true, force: true });
process.exit(okC && okJ ? 0 : 1);
