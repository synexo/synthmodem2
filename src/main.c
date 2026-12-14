/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * synthmodem2: an all-round virtual modem server.
 *
 * Reads the configuration, builds the modem ports it names, and runs the
 * main loop until interrupted.
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audiodev.h"
#include "config.h"
#include "dte.h"
#include "exchange.h"
#include "log.h"
#include "loop.h"
#include "phonebook.h"
#include "port.h"
#include "impair.h"
#include "net.h"
#include "ppp.h"
#include "sound.h"
#include "record.h"
#include "speaker.h"
#include "bench.h"
#include "dash.h"
#include "cli.h"
#include "secure.h"
#include "version.h"

#define MAX_PORTS 16

static sm2_loop *g_loop;

static void usage(FILE *f)
{
    fprintf(f,
        "usage: synthmodem2 [options]\n"
        "  -c, --config FILE   read the configuration from FILE\n"
        "  -v, --verbose       more logging (twice for everything)\n"
        "  -q, --quiet         errors only\n"
        "      --fast          virtual time: calls run as fast as the CPU allows\n"
        "      --check         read the configuration, say what would run, and exit\n"
        "      --list-audio    list the sound devices the speaker and sound lines can name\n"
        "      --dashboard [[HOST:]PORT]\n"
        "                      serve the operator dashboard (default 127.0.0.1:8080)\n"
        "      --no-console    no modem on the console when the configuration has no\n"
        "                      [port] sections: to run as a background service\n"
        "      --bench [CALLS[,MOD[,SECS]]]\n"
        "                      how many calls one core carries: CALLS calls at once\n"
        "                      (default 8) of modulation MOD (V32B) for SECS s (20)\n"
        "\n"
        "Every setting of the configuration file can be given here too, as\n"
        "--SECTION.KEY=VALUE (--port.vcom.init=ATE0, --sip.account.voip.user=me),\n"
        "and these have short forms:\n"
        "      --port NAME[=DTE]          a modem port (DTE: stdio, serial:DEV,\n"
        "                                 pty:LINK, tcp:[HOST:]PORT)\n"
        "  -n, --number NUMBER=TARGET     a phonebook entry (NUMBER * takes any)\n"
        "      --listen [HOST:]PORT=TARGET[,raw][,bypass][,callers=N]\n"
        "                                 network callers reach TARGET\n"
        "      --peer [HOST:]PORT[=TARGET]   peer lines from other instances\n"
        "      --sip [HOST:]PORT[=TARGET]    SIP calls in\n"
        "      --log LEVEL                error, warn, info, debug or trace\n"
        "      --record DIR               record every audio call to WAV files\n"
        "A file and the command line can be used together; a setting they give\n"
        "different values is an error.\n"
        "\n"
        "  -V, --version       print the version\n"
        "  -h, --help          this text\n"
        "\n"
        "With no configuration file, one modem port runs on the console:\n"
        "type AT commands, ATDT echo to call a local answering modem, or\n"
        "ATDT host:port to reach a telnet BBS through a gateway modem.\n");
}

static void on_signal(int sig)
{
    (void)sig;
    if (g_loop) sm2_loop_stop(g_loop);
}

static int is_port_section(const char *s) { return strncmp(s, "port ", 5) == 0 && s[5]; }

int main(int argc, char **argv)
{
    const char *cfgpath = NULL;
    int verbose = 0, quiet = 0, fast = 0, check = 0, list_audio = 0, i, nports = 0, nsounds = 0, rc = 1, level;
    char err[300];
    sm2_cfg *cfg;
    sm2_phonebook *pb = NULL;
    sm2_exchange *x = NULL;
    sm2_speaker *speaker = NULL;
    sm2_recorder *recorder = NULL;
    sm2_port *ports[MAX_PORTS] = { 0 };
    sm2_sound *sounds[MAX_PORTS] = { 0 };
    sm2_dte_stdio *console = NULL;
    sm2_dte *dtes[MAX_PORTS] = { 0 };
    int console_used = 0, bench = 0, no_console = 0;
    const char *bench_spec = NULL, *dashboard = NULL;
    sm2_dash *dash = NULL;
    sm2_cfg *cli = sm2_cfg_new();
    int r;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        r = sm2_cli_option(cli, argc, argv, &i, err, sizeof err);
        if (r < 0) { fprintf(stderr, "synthmodem2: %s\n", err); sm2_cfg_free(cli); return 2; }
        if (r > 0) continue;
        if ((!strcmp(a, "-c") || !strcmp(a, "--config")) && i + 1 < argc) cfgpath = argv[++i];
        else if (!strcmp(a, "-v") || !strcmp(a, "--verbose")) verbose++;
        else if (!strcmp(a, "-vv")) verbose += 2;
        else if (!strcmp(a, "-q") || !strcmp(a, "--quiet")) quiet = 1;
        else if (!strcmp(a, "--fast")) fast = 1;
        else if (!strcmp(a, "--check")) check = 1;
        else if (!strcmp(a, "--list-audio")) list_audio = 1;
        else if (!strcmp(a, "--no-console")) no_console = 1;
        else if (!strncmp(a, "--dashboard=", 12)) dashboard = a + 12;
        else if (!strcmp(a, "--dashboard")) {
            dashboard = "";
            if (i + 1 < argc && argv[i + 1][0] != '-') dashboard = argv[++i];
        }
        else if (!strcmp(a, "--bench")) {
            bench = 1;
            if (i + 1 < argc && argv[i + 1][0] != '-') bench_spec = argv[++i];
        }
        else if (!strcmp(a, "-V") || !strcmp(a, "--version")) {
            printf("synthmodem2 %s (%s)\n", SM2_VERSION, sm_version());
            printf("dialling out: %s\n", sm2_sec_features());
            sm2_cfg_free(cli);
            return 0;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) { usage(stdout); sm2_cfg_free(cli); return 0; }
        else { fprintf(stderr, "synthmodem2: unknown option %s\n\n", a); usage(stderr); sm2_cfg_free(cli); return 2; }
    }

    if (dashboard && dashboard[0]) {
        char spec[300];
        snprintf(spec, sizeof spec, "dashboard.listen=%s", dashboard);
        r = sm2_cli_set(cli, spec, err, sizeof err);
    } else r = 0;
    if (r) {
        fprintf(stderr, "synthmodem2: %s\n", err);
        sm2_cfg_free(cli);
        return 2;
    }
    if (list_audio) { sm2_cfg_free(cli); return sm2_audiodev_list(stdout) < 0 ? 1 : 0; }
    if (bench) {
        sm2_bench_opts bo;
        if (sm2_bench_parse(bench_spec, &bo, err, sizeof err)) {
            fprintf(stderr, "synthmodem2: %s\n", err);
            sm2_cfg_free(cli);
            return 2;
        }
        sm2_plat_init();
        sm2_log_init(verbose ? SM_LOG_INFO + verbose - 1 : SM_LOG_ERROR);
        sm2_cfg_free(cli);
        rc = sm2_bench_run(&bo, stdout);
        sm2_plat_done();
        return rc;
    }

    if (sm2_plat_init()) { fprintf(stderr, "synthmodem2: network start-up failed\n"); sm2_cfg_free(cli); return 1; }

    cfg = sm2_cfg_new();
    if (cfgpath && sm2_cfg_load_file(cfg, cfgpath, err, sizeof err)) {
        fprintf(stderr, "synthmodem2: %s\n", err);
        goto done;
    }
    if (sm2_cli_merge(cfg, cli, cfgpath, err, sizeof err)) { fprintf(stderr, "synthmodem2: %s\n", err); goto done; }

    /* No port sections: one modem on the console. */
    for (i = 0; i < sm2_cfg_nsections(cfg); i++)
        if (is_port_section(sm2_cfg_section(cfg, i))) break;
    if (i == sm2_cfg_nsections(cfg) && !no_console) sm2_cfg_set(cfg, "port console", "dte", "stdio");

    /* Someone typing at a modem on this terminal sees what the modem says, not
     * the log: warnings only, unless a level was asked for. */
    {
        int typing = 0;
        for (i = 0; i < sm2_cfg_nsections(cfg); i++) {
            const char *sec = sm2_cfg_section(cfg, i);
            if (is_port_section(sec) && sm2_strcaseeq(sm2_cfg_get(cfg, sec, "dte", "stdio"), "stdio")) typing = 1;
        }
        typing = typing && !check && sm2_console_is_terminal();
        level = sm2_log_level_from_name(sm2_cfg_get(cfg, "general", "log", typing ? "warn" : "info"));
    }
    if (level < 0) { fprintf(stderr, "synthmodem2: [general] log: use error, warn, info, debug or trace\n"); goto done; }
    if (quiet) level = SM_LOG_ERROR;
    level += verbose;
    if (level > SM_LOG_TRACE) level = SM_LOG_TRACE;
    sm2_log_init(level);

    if (dashboard && !sm2_cfg_get(cfg, "dashboard", "listen", NULL))   /* bare --dashboard */
        sm2_cfg_set(cfg, "dashboard", "listen", "127.0.0.1:8080");

    pb = sm2_phonebook_new(cfg, err, sizeof err);
    if (!pb) { fprintf(stderr, "synthmodem2: %s\n", err); goto done; }

    if (check) {
        for (i = 0; i < sm2_cfg_nsections(cfg); i++) {
            const char *sec = sm2_cfg_section(cfg, i);
            if (!strncmp(sec, "listen ", 7)) printf("listener %s: %s calls %s\n", sec + 7,
                sm2_cfg_get(cfg, sec, "address", "?"), sm2_cfg_get(cfg, sec, "target", "?"));
            else if (!strncmp(sec, "hunt ", 5)) printf("hunt group %s: %s\n", sec + 5, sm2_cfg_get(cfg, sec, "ports", ""));
            else if (!strcmp(sec, "sip"))
                printf("SIP on %s (UDP) rings %s\n", sm2_cfg_get(cfg, sec, "listen", "5060"),
                       sm2_cfg_get(cfg, sec, "target", "")[0] ? sm2_cfg_get(cfg, sec, "target", "") : "the number dialled");
            else if (!strncmp(sec, "sip account ", 12))
                printf("SIP account %s: %s at %s%s\n", sec + 12, sm2_cfg_get(cfg, sec, "user", "(no user)"),
                       sm2_cfg_get(cfg, sec, "server", "?"),
                       sm2_strcaseeq(sm2_cfg_get(cfg, sec, "register", "no"), "yes") ? ", registers" : "");
        }
        printf("speaker: %s, %s\n", sm2_cfg_get(cfg, "speaker", "device", "default"),
               sm2_strcaseeq(sm2_cfg_get(cfg, "speaker", "calls", "ports"), "all") ? "every call" : "each port by ATM");
        if (sm2_cfg_get(cfg, "peer", "listen", "")[0])
            printf("peer lines on %s ring %s\n", sm2_cfg_get(cfg, "peer", "listen", ""),
                   sm2_cfg_get(cfg, "peer", "target", "")[0] ? sm2_cfg_get(cfg, "peer", "target", "") : "the number dialled");
        if (sm2_cfg_get(cfg, "record", "dir", "")[0]) printf("recording calls to %s\n", sm2_cfg_get(cfg, "record", "dir", ""));
        {
            sm2_sec_cfg sc;
            if (sm2_sec_cfg_read(cfg, &sc, err, sizeof err)) { fprintf(stderr, "synthmodem2: %s\n", err); goto done; }
            printf("dialling out: %s\n", sm2_sec_features());
        }
        {
            sm2_impair_cfg ic;
            char line[200];
            if (sm2_impair_read_cfg(cfg, &ic, err, sizeof err)) { fprintf(stderr, "synthmodem2: %s\n", err); goto done; }
            if (sm2_impair_active(&ic)) {
                sm2_impair_describe(&ic, line, sizeof line);
                printf("the line: %s\n", line);
            }
        }
        {
            sm2_ppp_cfg pc;
            int nodes;
            char a[32], g[32], d[32];
            if (sm2_ppp_read_cfg(cfg, &pc, &nodes, err, sizeof err)) { fprintf(stderr, "synthmodem2: %s\n", err); goto done; }
            sm2_ip_text(pc.net.client, a, sizeof a);
            sm2_ip_text(pc.net.gateway, g, sizeof g);
            sm2_ip_text(pc.net.dns, d, sizeof d);
            for (i = 0; i < sm2_cfg_nsections(cfg); i++)
                if (!strcmp(sm2_cfg_section(cfg, i), "service ppp"))
                    printf("dial-up networking: %d at once, callers are %s, gateway %s%s, DNS %s%s%s\n", nodes, a, g,
                           pc.net.localhost ? " (this machine)" : "", d, pc.net.internet ? ", internet" : ", no internet",
                           pc.pap ? ", PAP login" : "");
        }
    } else {
        g_loop = sm2_loop_new(fast);
        x = sm2_exchange_new(g_loop, pb, cfg, err, sizeof err);
        if (!x) { fprintf(stderr, "synthmodem2: %s\n", err); goto done; }
        speaker = sm2_speaker_new(x, cfg, fast, err, sizeof err);
        if (!speaker && err[0]) { fprintf(stderr, "synthmodem2: %s\n", err); goto done; }
        sm2_exchange_set_speaker(x, speaker);
        recorder = sm2_recorder_new(x, cfg, err, sizeof err);
        if (!recorder && err[0]) { fprintf(stderr, "synthmodem2: %s\n", err); goto done; }
    }

    for (i = 0; i < sm2_cfg_nsections(cfg); i++) {
        const char *sec = sm2_cfg_section(cfg, i), *dte;
        int stdio;
        if (!is_port_section(sec)) continue;
        dte = sm2_cfg_get(cfg, sec, "dte", "stdio");
        stdio = sm2_strcaseeq(dte, "stdio");
        if (stdio && console_used) {
            fprintf(stderr, "synthmodem2: [%s]: only one port can use the console\n", sec);
            goto done;
        }
        console_used |= stdio;
        if (nports == MAX_PORTS) { fprintf(stderr, "synthmodem2: too many ports\n"); goto done; }
        if (check) { printf("port %s: dte %s\n", sec + 5, dte); nports++; continue; }
        ports[nports] = sm2_port_new(x, sec + 5, cfg, sec, err, sizeof err);
        if (!ports[nports]) { fprintf(stderr, "synthmodem2: %s\n", err); goto done; }
        nports++;
        if (stdio) {
            console = sm2_dte_stdio_new(g_loop, ports[nports - 1]);
            if (!console) goto done;
        } else {
            dtes[nports - 1] = sm2_dte_open(g_loop, ports[nports - 1], dte, cfg, sec, err, sizeof err);
            if (!dtes[nports - 1]) { fprintf(stderr, "synthmodem2: [%s] %s\n", sec, err); goto done; }
        }
    }

    for (i = 0; i < sm2_cfg_nsections(cfg); i++) {
        const char *sec = sm2_cfg_section(cfg, i);
        if (strncmp(sec, "sound ", 6) || !sec[6]) continue;
        if (nsounds == MAX_PORTS) { fprintf(stderr, "synthmodem2: too many sound lines\n"); goto done; }
        if (check) {
            printf("sound line %s: %s out, %s in, calls from it go to %s\n", sec + 6,
                   sm2_cfg_get(cfg, sec, "playback", "default"), sm2_cfg_get(cfg, sec, "capture", "default"),
                   sm2_cfg_get(cfg, sec, "target", "")[0] ? sm2_cfg_get(cfg, sec, "target", "") : "the digits dialled");
            nsounds++;
            continue;
        }
        sounds[nsounds] = sm2_sound_new(x, sec + 6, cfg, sec, err, sizeof err);
        if (!sounds[nsounds]) { fprintf(stderr, "synthmodem2: %s\n", err); goto done; }
        nsounds++;
    }

    if (check) {
        char url[300];
        int pw;
        for (i = 0; i < sm2_cfg_nsections(cfg); i++)
            if (sm2_strcaseeq(sm2_cfg_section(cfg, i), "dashboard")) {
                if (sm2_dash_check(cfg, url, sizeof url, &pw, err, sizeof err)) {
                    fprintf(stderr, "synthmodem2: %s\n", err);
                    goto done;
                }
                printf("dashboard: %s%s\n", url, pw ? " (password)" : "");
                break;
            }
        printf("phonebook: %d entr%s\n", sm2_phonebook_size(pb), sm2_phonebook_size(pb) == 1 ? "y" : "ies");
        printf("configuration OK\n");
        rc = 0;
        goto done;
    }

    dash = sm2_dash_new(x, cfg, err, sizeof err);
    if (!dash && err[0]) { fprintf(stderr, "synthmodem2: %s\n", err); goto done; }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    LOGI("server", "synthmodem2 %s, %d port%s, %d phonebook entr%s", SM2_VERSION, nports,
         nports == 1 ? "" : "s", sm2_phonebook_size(pb), sm2_phonebook_size(pb) == 1 ? "y" : "ies");
    for (i = 0; i < nports; i++) sm2_port_init(ports[i]);
    sm2_loop_run(g_loop);
    LOGI("server", "stopping");
    rc = 0;

done:
    sm2_dash_free(dash);
    sm2_dte_stdio_free(console);
    for (i = 0; i < MAX_PORTS; i++) sm2_dte_free(dtes[i]);
    if (!check) for (i = 0; i < nports; i++) sm2_port_free(ports[i]);
    if (!check) for (i = 0; i < nsounds; i++) sm2_sound_free(sounds[i]);
    sm2_exchange_free(x);      /* the last calls' taps go here, so the speaker and recorder after */
    sm2_speaker_free(speaker);
    sm2_recorder_free(recorder);
    sm2_loop_free(g_loop);
    sm2_phonebook_free(pb);
    sm2_cfg_free(cfg);
    sm2_cfg_free(cli);
    sm2_plat_done();
    return rc;
}
