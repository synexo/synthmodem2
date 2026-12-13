/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * C port of vendor/src/dsp/ModemDSP.js: the coordinator between the line and
 * the handshake.  Transmit is generated in the modem's native 20 ms blocks and
 * handed out in whatever sizes the application asks for, so the modem behaves
 * identically however its audio is carried.
 */
#include <stdio.h>
#include "hshake.h"

static const char *TAG = "ModemDSP";

struct sm_modem {
    sm_role role;
    sm_config cfg;
    sm_modem_cb cb;
    void *ctx;
    sm_hs *hs;
    sm_twowire tw;
    sm_clockpair line; int has_line;
    int connected, started, lost;
    sm_i32 silent_pkts, cd_off;
    float stage[SM_BLOCK]; int stage_pos;
    double sil_acc; int sil_n;
    char phase_key[64];
    sm_connect_info info;
    sm_protocol cur_proto; sm_i32 cur_bps;
};

void sm_config_default(sm_config *c, sm_protocol p)
{
    memset(c, 0, sizeof *c);
    c->nprefs = 1; c->prefs[0] = p;
    c->nmodes = 1; c->modes[0] = p;
    c->force = SM_NONE;
    c->advertise = SM_NONE;
    c->enable_v8 = 1;
    c->ec_enabled = 1;
    c->compression = SM_COMP_BOTH;
    c->two_wire.enabled = 0;
    c->two_wire.near_loss_db = -12; c->two_wire.near_delay_ms = 1;
    c->two_wire.far_loss_db = -24; c->two_wire.far_delay_ms = 20;
    c->two_wire.line_loss_db = -10;
    c->answer_tone_delay_ms = 1000;
    c->answer_tone_duration_ms = 3300;
    c->listen_window_ms = 12000;
    c->cd_stable_ms = -1;
    c->training_ms[SM_V21] = 0;
    c->training_ms[SM_BELL103] = 1000;
    c->training_ms[SM_V22] = 600;
    c->training_ms[SM_V22BIS] = 600;
    c->training_ms[SM_V23] = 0;
    c->silence_threshold = 0.001;
    c->silence_hangup_packets = 750;
    c->carrier_loss_ms = 1400;
}

void sm_config_set_list(sm_config *c, const sm_protocol *list, int n)
{
    if (n > SM_MAXLIST) n = SM_MAXLIST;
    memcpy(c->prefs, list, sizeof(sm_protocol) * (size_t)n);
    memcpy(c->modes, list, sizeof(sm_protocol) * (size_t)n);
    c->nprefs = c->nmodes = n;
}

/* a protocol this build leaves out is neither offered nor started */
static void drop_unavailable(sm_config *c)
{
    int k, n;
    for (k = n = 0; k < c->nprefs; k++) if (sm_protocol_available(c->prefs[k])) c->prefs[n++] = c->prefs[k];
    c->nprefs = n;
    for (k = n = 0; k < c->nmodes; k++) if (sm_protocol_available(c->modes[k])) c->modes[n++] = c->modes[k];
    c->nmodes = n;
    if (c->force != SM_NONE && !sm_protocol_available(c->force)) c->force = SM_NONE;
    if (c->advertise != SM_NONE && !sm_protocol_available(c->advertise)) c->advertise = SM_NONE;
    if (!c->nprefs && !c->nmodes) { c->nprefs = c->nmodes = 1; c->prefs[0] = c->modes[0] = SM_V22BIS; }
}

static void emit(sm_modem *m, sm_modem_event *e)
{
    if (m->cb) m->cb(m->ctx, e);
}

static void hs_connected(void *ctx, sm_protocol p, sm_i32 bps, const char *ec, const char *comp)
{
    sm_modem *m = (sm_modem *)ctx;
    sm_modem_event e;
    m->connected = 1;
    m->cur_proto = p; m->cur_bps = bps;
    m->info.protocol = p; m->info.bps = bps;
    m->info.error_control = ec; m->info.compression = comp;
    sm_log(SM_LOG_INFO, TAG, "Modem connected: %s @ %ld bps", sm_protocol_name(p), (long)bps);
    memset(&e, 0, sizeof e);
    e.type = SM_EVT_CONNECTED; e.info = &m->info;
    emit(m, &e);
}

static void hs_data(void *ctx, const sm_u8 *buf, sm_i32 n)
{
    sm_modem *m = (sm_modem *)ctx;
    sm_modem_event e;
    memset(&e, 0, sizeof e);
    e.type = SM_EVT_DATA; e.data = buf; e.len = n;
    emit(m, &e);
}

static void hs_failed(void *ctx, const char *reason)
{
    sm_modem *m = (sm_modem *)ctx;
    sm_modem_event e;
    memset(&e, 0, sizeof e);
    e.type = SM_EVT_FAILED; e.reason = reason;
    emit(m, &e);
}

sm_modem *sm_modem_new(sm_role role, const sm_config *cfg, sm_modem_cb cb, void *ctx)
{
    sm_modem *m = SM_NEW(sm_modem);
    sm_hs_events ev;
    m->role = role;
    if (cfg) m->cfg = *cfg; else sm_config_default(&m->cfg, SM_V21);
    drop_unavailable(&m->cfg);
    m->cb = cb; m->ctx = ctx;
    ev.connected = hs_connected; ev.data = hs_data; ev.failed = hs_failed; ev.ctx = m;
    m->hs = sm_hs_new(role, &m->cfg, &ev);
    if (m->cfg.two_wire.enabled) {
        sm_twowire_init(&m->tw, m->cfg.two_wire.near_loss_db, m->cfg.two_wire.near_delay_ms,
                        m->cfg.two_wire.far_loss_db, m->cfg.two_wire.far_delay_ms,
                        m->cfg.two_wire.line_loss_db);
        sm_clockpair_init(&m->line, &m->tw);
        m->has_line = 1;
    }
    m->stage_pos = SM_BLOCK;
    m->cur_proto = SM_NONE;
    return m;
}

void sm_modem_free(sm_modem *m)
{
    if (!m) return;
    sm_hs_free(m->hs);
    if (m->has_line) sm_clockpair_free(&m->line);
    free(m);
}

void sm_modem_start(sm_modem *m, int opts)
{
    if (m->started) return;
    m->started = 1;
    sm_hs_start(m->hs, !!(opts & SM_START_SKIP_V8), !!(opts & SM_START_SKIP_ANSAM));
}

void sm_modem_stop(sm_modem *m)
{
    m->started = 0;
    sm_hs_stop(m->hs);
}

static void report_phase(sm_modem *m)
{
    sm_phase_info d;
    char key[64];
    sm_modem_event e;
    if (!sm_hs_describe(m->hs, &d)) return;
    sprintf(key, "%d|%d|%.40s", (int)d.protocol, d.phase, d.signal ? d.signal : "");
    if (!strcmp(key, m->phase_key)) return;
    strcpy(m->phase_key, key);
    memset(&e, 0, sizeof e);
    e.type = SM_EVT_PHASE; e.phase = &d;
    emit(m, &e);
}

static void emit_block(sm_modem *m)
{
    sm_hs_generate(m->hs, m->stage, SM_BLOCK);
    if (m->has_line) {
        sm_i32 nh;
        const float *heard = sm_clockpair_sent(&m->line, m->stage, SM_BLOCK, &nh);
        if (nh) {
            float *tmp = SM_NEWN(float, nh);
            memcpy(tmp, heard, sizeof(float) * (size_t)nh);
            sm_hs_receive(m->hs, tmp, nh);
            free(tmp);
        }
    }
    m->stage_pos = 0;
    report_phase(m);
}

void sm_modem_tx(sm_modem *m, float *out, sm_i32 n)
{
    while (n > 0) {
        sm_i32 take;
        if (!m->started) { memset(out, 0, sizeof(float) * (size_t)n); return; }
        if (m->stage_pos >= SM_BLOCK) emit_block(m);
        take = SM_MIN(n, SM_BLOCK - m->stage_pos);
        memcpy(out, m->stage + m->stage_pos, sizeof(float) * (size_t)take);
        m->stage_pos += take;
        out += take; n -= take;
    }
}

static void watch_carrier(sm_modem *m, sm_i32 n)
{
    sm_proto *p = (m->connected && !m->lost) ? sm_hs_pump(m->hs) : 0;
    const char *why;
    int on;
    sm_modem_event e;
    if (!p || !p->ops->carrier_on || (on = p->ops->carrier_on(p)) < 0) return;
    m->cd_off = on ? 0 : m->cd_off + n;
    why = p->ops->lost ? p->ops->lost(p) : 0;
    if (!why && m->cd_off >= m->cfg.carrier_loss_ms * SR / 1000) why = "no carrier";
    if (!why) return;
    m->lost = 1;
    sm_log(SM_LOG_WARN, TAG, "lost carrier (%s) - emitting carrierLost", why);
    memset(&e, 0, sizeof e);
    e.type = SM_EVT_CARRIER_LOST; e.reason = why;
    emit(m, &e);
}

void sm_modem_rx(sm_modem *m, const float *in, sm_i32 n)
{
    sm_i32 i;
    if (!m->started || n <= 0) return;
    /* silence detection, per 20 ms of received audio */
    for (i = 0; i < n; i++) {
        m->sil_acc += (double)in[i] * in[i];
        if (++m->sil_n == SM_BLOCK) {
            double level = sqrt(m->sil_acc / SM_BLOCK);
            m->sil_acc = 0; m->sil_n = 0;
            if (level < m->cfg.silence_threshold) {
                if (++m->silent_pkts >= m->cfg.silence_hangup_packets) {
                    sm_modem_event e;
                    sm_log(SM_LOG_WARN, TAG, "%ld silent packets - emitting silence-hangup", (long)m->silent_pkts);
                    m->silent_pkts = 0;
                    memset(&e, 0, sizeof e);
                    e.type = SM_EVT_SILENCE_HANGUP;
                    emit(m, &e);
                    if (!m->started) return;
                }
            } else m->silent_pkts = 0;
        }
    }
    if (m->has_line) {
        sm_i32 nh;
        const float *heard = sm_clockpair_received(&m->line, in, n, &nh);
        if (nh) {
            float *tmp = SM_NEWN(float, nh);
            memcpy(tmp, heard, sizeof(float) * (size_t)nh);
            sm_hs_receive(m->hs, tmp, nh);
            free(tmp);
        }
    } else sm_hs_receive(m->hs, in, n);
    watch_carrier(m, n);
}

sm_i32 sm_modem_write(sm_modem *m, const sm_u8 *data, sm_i32 n)
{
    if (!m->connected) {
        sm_log(SM_LOG_WARN, TAG, "write() called before modem connected");
        return 0;
    }
    sm_hs_write(m->hs, data, n);
    return n;
}

sm_i32 sm_modem_tx_pending(const sm_modem *m) { return sm_hs_tx_pending(m->hs); }
int sm_modem_connected(const sm_modem *m) { return m->connected; }
sm_protocol sm_modem_protocol(const sm_modem *m) { return sm_hs_protocol(m->hs); }
sm_i32 sm_modem_bps(const sm_modem *m)
{
    sm_proto *p = sm_hs_pump(m->hs);
    sm_i32 b = p && p->ops->bps ? p->ops->bps(p) : 0;
    return b ? b : m->cur_bps;
}

int sm_modem_retrain(sm_modem *m)
{
    sm_proto *p = sm_hs_pump(m->hs);
    if (!p || !p->ops->retrain) return 0;
    return p->ops->retrain(p);
}

int sm_modem_renegotiate(sm_modem *m, sm_i32 bps)
{
    sm_proto *p = sm_hs_pump(m->hs);
    if (!p || !p->ops->renegotiate) return 0;
    return p->ops->renegotiate(p, bps);
}

/* ---- sample format helpers ------------------------------------------------- */
void sm_s16_to_float(const sm_i16 *in, float *out, sm_i32 n)
{
    sm_i32 i;
    for (i = 0; i < n; i++) out[i] = in[i] / 32768.0f;
}

void sm_float_to_s16(const float *in, sm_i16 *out, sm_i32 n)
{
    sm_i32 i;
    for (i = 0; i < n; i++) {
        double v = floor(in[i] * 32768.0 + 0.5);
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        out[i] = (sm_i16)v;
    }
}
