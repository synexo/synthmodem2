/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * smpeer: one modem driven in lockstep over stdin/stdout, so a test harness in
 * another language (test/js/interop.js runs the JavaScript original against
 * it) can be the far end.  Little-endian float32 audio, 160 samples a step.
 *
 *   smpeer originate|answer PROTO[,PROTO...] [nov8] [noec] [v44|v42bis|nocomp] [log] [skipv8]
 *
 * Input records:   'A' + 160 float32   one step: transmit, then hear these
 *                  'W' + u16 len + bytes  payload to send
 *                  'R'                    ask for a retrain
 *                  'N' + u32 bps          ask for a renegotiation
 *                  'Q'                    quit
 * Output per step: 160 float32, then text lines "EV ..." and a final "END".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "synthmdm.h"

#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif

static char evbuf[65536];
static int evlen = 0;

static void addev(const char *s)
{
    int n = (int)strlen(s);
    if (evlen + n + 1 < (int)sizeof evbuf) { memcpy(evbuf + evlen, s, (size_t)n); evlen += n; evbuf[evlen++] = '\n'; }
}

static void cb(void *ctx, const sm_modem_event *e)
{
    char line[2600];
    sm_i32 i, o;
    (void)ctx;
    switch (e->type) {
    case SM_EVT_CONNECTED:
        sprintf(line, "EV connected %s %ld %s %s", sm_protocol_name(e->info->protocol), (long)e->info->bps,
                e->info->error_control, e->info->compression ? e->info->compression : "-");
        addev(line);
        break;
    case SM_EVT_DATA:
        for (o = 0; o < e->len; o += 1024) {
            sm_i32 k = e->len - o < 1024 ? e->len - o : 1024;
            strcpy(line, "EV data ");
            for (i = 0; i < k; i++) sprintf(line + 8 + 2 * i, "%02x", e->data[o + i]);
            addev(line);
        }
        break;
    case SM_EVT_FAILED: sprintf(line, "EV failed %s", e->reason); addev(line); break;
    case SM_EVT_CARRIER_LOST: sprintf(line, "EV lost %s", e->reason); addev(line); break;
    case SM_EVT_SILENCE_HANGUP: addev("EV silence"); break;
    case SM_EVT_PHASE:
        sprintf(line, "EV phase %s %d %s", sm_protocol_name(e->phase->protocol), e->phase->phase,
                e->phase->signal ? e->phase->signal : "-");
        addev(line);
        break;
    }
}

static void logger(void *ctx, int level, const char *tag, const char *msg)
{
    (void)ctx; (void)level;
    fprintf(stderr, "C[%s] %s\n", tag, msg);
}

static int readn(void *p, size_t n) { return fread(p, 1, n, stdin) == n; }

int main(int argc, char **argv)
{
    sm_config c;
    sm_modem *m;
    sm_protocol list[SM_MAXLIST];
    int nl = 0, i, opts = 0;
    char *tok, *protos;
    float in[160], out[160];
    if (argc < 3) { fprintf(stderr, "usage: smpeer originate|answer PROTO[,..] [opts]\n"); return 2; }
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    protos = argv[2];
    for (tok = strtok(protos, ","); tok && nl < SM_MAXLIST; tok = strtok(0, ",")) {
        sm_protocol p = sm_protocol_from_name(tok);
        if (p != SM_NONE) list[nl++] = p;
    }
    sm_config_default(&c, list[0]);
    sm_config_set_list(&c, list, nl);
    sm_set_logger(0, 0, SM_LOG_ERROR);
    for (i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "nov8")) c.enable_v8 = 0;
        else if (!strcmp(argv[i], "noec")) c.ec_enabled = 0;
        else if (!strcmp(argv[i], "v44")) c.compression = SM_COMP_V44;
        else if (!strcmp(argv[i], "v42bis")) c.compression = SM_COMP_V42BIS;
        else if (!strcmp(argv[i], "nocomp")) c.compression = SM_COMP_NONE;
        else if (!strcmp(argv[i], "skipv8")) opts |= SM_START_SKIP_V8;
        else if (!strcmp(argv[i], "twowire")) c.two_wire.enabled = 1;
        else if (!strncmp(argv[i], "v34rate=", 8)) c.v34_rate = atol(argv[i] + 8);
        else if (!strcmp(argv[i], "log")) sm_set_logger(logger, 0, SM_LOG_INFO);
        else if (!strcmp(argv[i], "debug")) sm_set_logger(logger, 0, SM_LOG_DEBUG);
    }
    m = sm_modem_new(!strcmp(argv[1], "answer") ? SM_ANSWER : SM_ORIGINATE, &c, cb, 0);
    sm_modem_start(m, opts);
    for (;;) {
        int t = getc(stdin);
        if (t == EOF || t == 'Q') break;
        if (t == 'A') {
            if (!readn(in, sizeof in)) break;
            evlen = 0;
            sm_modem_tx(m, out, 160);
            sm_modem_rx(m, in, 160);
            fwrite(out, sizeof out, 1, stdout);
            {
                char pend[64];
                sprintf(pend, "EV pending %ld", (long)sm_modem_tx_pending(m));
                addev(pend);
            }
            fwrite(evbuf, 1, (size_t)evlen, stdout);
            fputs("END\n", stdout);
            fflush(stdout);
        } else if (t == 'W') {
            unsigned char lb[2];
            static unsigned char buf[65536];
            unsigned len;
            if (!readn(lb, 2)) break;
            len = lb[0] | (lb[1] << 8);
            if (len && !readn(buf, len)) break;
            sm_modem_write(m, buf, (sm_i32)len);
        } else if (t == 'R') {
            sm_modem_retrain(m);
        } else if (t == 'N') {
            unsigned char b4[4];
            if (!readn(b4, 4)) break;
            sm_modem_renegotiate(m, (sm_i32)(b4[0] | (b4[1] << 8) | ((long)b4[2] << 16) | ((long)b4[3] << 24)));
        }
    }
    sm_modem_free(m);
    return 0;
}
