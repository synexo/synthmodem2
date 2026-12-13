/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * C port of SynthLink's BitFrame.js, V34Mapper.js, V34Phase2.js,
 * V34Phase3.js and V34Phase4.js: V.34's framing, shell mapping, trellis
 * coding, the Viterbi decoder, the INFO sequences, the line probe, and the
 * Phase 3 and 4 signals.  Arithmetic is in doubles where the JavaScript's
 * Numbers carry values past 2^31 (the shell mapper's ring counts).
 *
 * The 16-, 32- and 64-state trellis codes, the exact energies Theta divides by
 * and Table 11 as the encoder runs it (V34Mapper.js) are ported from BinModem
 * <https://github.com/CasualArclamp/BinModem>, crates/datapump/src/v34/
 * trellis.rs and data.rs, at commit 623f935e28fe6de3a8a4f41492feb46e1bb86c3a of
 * <https://github.com/synexo/BinModem>. Copyright the BinModem authors;
 * GPL-3.0-or-later. See NOTICE.
 */
#include "v34int.h"

/* ---- BitFrame.js ---------------------------------------------------------- */
void bf_put(u8 *bits, int lo, int hi, u32 v)
{
    int i, n = hi - lo + 1;
    for (i = 0; i < n; i++) bits[lo + i] = (u8)((v >> i) & 1);
}

u32 bf_get(const u8 *bits, int lo, int hi)
{
    u32 v = 0; int i;
    for (i = hi - lo; i >= 0; i--) v = v * 2 + (bits[lo + i] ? 1 : 0);
    return v;
}

static int skips(const int *skip, int n, int i)
{
    int k;
    for (k = 0; k < n; k++) if (skip[k] == i) return 1;
    return 0;
}

u32 bf_crc(const u8 *bits, const int *skip, int nskip, int from, int to, int at)
{
    u32 reg = 0xffff; int i;
    for (i = from; i < to; i++) {
        u32 fb;
        if (nskip && skips(skip, nskip, i)) continue;
        fb = (reg & 1) ^ (bits[at + i] & 1);
        reg >>= 1;
        if (fb) reg ^= 0x8408;
    }
    return reg;
}

void bf_new_seq(u8 *bits, int len, const int *starts, int nstarts)
{
    int i;
    memset(bits, 0, (size_t)len);
    for (i = 0; i < BF_SYNC_BITS; i++) bits[i] = 1;
    for (i = 0; i < nstarts; i++) bits[starts[i]] = 0;
}

/* ---- V34Mapper.js --------------------------------------------------------- */
static const int T7J[6] = { 7, 8, 7, 7, 7, 8 }, T7P[6] = { 12, 12, 14, 15, 16, 15 };
static const i32 T7S[6] = { 2400, 2743, 2800, 3000, 3200, 3429 };

static int t7(i32 s, int *J, int *P)
{
    int k;
    for (k = 0; k < 6; k++) if (T7S[k] == s) { *J = T7J[k]; *P = T7P[k]; return 1; }
    return 0;
}

double v34_slice_odd(double v) { return JSROUND((v - 1) / 2) * 2 + 1; }

v34_ip v34_rot_cw(v34_ip p, int rot)
{
    int r, i = p.i, q = p.q;
    for (r = 0; r < (rot & 3); r++) { int ni = q, nq = -i; i = ni; q = nq; }
    p.i = i; p.q = q;
    return p;
}

static int m4(int v) { return ((v % 4) + 4) % 4; }

int v34_rot_of(int i, int q)
{
    int a = m4(i), b = m4(q);
    if (a == 1) return b == 1 ? 0 : 1;
    return b == 3 ? 2 : 3;
}

void v34_inv_rot(int i, int q, v34_ip *rep, int *rot)
{
    v34_ip p;
    *rot = v34_rot_of(i, q);
    p.i = i; p.q = q;
    *rep = v34_rot_cw(p, (4 - *rot) & 3);
}

/* quarterPoints: the count lowest-energy points of 1 mod 4, energy then
 * greatest imaginary part first; a selection sort keeps the order stable. */
int v34_quarter_points(int count, v34_ip *out)
{
    int R = 4 * (int)ceil(sqrt((double)count) + 4) + 1, a, b, k, n = 0;
    long best;
    /* walk the energies upward, taking each shell's points by descending q */
    long e = 0;
    while (n < count) {
        long next = -1;
        for (b = R; b >= -R && n < count; b--) {
            if (m4(b) != 1) continue;
            for (a = -R; a <= R && n < count; a++) {
                long ea;
                if (m4(a) != 1) continue;
                ea = (long)a * a + (long)b * b;
                if (ea == e) { out[n].i = a; out[n].q = b; n++; }
            }
        }
        for (b = -R; b <= R; b++) {
            if (m4(b) != 1) continue;
            for (a = -R; a <= R; a++) {
                long ea;
                if (m4(a) != 1) continue;
                ea = (long)a * a + (long)b * b;
                if (ea > e && (next < 0 || ea < next)) next = ea;
            }
        }
        if (next < 0) return 0;
        e = next;
    }
    best = 0; (void)best; (void)k;
    return 1;
}

int v34_framing_for(i32 sRate, i32 bitRate, v34_framing *f)
{
    int J, P, N, b, r, i, count = 0, q = 0, K;
    i32 swp = 0;
    if (!t7(sRate, &J, &P)) return 0;
    N = (int)JSROUND(bitRate * 0.28 / J);
    b = (N + P - 1) / P; r = N - (b - 1) * P;
    for (i = 0; i < P; i++) { count += r; swp <<= 1; if (count >= P) { count -= P; swp |= 1; } }
    f->sRate = sRate; f->bitRate = bitRate; f->frameBits = b; f->expanded = 0;
    f->swp = r == P ? 0xffff : swp;
    if (b <= 12) { f->kShell = 0; f->mRings = 1; return 1; }
    while (b - 12 - 8 * q >= 32) q++;
    K = b - 12 - 8 * q;
    f->kShell = K;
    f->mRings = (int)ceil(sm_pow(2.0, K / 8.0) - 1e-12);
    return 1;
}

int v34_rate_configs(i32 sRate, i32 *rates)
{
    i32 lo, hi, r; int n = 0;
    if (sRate == 2400) { lo = 2400; hi = 21600; }
    else if (sRate == 3200) { lo = 4800; hi = 31200; }
    else if (sRate == 3429) { lo = 4800; hi = 33600; }
    else return 0;
    for (r = lo; r <= hi; r += 2400) rates[n++] = r;
    return n;
}

void v34_expanded_framing(const v34_framing *in, v34_framing *out)
{
    int min = (int)ceil(sm_pow(2.0, in->kShell / 8.0));
    int m = (int)JSROUND(1.25 * sm_pow(2.0, in->kShell / 8.0));
    *out = *in;
    out->mRings = m > min ? m : min;
    out->expanded = 1;
}

v34_cfg *v34_cfg_new(const v34_framing *f)
{
    v34_cfg *c = SM_NEW(v34_cfg);
    int J = 0, P = 0, k, p, i, n, M, ones;
    c->sRate = f->sRate; c->bitRate = f->bitRate; c->frameBits = f->frameBits;
    c->kShell = f->kShell; c->mRings = f->mRings; c->expanded = f->expanded;
    c->small = f->frameBits <= 12;
    c->qBits = c->small ? 0 : ((f->frameBits - f->kShell) / 4 - 3) / 2;
    t7(f->sRate, &J, &P);
    c->J = J; c->P = P;
    c->swp = f->swp & (((i32)1 << P) - 1);
    c->switching = c->swp != ((i32)1 << P) - 1;
    if (c->switching && !(c->swp & 1))     /* the JS throws: the right-most frame is high (8.2) */
        sm_log(SM_LOG_ERROR, "V34", "SWP %lx right-most bit must be 1", (unsigned long)f->swp);
    c->N = (int)JSROUND(f->bitRate * 0.28 / J);
    ones = 0; for (i = 0; i < P; i++) ones += (c->swp >> i) & 1;
    c->highFramesPerPeriod = c->N - (f->frameBits - 1) * P;
    if (ones != c->highFramesPerPeriod)    /* the JS throws: SWP must carry r high frames (8.2) */
        sm_log(SM_LOG_ERROR, "V34", "SWP %lx has %d high frames, 8.2 requires r=%d", (unsigned long)f->swp, ones,
               c->highFramesPerPeriod);
    c->ringSize = 1 << c->qBits;
    c->quarterPts = c->ringSize * c->mRings;
    c->quarter = SM_NEWN(v34_ip, c->quarterPts);
    v34_quarter_points(c->quarterPts, c->quarter);
    /* the label grid over coordinates 1 mod 4 within the selection's reach */
    {
        int R = 0, W;
        for (k = 0; k < c->quarterPts; k++) {
            if (SM_ABS(c->quarter[k].i) > R) R = SM_ABS(c->quarter[k].i);
            if (SM_ABS(c->quarter[k].q) > R) R = SM_ABS(c->quarter[k].q);
        }
        R = R + 4;
        W = (2 * R) / 4 + 2;
        c->labR = R; c->labW = W;
        c->lab = SM_NEWN(short, (long)W * W);
        for (k = 0; k < W * W; k++) c->lab[k] = -1;
        for (k = 0; k < c->quarterPts; k++) {
            int a = (c->quarter[k].i + R) / 4, b = (c->quarter[k].q + R) / 4;
            if (c->lab[a * W + b] < 0) c->lab[a * W + b] = (short)k;
        }
    }
    M = c->mRings;
    n = 8 * (M - 1) + 1;
    c->gn = n;
    c->g2 = SM_NEWN(double, n); c->g4 = SM_NEWN(double, n); c->g8 = SM_NEWN(double, n);
    c->z8 = SM_NEWN(double, n + 1);
    for (p = 0; p < n; p++) c->g2[p] = (p <= 2 * (M - 1)) ? (M - SM_ABS(p - (M - 1))) : 0;
    for (p = 0; p < n; p++) {
        double s = 0;
        if (p <= 4 * (M - 1)) for (i = 0; i <= p; i++) s += c->g2[i] * c->g2[p - i];
        c->g4[p] = s;
    }
    for (p = 0; p < n; p++) {
        double s = 0;
        if (p <= 8 * (M - 1)) for (i = 0; i <= p; i++) s += c->g4[i] * c->g4[p - i];
        c->g8[p] = s;
    }
    c->z8[0] = 0;
    for (p = 1; p <= n; p++) c->z8[p] = c->z8[p - 1] + c->g8[p - 1];
    c->groupBits = 3 + 2 * c->qBits;
    c->frameBitsHigh = f->frameBits; c->frameBitsLow = f->frameBits - 1;
    return c;
}

void v34_cfg_free(v34_cfg *c)
{
    if (!c) return;
    SM_FREE(c->quarter); SM_FREE(c->lab);
    SM_FREE(c->g2); SM_FREE(c->g4); SM_FREE(c->g8); SM_FREE(c->z8);
    free(c);
}

int v34_label_of(const v34_cfg *c, int i, int q)
{
    int a, b;
    if (m4(i) != 1 || m4(q) != 1) return -1;
    if (i < -c->labR || i > c->labR || q < -c->labR || q > c->labR) return -1;
    a = (i + c->labR) / 4; b = (q + c->labR) / 4;
    return c->lab[a * c->labW + b];
}

int v34_i3_groups(const v34_cfg *c, int n)
{
    if (!c->small) return 4;
    return n == 12 ? 4 : n == 11 ? 3 : n == 9 ? 1 : 0;
}

int v34_is_high(const v34_cfg *c, i32 idx)
{
    if (!c->switching) return 1;
    return ((c->swp >> (c->P - 1 - (int)(((idx % c->P) + c->P) % c->P))) & 1) == 1;
}

int v34_bits_for_frame(const v34_cfg *c, i32 idx) { return v34_is_high(c, idx) ? c->frameBits : c->frameBits - 1; }

#define G(a, k) ((k) >= 0 && (k) < c->gn ? c->a[k] : 0.0)

void v34_index_to_rings(const v34_cfg *c, double R0, int m[4][2])
{
    int A = 0, B = 0, C = 0, D = 0, p, M = c->mRings;
    double R1, R2, R3, R4, R5, s, E, F, Gv, H;
    while (A + 1 <= c->gn && c->z8[A + 1] <= R0) A++;
    for (;;) { s = 0; for (p = 0; p < B + 1; p++) s += G(g4, p) * G(g4, A - p); if (R0 - c->z8[A] - s < 0) break; B++; }
    s = 0; for (p = 0; p < B; p++) s += G(g4, p) * G(g4, A - p); R1 = R0 - c->z8[A] - s;
    R2 = fmod(R1, G(g4, B)); R3 = (R1 - R2) / G(g4, B);
    for (;;) { s = 0; for (p = 0; p < C + 1; p++) s += G(g2, p) * G(g2, B - p); if (R2 - s < 0) break; C++; }
    s = 0; for (p = 0; p < C; p++) s += G(g2, p) * G(g2, B - p); R4 = R2 - s;
    for (;;) { s = 0; for (p = 0; p < D + 1; p++) s += G(g2, p) * G(g2, A - B - p); if (R3 - s < 0) break; D++; }
    s = 0; for (p = 0; p < D; p++) s += G(g2, p) * G(g2, A - B - p); R5 = R3 - s;
    E = fmod(R4, G(g2, C)); F = (R4 - E) / G(g2, C); Gv = fmod(R5, G(g2, D)); H = (R5 - Gv) / G(g2, D);
    if (C < M) { m[0][0] = (int)E; m[0][1] = C - (int)E; } else { m[0][1] = M - 1 - (int)E; m[0][0] = C - m[0][1]; }
    if (B - C < M) { m[1][0] = (int)F; m[1][1] = B - C - (int)F; } else { m[1][1] = M - 1 - (int)F; m[1][0] = B - C - m[1][1]; }
    if (D < M) { m[2][0] = (int)Gv; m[2][1] = D - (int)Gv; } else { m[2][1] = M - 1 - (int)Gv; m[2][0] = D - m[2][1]; }
    if (A - B - D < M) { m[3][0] = (int)H; m[3][1] = A - B - D - (int)H; }
    else { m[3][1] = M - 1 - (int)H; m[3][0] = A - B - D - m[3][1]; }
}

double v34_rings_to_index(const v34_cfg *c, int m[4][2])
{
    int M = c->mRings, C, E, BmC, F, B, D, Gv, AmBmD, H, A, p;
    double R4, R5, s2 = 0, s3 = 0, s1 = 0, R2, R3, R1;
    C = m[0][0] + m[0][1]; E = (C < M) ? m[0][0] : M - 1 - m[0][1];
    BmC = m[1][0] + m[1][1]; F = (BmC < M) ? m[1][0] : M - 1 - m[1][1]; B = C + BmC;
    D = m[2][0] + m[2][1]; Gv = (D < M) ? m[2][0] : M - 1 - m[2][1];
    AmBmD = m[3][0] + m[3][1]; H = (AmBmD < M) ? m[3][0] : M - 1 - m[3][1]; A = B + D + AmBmD;
    R4 = F * G(g2, C) + E; R5 = H * G(g2, D) + Gv;
    for (p = 0; p < C; p++) s2 += G(g2, p) * G(g2, B - p);
    R2 = R4 + s2;
    for (p = 0; p < D; p++) s3 += G(g2, p) * G(g2, A - B - p);
    R3 = R5 + s3;
    R1 = R3 * G(g4, B) + R2;
    for (p = 0; p < B; p++) s1 += G(g4, p) * G(g4, A - p);
    return R1 + (A <= c->gn ? c->z8[A] : 0) + s1;
}

/* ringShares(k): the share of frames each ring takes with 2^k indices used */
static void ring_shares(const v34_cfg *c, int k, double *shares)
{
    int M = c->mRings, t, i, x, len = 1, total;
    double used = sm_pow(2.0, k), sum = 0;
    double *g7 = SM_NEWN(double, 7 * M + 1), *nx = SM_NEWN(double, 7 * M + 1);
    g7[0] = 1;
    for (t = 0; t < 7; t++) {
        int nl = len + M - 1;
        for (i = 0; i < nl; i++) nx[i] = 0;
        for (i = 0; i < len; i++) for (x = 0; x < M; x++) nx[i + x] += g7[i];
        for (i = 0; i < nl; i++) g7[i] = nx[i];
        len = nl;
    }
    for (x = 0; x < M; x++) shares[x] = 0;
    for (total = 0; total < c->gn; total++) {
        double before = c->z8[total], fraction;
        if (before >= used) break;
        fraction = (used - before) / c->g8[total];
        if (fraction > 1) fraction = 1;
        for (x = 0; x < M; x++) { int tt = total - x; if (tt >= 0 && tt < len) shares[x] += fraction * g7[tt]; }
    }
    for (x = 0; x < M; x++) sum += shares[x];
    for (x = 0; x < M; x++) shares[x] /= sum;
    free(g7); free(nx);
}

static double projection(double z) { return 1 + z / 6 + (z * z) / 120; }

void v34_exact_energies(const v34_cfg *c, double theta, double *plain, double *bent)
{
    int M = c->kShell > 0 ? c->mRings : 1, r, n, per = c->ringSize, lim = c->quarterPts - 1;
    double *shares = SM_NEWN(double, c->mRings + 1), pl = 0, be = 0;
    if (c->kShell > 0) {
        double high = (double)(c->switching ? c->highFramesPerPeriod : c->P) / c->P;
        double *l = SM_NEWN(double, c->mRings + 1);
        ring_shares(c, c->kShell, shares);
        ring_shares(c, c->kShell - 1, l);
        for (r = 0; r < c->mRings; r++) shares[r] = high * shares[r] + (1 - high) * l[r];
        free(l);
    } else shares[0] = 1;
    for (r = 0; r < M; r++) {
        double e = 0;
        for (n = 0; n < per; n++) { v34_ip p = c->quarter[SM_MIN(lim, r * per + n)]; e += (double)(p.i * p.i + p.q * p.q); }
        pl += shares[r] * (e / per);
    }
    for (r = 0; r < M; r++) {
        double e = 0;
        for (n = 0; n < per; n++) {
            v34_ip p = c->quarter[SM_MIN(lim, r * per + n)];
            double e0 = (double)(p.i * p.i + p.q * p.q), ph = projection(theta * e0 / pl);
            e += ph * ph * e0;
        }
        be += shares[r] * (e / per);
    }
    free(shares);
    *plain = pl; *bent = be;
}

static const struct { i32 b, s; double e; } MEAN_E_TABLE[] = {
    { 2400, 2400, 2 }, { 4800, 2400, 3.375 }, { 7200, 2400, 6.640869140625 },
    { 9600, 2400, 13.478897094726562 }, { 12000, 2400, 26.887435913085938 },
    { 14400, 2400, 53.664581298828125 }, { 16800, 2400, 107.13131332397461 },
    { 19200, 2400, 214.04667854309082 }, { 21600, 2400, 428.3117036819458 },
    { 4800, 3200, 2 }, { 7200, 3200, 4.265625 }, { 9600, 3200, 6.640869140625 },
    { 12000, 3200, 11.68988037109375 }, { 14400, 3200, 19.997817993164062 },
    { 16800, 3200, 32.398406982421875 }, { 19200, 3200, 53.664581298828125 },
    { 21600, 3200, 90.63729858398438 }, { 24000, 3200, 162.74551391601562 },
    { 26400, 3200, 258.59198570251465 }, { 28800, 3200, 428.3117036819458 },
    { 31200, 3200, 725.1307473182678 },
    { 4800, 3429, 2 }, { 7200, 3429, 3.625 }, { 9600, 3429, 5.6396484375 },
    { 12000, 3429, 10 }, { 14400, 3429, 15.4966064453125 }, { 16800, 3429, 24.276889038085937 },
    { 19200, 3429, 41.323544311523435 }, { 21600, 3429, 65.68058929443359 },
    { 24000, 3429, 107.13131332397461 }, { 26400, 3429, 172.21204681396483 },
    { 28800, 3429, 283.7604335784912 }, { 31200, 3429, 457.53277454376223 },
    { 33600, 3429, 727.6751909255981 }
};

/* meanEnergyComputed: frames averaged over 2^16 evenly spread shell indices */
static double frame_e(const v34_cfg *c, const double *ringE, double span)
{
    double e = 0; i32 i; int m[4][2], j;
    const i32 samples = 65536L;
    for (i = 0; i < samples; i++) {
        v34_index_to_rings(c, floor((i + 0.5) * span / samples), m);
        for (j = 0; j < 4; j++) { e += ringE[m[j][0]]; e += ringE[m[j][1]]; }
    }
    return e / (samples * 8.0);
}

double v34_mean_energy(const v34_cfg *c)
{
    int k, mm, j;
    double *ringE, hi, v; int r;
    if (!c->expanded)
        for (k = 0; k < (int)(sizeof MEAN_E_TABLE / sizeof MEAN_E_TABLE[0]); k++)
            if (MEAN_E_TABLE[k].b == c->bitRate && MEAN_E_TABLE[k].s == c->sRate) return MEAN_E_TABLE[k].e;
    ringE = SM_NEWN(double, c->mRings);
    for (mm = 0; mm < c->mRings; mm++) {
        double e = 0;
        for (j = 0; j < c->ringSize; j++) { v34_ip p = c->quarter[mm * c->ringSize + j]; e += (double)(p.i * p.i + p.q * p.q); }
        ringE[mm] = e / c->ringSize;
    }
    hi = frame_e(c, ringE, sm_pow(2.0, c->kShell));
    r = c->switching ? c->highFramesPerPeriod : c->P;
    v = r == c->P ? hi : (r * hi + (c->P - r) * frame_e(c, ringE, sm_pow(2.0, c->kShell - 1))) / c->P;
    free(ringE);
    return v;
}

static const char *const T12_8 = "0111011111111010", *const T12_7 = "01110111111110";

i32 v34_superframe_v0(int J, int P, i32 m)
{
    const char *pat = J == 8 ? T12_8 : T12_7;
    i32 h;
    if (m % (2 * P) != 0) return 0;
    h = m / (2 * P);
    return pat[(h + 2 * J - 2) % (2 * J)] == '1' ? 1 : 0;
}

static const signed char FIG9[4][4] = { { 0, 7, 4, 3 }, { 5, 2, 1, 6 }, { 4, 3, 0, 7 }, { 1, 6, 5, 2 } };

static int subset_label(double i, double q)
{
    int re = (int)fmod(fmod((i + 3) / 2, 4) + 4, 4), im = (int)fmod(fmod((q + 3) / 2, 4) + 4, 4);
    return FIG9[im][re];
}

static const u8 TABLE13[8][8] = {
    { 0x0, 0x0, 0x1, 0x1, 0x8, 0x8, 0x9, 0x9 },
    { 0x3, 0x2, 0x2, 0x3, 0xB, 0xA, 0xA, 0xB },
    { 0x5, 0x5, 0x4, 0x4, 0xD, 0xD, 0xC, 0xC },
    { 0x6, 0x7, 0x7, 0x6, 0xE, 0xF, 0xF, 0xE },
    { 0x8, 0x8, 0x9, 0x9, 0x0, 0x0, 0x1, 0x1 },
    { 0xB, 0xA, 0xA, 0xB, 0x3, 0x2, 0x2, 0x3 },
    { 0xD, 0xD, 0xC, 0xC, 0x5, 0x5, 0x4, 0x4 },
    { 0xE, 0xF, 0xF, 0xE, 0x6, 0x7, 0x7, 0x6 }
};

static int conv16_next(int state, int Y1, int Y2)
{
    int Y0 = state & 1;
    int ns = state ^ ((Y1 << 1) | (Y2 << 2) | ((Y2 ^ Y0) << 3) | (Y0 << 4));
    return ns >> 1;
}

static int tc_inputs(int code) { return code == 16 ? 3 : code == 32 ? 0xb : 0xf; }
static int tc_output(int code, int s) { return code == 16 ? (s >> 3) & 1 : code == 32 ? (s >> 4) & 1 : (s >> 5) & 1; }
static int tc_next(int code, int s, int y)
{
#define D(i) ((s >> (i)) & 1)
    int y1 = y & 1, y2 = (y >> 1) & 1, y3 = (y >> 2) & 1, y4 = (y >> 3) & 1;
    if (code == 16) return D(3) | ((D(0) ^ y2 ^ D(3)) << 1) | ((D(1) ^ y2) << 2) | ((D(2) ^ y1) << 3);
    if (code == 32) return D(4) | ((D(0) ^ y2) << 1) | ((D(1) ^ y1) << 2) | ((D(2) ^ y4) << 3) | ((D(3) ^ y2) << 4);
    {
        int s1 = D(0) ^ D(1), s3 = D(1) ^ y1;
        int n1 = y4 ^ s1 ^ (D(2) & s3), n2 = s1 ^ y3 ^ (y2 & D(2)) ^ D(3), n3 = s3 ^ D(2), n4 = D(2), n5 = D(5), n6 = D(4) ^ y2 ^ D(2);
        return n1 | (n2 << 1) | (n3 << 2) | (n4 << 3) | (n5 << 4) | (n6 << 5);
    }
#undef D
}

/* roundTo: to the nearest multiple of step, halves toward zero */
static double round_to(double v, double step)
{
    double a = fabs(v), whole = floor(a / step), rest = a - whole * step;
    return sm_sign(v) * (2 * rest > step ? whole + 1 : whole) * step;
}

#define FINE 128

void v34_coder_reset(v34_coder *c)
{
    c->zPrev = 0; c->conv = 0; c->rxZPrev = 0; c->m = 0; c->state = 0;
    memset(c->px, 0, sizeof c->px);
}

void v34_coder_init(v34_coder *c, const v34_cfg *cfg, const v34_peer_tx *tx)
{
    int k;
    memset(c, 0, sizeof *c);
    c->cfg = cfg;
    c->code = tx && tx->code ? tx->code : 16;
    c->nonlinear = tx ? !!tx->nonlinear : 0;
    for (k = 0; k < 3; k++) {
        c->h[k][0] = tx ? tx->precoding[k][0] : 0;
        c->h[k][1] = tx ? tx->precoding[k][1] : 0;
    }
    c->plain = !(c->code != 16 || c->nonlinear || c->h[0][0] || c->h[0][1] || c->h[1][0] || c->h[1][1] ||
                 c->h[2][0] || c->h[2][1]);
    if (c->nonlinear) {
        double plain, bent;
        v34_exact_energies(cfg, 0.3125, &plain, &bent);
        c->energy = plain;
        c->powerScale = sqrt(plain / bent);
    } else { c->energy = 0; c->powerScale = 1; }
    v34_coder_reset(c);
}

static void predict(const v34_coder *c, double p[2], double cc[2])
{
    double qr = 0, qi = 0, step; int k;
    for (k = 0; k < 3; k++) {
        const double *x = c->px[k];
        qr += x[0] * c->h[k][0] - x[1] * c->h[k][1];
        qi += x[0] * c->h[k][1] + x[1] * c->h[k][0];
    }
    p[0] = round_to(qr, 16384) / 16384; p[1] = round_to(qi, 16384) / 16384;
    step = 2 * (c->cfg->frameBitsHigh < 56 ? 1 : 2) * FINE;
    cc[0] = round_to(p[0], step); cc[1] = round_to(p[1], step);
}

static int modulo_carry(const double c0[2], const double c1[2])
{
    double p0 = fmod(fmod(c0[0] / 2 + c0[1] / 2, 2) + 2, 2), p1 = fmod(fmod(c1[0] / 2 + c1[1] / 2, 2) + 2, 2);
    return p0 != p1 ? 1 : 0;
}

static void encode_full(v34_coder *c, const u8 *bits, int nb, int high, sm_pt *pts)
{
    const v34_cfg *cfg = c->cfg;
    int K = cfg->kShell, q = cfg->qBits, RS = cfg->ringSize, kReal, i, j, k, t, bp, withI3, lim = cfg->quarterPts - 1;
    int rings[4][2]; double R0 = 0;
    kReal = cfg->small ? 0 : high ? K : K - 1;
    for (i = 0; i < kReal; i++) if (bits[i]) R0 += sm_pow(2.0, i);
    if (cfg->small) memset(rings, 0, sizeof rings); else v34_index_to_rings(cfg, R0, rings);
    withI3 = v34_i3_groups(cfg, nb);
    bp = kReal;
    for (j = 0; j < 4; j++) {
        int I1 = bits[bp++], I2 = bits[bp++], I3 = j < withI3 ? bits[bp++] : 0, Qk[2], Z, U0, carry, yIn;
        v34_ip v0, v1, u0, u1;
        double ap[2], ac[2], bpp[2], bc[2], y0[2], x0[2], y1[2], x1[2], ca[2], cb[2];
        for (k = 0; k < 2; k++) { int v = 0; for (t = 0; t < q; t++) v |= bits[bp++] << t; Qk[k] = v; }
        c->zPrev = (c->zPrev + I2 + 2 * I3) & 3;
        Z = c->zPrev;
        v0 = cfg->quarter[SM_MIN(lim, Qk[0] + RS * rings[j][0])];
        v1 = cfg->quarter[SM_MIN(lim, Qk[1] + RS * rings[j][1])];
        u0 = v34_rot_cw(v0, Z);
        predict(c, ap, ac);
        y0[0] = (double)u0.i * FINE + ac[0]; y0[1] = (double)u0.q * FINE + ac[1];
        x0[0] = y0[0] - ap[0]; x0[1] = y0[1] - ap[1];
        memmove(c->px[1], c->px[0], sizeof(double) * 4);
        c->px[0][0] = x0[0]; c->px[0][1] = x0[1];
        predict(c, bpp, bc);
        ca[0] = ac[0] / FINE; ca[1] = ac[1] / FINE; cb[0] = bc[0] / FINE; cb[1] = bc[1] / FINE;
        carry = modulo_carry(ca, cb);
        U0 = tc_output(c->code, c->state) ^ carry ^ (int)v34_superframe_v0(cfg->J, cfg->P, c->m++);
        u1 = v34_rot_cw(v1, (Z + 2 * I1 + U0) & 3);
        y1[0] = (double)u1.i * FINE + bc[0]; y1[1] = (double)u1.q * FINE + bc[1];
        x1[0] = y1[0] - bpp[0]; x1[1] = y1[1] - bpp[1];
        memmove(c->px[1], c->px[0], sizeof(double) * 4);
        c->px[0][0] = x1[0]; c->px[0][1] = x1[1];
        yIn = TABLE13[subset_label(y0[0] / FINE, y0[1] / FINE)][subset_label(y1[0] / FINE, y1[1] / FINE)] & tc_inputs(c->code);
        c->state = tc_next(c->code, c->state, yIn);
        for (k = 0; k < 2; k++) {
            const double *x = k ? x1 : x0;
            double pi = x[0] / FINE, pq = x[1] / FINE;
            double phi = c->nonlinear ? projection(0.3125 * (pi * pi + pq * pq) / c->energy) : 1;
            pts[2 * j + k].i = pi * phi; pts[2 * j + k].q = pq * phi;
        }
    }
}

void v34_coder_encode(v34_coder *c, const u8 *bits, int high, sm_pt *pts)
{
    const v34_cfg *cfg = c->cfg;
    int K = cfg->kShell, q = cfg->qBits, RS = cfg->ringSize, kReal, i, j, k, t, bp, withI3, nb;
    int rings[4][2]; double R0 = 0;
    nb = high ? cfg->frameBitsHigh : cfg->frameBitsLow;
    if (!c->plain) { encode_full(c, bits, nb, high, pts); return; }
    kReal = cfg->small ? 0 : high ? K : K - 1;
    for (i = 0; i < kReal; i++) if (bits[i]) R0 += sm_pow(2.0, i);
    if (cfg->small) memset(rings, 0, sizeof rings); else v34_index_to_rings(cfg, R0, rings);
    withI3 = v34_i3_groups(cfg, nb);
    bp = kReal;
    for (j = 0; j < 4; j++) {
        int I1 = bits[bp++], I2 = bits[bp++], I3 = j < withI3 ? bits[bp++] : 0, Qk[2], I, Z, U0, y;
        v34_ip u0, u1;
        for (k = 0; k < 2; k++) { int v = 0; for (t = 0; t < q; t++) v |= bits[bp++] << t; Qk[k] = v; }
        I = I2 + 2 * I3;
        Z = (I + c->zPrev) & 3;
        U0 = (c->conv & 1) ^ (int)v34_superframe_v0(cfg->J, cfg->P, c->m++);
        u0 = v34_rot_cw(cfg->quarter[Qk[0] + RS * rings[j][0]], Z);
        u1 = v34_rot_cw(cfg->quarter[Qk[1] + RS * rings[j][1]], (Z + 2 * I1 + U0) & 3);
        y = TABLE13[subset_label(u0.i, u0.q)][subset_label(u1.i, u1.q)];
        c->conv = conv16_next(c->conv, y & 1, (y >> 1) & 1);
        c->zPrev = Z;
        pts[2 * j].i = u0.i; pts[2 * j].q = u0.q;
        pts[2 * j + 1].i = u1.i; pts[2 * j + 1].q = u1.q;
    }
}

int v34_coder_decode(v34_coder *c, const sm_pt *pts, int high, u8 *bits)
{
    const v34_cfg *cfg = c->cfg;
    int K = cfg->kShell, q = cfg->qBits, RS = cfg->ringSize, kReal, nb, withI3, total, j, t, bp, i;
    int rings[4][2];
    double R0;
    kReal = cfg->small ? 0 : high ? K : K - 1;
    nb = high ? cfg->frameBitsHigh : cfg->frameBitsLow;
    withI3 = v34_i3_groups(cfg, nb);
    total = cfg->small ? nb : kReal + 4 * cfg->groupBits;
    memset(bits, 0, (size_t)total);
    bp = kReal;
    for (j = 0; j < 4; j++) {
        v34_ip ra, rb; int rota, rotb, label0, label1, Q0, Q1, Z, I, value, I1, I2, I3;
        v34_inv_rot((int)pts[2 * j].i, (int)pts[2 * j].q, &ra, &rota);
        v34_inv_rot((int)pts[2 * j + 1].i, (int)pts[2 * j + 1].q, &rb, &rotb);
        label0 = v34_label_of(cfg, ra.i, ra.q); label1 = v34_label_of(cfg, rb.i, rb.q);
        rings[j][0] = label0 >> q; rings[j][1] = label1 >> q;
        Q0 = label0 & (RS - 1); Q1 = label1 & (RS - 1);
        Z = rota;
        I = (Z - c->rxZPrev) & 3;
        value = (rotb - rota) & 3;
        I1 = value >> 1;
        I2 = I & 1; I3 = (I >> 1) & 1;
        c->rxZPrev = Z;
        bits[bp++] = (u8)I1; bits[bp++] = (u8)I2;
        if (j < withI3) bits[bp++] = (u8)I3;
        for (t = 0; t < q; t++) bits[bp++] = (u8)((Q0 >> t) & 1);
        for (t = 0; t < q; t++) bits[bp++] = (u8)((Q1 >> t) & 1);
    }
    R0 = cfg->small ? 0 : v34_rings_to_index(cfg, rings);
    for (i = 0; i < kReal; i++) bits[i] = (u8)((i32)fmod(floor(R0 / sm_pow(2.0, i)), 2.0) & 1);
    return total;
}

/* ---- V34Viterbi ------------------------------------------------------------ */
static double nearest_of_index(double v, int k)
{
    int base = 2 * k - 3;
    return base + 8 * JSROUND((v - base) / 8);
}

static signed char VIT_A[64], VIT_B[64]; static int VIT_OFF[9], CONV16N[64], vit_built;

static void vit_tables(void)
{
    int g, a, b, n = 0;
    if (vit_built) return;
    for (g = 0; g < 8; g++) {
        VIT_OFF[g] = n;
        for (a = 0; a < 8; a++) for (b = 0; b < 8; b++) {
            int y = TABLE13[a][b];
            if (((((a ^ b) & 1) << 2) | (y & 3)) == g) { VIT_A[n] = (signed char)a; VIT_B[n] = (signed char)b; n++; }
        }
    }
    VIT_OFF[8] = n;
    for (n = 0; n < 64; n++) CONV16N[n] = conv16_next(n >> 2, n & 1, (n >> 1) & 1);
    vit_built = 1;
}

void v34_vit_init(v34_vit *v, int J, int P)
{
    int k;
    vit_tables();
    memset(v, 0, sizeof *v);
    v->J = J; v->P = P;
    for (k = 0; k < 16; k++) v->metric[k] = 1e30;
    v->metric[0] = 0;
}

static void labels_into(double x0, double x1, double *d, double *pi8, double *pq8)
{
    int kq, ki, l;
    for (l = 0; l < 8; l++) d[l] = HUGE_VAL;
    for (kq = 0; kq < 4; kq++) {
        double pq = nearest_of_index(x1, kq), dq = (x1 - pq) * (x1 - pq);
        for (ki = 0; ki < 4; ki++) {
            double pi = nearest_of_index(x0, ki), dd = (x0 - pi) * (x0 - pi) + dq;
            l = FIG9[kq][ki];
            if (dd < d[l]) { d[l] = dd; pi8[l] = pi; pq8[l] = pq; }
        }
    }
}

void v34_vit_push(v34_vit *v, double xi, double xq)
{
    const int N = V34_VIT_DEPTH + 1;
    v34_vslot *slot;
    double d0[8], d1[8], gm[8], lo, *metric = v->metric, *next = v->next;
    int ga[8], gb[8], g, j, st, yl;
    i32 v0;
    if (!v->have_pending) { v->have_pending = 1; v->pending[0] = xi; v->pending[1] = xq; return; }
    slot = &v->ring[(v->head + v->len) % N];
    labels_into(v->pending[0], v->pending[1], d0, slot->i0, slot->q0);
    labels_into(xi, xq, d1, slot->i1, slot->q1);
    v->have_pending = 0;
    for (g = 0; g < 8; g++) {
        double bd = HUGE_VAL; int ba = -1, bb = -1;
        for (j = VIT_OFF[g]; j < VIT_OFF[g + 1]; j++) {
            int a = VIT_A[j], b = VIT_B[j]; double dd = d0[a] + d1[b];
            if (dd < bd) { bd = dd; ba = a; bb = b; }
        }
        gm[g] = bd; ga[g] = ba; gb[g] = bb;
    }
    v0 = v34_superframe_v0(v->J, v->P, v->m++);
    for (st = 0; st < 16; st++) next[st] = HUGE_VAL;
    for (st = 0; st < 16; st++) slot->pa[st] = -1;
    for (st = 0; st < 16; st++) {
        double base = metric[st]; int par;
        if (base >= 1e29) continue;
        par = (st & 1) ^ (int)v0;
        for (yl = 0; yl < 4; yl++) {
            int gg = (par << 2) | yl, ns = CONV16N[(st << 2) | yl];
            double m = base + gm[gg];
            if (m < next[ns]) { next[ns] = m; slot->prev[ns] = (signed char)st; slot->pa[ns] = (signed char)ga[gg]; slot->pb[ns] = (signed char)gb[gg]; }
        }
    }
    lo = HUGE_VAL; for (st = 0; st < 16; st++) if (next[st] < lo) lo = next[st];
    for (st = 0; st < 16; st++) next[st] -= lo;
    memcpy(v->metric, next, sizeof v->metric);
    v->len++;
    if (v->len > V34_VIT_DEPTH) {
        int h, a, b; v34_vslot *old;
        st = 0; for (j = 1; j < 16; j++) if (v->metric[j] < v->metric[st]) st = j;
        for (h = v->len - 1; h > 0; h--) st = v->ring[(v->head + h) % N].prev[st];
        old = &v->ring[v->head];
        a = old->pa[st]; b = old->pb[st];
        v->out[v->nout].i = old->i0[a]; v->out[v->nout].q = old->q0[a]; v->nout++;
        v->out[v->nout].i = old->i1[b]; v->out[v->nout].q = old->q1[b]; v->nout++;
        v->head = (v->head + 1) % N; v->len--;
    }
}

/* ---- V34Phase2.js ----------------------------------------------------------- */
double p2_db(double x) { return sm_pow(10.0, x / 20); }

const i32 P2_SYMBOL_RATES[6] = { 2400, 2743, 2800, 3000, 3200, 3429 };

const v34_infospec V34_INFO0 = {
    "INFO0", 49, { { 0, 3 }, { 45, 48 } }, 4, { 29, 44 }, { 12, 28 }, -1, I0_ACK, I0_N,
    { { 12, 12, 0 }, { 13, 13, 0 }, { 14, 14, 0 }, { 15, 15, 0 }, { 16, 16, 0 }, { 17, 17, 0 },
      { 18, 18, 0 }, { 19, 19, 0 }, { 20, 20, 0 }, { 21, 23, 0 }, { 24, 24, 0 }, { 25, 25, 0 },
      { 26, 27, 0 }, { 28, 28, 0 } }
};
#define RB(k) { 25 + 9 * (k), 25 + 9 * (k), 0 }, { 26 + 9 * (k), 29 + 9 * (k), 0 }, { 30 + 9 * (k), 33 + 9 * (k), 0 }
const v34_infospec V34_INFO1C = {
    "INFO1c", 109, { { 0, 3 }, { 105, 108 } }, 4, { 89, 104 }, { 12, 88 }, I1C_MD, -1, 4 + 18,
    { { 12, 14, 0 }, { 15, 17, 0 }, { 18, 24, 0 }, { 79, 88, 1 }, RB(0), RB(1), RB(2), RB(3), RB(4), RB(5) }
};
#undef RB
const v34_infospec V34_INFO1A = {
    "INFO1a", 70, { { 0, 3 }, { 66, 69 } }, 4, { 50, 65 }, { 12, 49 }, I1A_MD, -1, I1A_N,
    { { 12, 14, 0 }, { 15, 17, 0 }, { 18, 24, 0 }, { 25, 25, 0 }, { 26, 29, 0 }, { 30, 33, 0 },
      { 34, 36, 0 }, { 37, 39, 0 }, { 40, 49, 1 } }
};

static const u8 FRAME_SYNC[8] = { 0, 1, 1, 1, 0, 0, 1, 0 };

int v34_info_build(const v34_infospec *s, const i32 *vals, u8 *bits)
{
    int k, i;
    memset(bits, 0, (size_t)s->length);
    for (k = 0; k < 2; k++) for (i = s->fill[k][0]; i <= s->fill[k][1]; i++) bits[i] = 1;
    for (i = 0; i < 8; i++) bits[s->sync + i] = FRAME_SYNC[i];
    for (k = 0; k < s->nfields; k++) {
        int n = s->f[k].hi - s->f[k].lo + 1;
        i32 v = vals[k];
        if (s->f[k].sgn) v = ((v % (1L << n)) + (1L << n)) % (1L << n);
        bf_put(bits, s->f[k].lo, s->f[k].hi, (u32)v);
    }
    bf_put(bits, s->crc[0], s->crc[1], bf_crc(bits, 0, 0, s->covers[0], s->covers[1] + 1, 0));
    return s->length;
}

int v34_info_parse(const v34_infospec *s, const u8 *bits, i32 *vals)
{
    int i, k;
    for (i = 0; i < 8; i++) if (bits[s->sync + i] != FRAME_SYNC[i]) return 0;
    if (bf_get(bits, s->crc[0], s->crc[1]) != bf_crc(bits, 0, 0, s->covers[0], s->covers[1] + 1, 0)) return 0;
    for (k = 0; k < s->nfields; k++) {
        int n = s->f[k].hi - s->f[k].lo + 1;
        i32 v = (i32)bf_get(bits, s->f[k].lo, s->f[k].hi);
        if (s->f[k].sgn && v >= (1L << (n - 1))) v -= 1L << n;
        vals[k] = v;
    }
    return 1;
}

static const int PROBE_F[21] = { 150, 300, 450, 600, 750, 1050, 1350, 1500, 1650, 1950, 2100, 2250,
                                 2550, 2700, 2850, 3000, 3150, 3300, 3450, 3600, 3750 };
static const int PROBE_PH[21] = { 0, 180, 0, 0, 0, 0, 0, 0, 180, 0, 0, 180, 0, 180, 0, 180, 180, 180, 180, 0, 0 };
static float probe_tab[160]; static int probe_built;

/* probePeak: the sum's largest magnitude over a fine grid of one period */
static double probe_peak(void)
{
    /* the cosine table in four 40 KB pieces: one segment each on 16-bit */
    const i32 steps = 20000, piece = 5000;
    double peak = 0, *cs[4]; i32 j, k; int i;
    for (i = 0; i < 4; i++) cs[i] = SM_NEWN(double, piece);
    for (j = 0; j < steps; j++) cs[j / piece][j % piece] = cos(2 * SM_PI * j / steps);
    for (j = 0; j < steps; j++) {
        double s = 0;
        for (i = 0; i < 21; i++) {
            i32 h = PROBE_F[i] / 150;
            k = (h * j) % steps;
            s += (PROBE_PH[i] == 180 ? -1 : 1) * cs[k / piece][k % piece];
        }
        if (fabs(s) > peak) peak = fabs(s);
    }
    for (i = 0; i < 4; i++) free(cs[i]);
    return peak;
}

double v34_probe_sample(i32 index, double level)
{
    if (!probe_built) {
        double peak = probe_peak(); int i, k;
        for (i = 0; i < 160; i++) {
            double s = 0;
            for (k = 0; k < 21; k++) s += cos(2 * SM_PI * PROBE_F[k] * i / 8000 + PROBE_PH[k] * SM_PI / 180);
            probe_tab[i] = (float)(s / peak);
        }
        probe_built = 1;
    }
    return (double)probe_tab[((index % 160) + 160) % 160] * level;
}

/* ---- V34Phase3.js ------------------------------------------------------------ */
const v34_ip P3_P0_CW[4] = { { 1, 1 }, { 1, -1 }, { -1, -1 }, { -1, 1 } };

double v34_pp_phase(int i)
{
    int k = i / 4, I = i % 4;
    return (k % 3 == 1) ? SM_PI * (k * I + 4) / 6 : SM_PI * (k * I) / 6;
}

const char *const P3_J4 = "0000100110010001", *const P3_J16 = "0000110110010001",
           *const P3_JPRIME = "1111100110010001";

/* ---- V34Phase4.js ------------------------------------------------------------ */
static const int MP_STARTS[4] = { 17, 34, 51, 68 };
static const int MP1_STARTS[10] = { 17, 34, 51, 68, 85, 102, 119, 136, 153, 170 };
static const int MP1_COEFS[6][2] = { { 52, 67 }, { 69, 84 }, { 86, 101 }, { 103, 118 }, { 120, 135 }, { 137, 152 } };

u32 v34_mp_crc(const u8 *bits, int at) { return bf_crc(bits, MP_STARTS, 4, BF_SYNC_BITS, MP_CRC_START, at); }
u32 v34_mp1_crc(const u8 *bits, int at) { return bf_crc(bits, MP1_STARTS, 10, BF_SYNC_BITS, MP1_CRC_START, at); }

void v34_mp_build(const v34_mp_opts *o, u8 *bits)
{
    int i, t = o->trellis == 32 ? 1 : o->trellis == 64 ? 2 : 0;
    bf_new_seq(bits, MP_BITS, MP_STARTS, 4);
    bits[18] = 0;
    bf_put(bits, 20, 23, (u32)(o->callToAnswer / 2400));
    bf_put(bits, 24, 27, (u32)(o->answerToCall / 2400));
    bits[28] = (u8)(o->aux ? 1 : 0);
    bf_put(bits, 29, 30, (u32)t);
    bits[31] = (u8)(o->theta ? 1 : 0);
    bits[32] = (u8)(o->expandedShaping ? 1 : 0);
    bits[33] = (u8)(o->ack ? 1 : 0);
    for (i = 0; i < 14; i++) bits[35 + i] = (u8)((o->rates >> i) & 1);
    bits[50] = (u8)(o->asymmetric ? 1 : 0);
    bf_put(bits, MP_CRC_START + 1, MP_CRC_START + 16, v34_mp_crc(bits, 0));
}

static int s16(u32 v) { return v & 0x8000 ? (int)((long)v - 0x10000L) : (int)v; }

void v34_mp_parse(const u8 *bits, int len, v34_mp *mp)
{
    static const int TS[4] = { 16, 32, 64, 0 };
    int i, sync = 1;
    if (bits[18] == 1 && len >= MP1_BITS) {
        u8 t0[MP_BITS]; int c[6];
        memcpy(t0, bits, MP_BITS); t0[18] = 0;
        v34_mp_parse(t0, MP_BITS, mp);
        for (i = 0; i < 6; i++) c[i] = s16(bf_get(bits, MP1_COEFS[i][0], MP1_COEFS[i][1]));
        mp->type = 1; mp->asymmetric = !!bits[50];
        mp->crcOk = v34_mp1_crc(bits, 0) == bf_get(bits, MP1_CRC_START + 1, MP1_CRC_START + 16);
        for (i = 0; i < 3; i++) { mp->precoding[i][0] = c[2 * i]; mp->precoding[i][1] = c[2 * i + 1]; }
        return;
    }
    for (i = 0; i < BF_SYNC_BITS; i++) if (bits[i] != 1) sync = 0;
    mp->sync = sync;
    mp->crcOk = v34_mp_crc(bits, 0) == bf_get(bits, MP_CRC_START + 1, MP_CRC_START + 16);
    mp->type = bits[18];
    mp->callToAnswer = (i32)bf_get(bits, 20, 23) * 2400;
    mp->answerToCall = (i32)bf_get(bits, 24, 27) * 2400;
    mp->aux = !!bits[28];
    mp->trellis = TS[bf_get(bits, 29, 30)];
    mp->theta = bits[31] ? 0.3125 : 0;
    mp->expandedShaping = !!bits[32];
    mp->ack = !!bits[33];
    mp->rates = 0;
    for (i = 0; i < 14; i++) if (bits[35 + i]) mp->rates |= 1 << i;
    mp->asymmetric = !!bits[50];
    memset(mp->precoding, 0, sizeof mp->precoding);
}

/* quarterPoints(4) */
const v34_ip MP16_POINTS[4] = { { 1, 1 }, { -3, 1 }, { 1, -3 }, { -3, -3 } };
