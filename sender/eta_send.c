/* ETA's eta-send inside baed: its main.c, unchanged, from the eta-sender submodule, with BAE around it.
 * The source behind --driver is the BAE device (source_bae.c). eta_send_main runs on a thread and returns where
 * eta-send would exit; eta_send_stop() ends it; no signal handlers. Its saved settings sit beside the DEVICE_ID file.
 * SPDX-License-Identifier: MPL-2.0 */
#include "source_drv.h"
#include <setjmp.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "player.h"   /* BAE has no file player: these stand in for ETA's */

#define ETA_SEND_HOST 1
#define HOST "the Mac"
#define RATE_HINT "play another rate to BAE"
#define Sleep(ms) nanosleep(&(struct timespec){ (ms) / 1000, (long)((ms) % 1000) * 1000000 }, NULL)
void bae_sender_name(char *out, size_t cap);
bool bae_src_heard(void);
#define host_name bae_sender_name   /* "BAE on <Computer Name>", told apart from the Mac's ETA */
#define host_heard bae_src_heard    /* judged before the effects and DSD: DSD is never all zero bytes, even for silence */
static const char *host_state_dir(void);

static jmp_buf quit_to;
static int quit_code;
_Noreturn static void leave(int code) { quit_code = code; longjmp(quit_to, 1); }
#define exit(code) leave(code)
#define signal(sig, handler) ((void)(handler))
#define main eta_send_run
#include "../eta-sender/linux/eta-send/main.c"
#undef main
#undef signal
#undef exit

static const char *host_state_dir(void)
{
    static char d[1024];
    const char *f = cfg.device_id_file ? cfg.device_id_file : "./x", *sl = strrchr(f, '/');
    snprintf(d, sizeof d, "%.*s", sl ? (int)(sl - f) : 1, sl ? f : ".");
    return d;
}

/* for BAE's output upsampling (source_bae.c): the rate on the wire, and whether the
 * receiver's DAC takes a rate (false until its CAPS arrive). */
uint32_t eta_send_rate(void) { return cfg.rate; }
bool eta_send_rate_ok(uint32_t rate) { return s.caps.n && eta_choose_wire(ETA_PHYS_F32, rate, &s.caps) != 0; }
/* `dsd` (0 auto, 1 native, 2 DoP), for BAE's DSD output. */
int eta_send_dsd(void) { return cfg.dsd; }
/* the receiver's whole format list (its last CAPS), for BAE's DSD and DoP choices. */
uint32_t eta_send_caps(eta_cap_entry *out, uint32_t max)
{
    uint32_t n = s.caps.n < max ? s.caps.n : max;
    memcpy(out, s.caps.e, n * sizeof *out);
    return n;
}
/* the rates the receiver's DAC takes for BAE's float audio, lowest first (none before CAPS). */
uint32_t eta_send_dac_rates(uint32_t *out, uint32_t max)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < s.caps.n; i++) {
        uint32_t r = s.caps.e[i].rate, k = 0;
        if (!eta_choose_wire(ETA_PHYS_F32, r, &s.caps)) continue;
        while (k < n && out[k] < r) k++;
        if (k < n && out[k] == r) continue;
        if (n == max) continue;
        memmove(out + k + 1, out + k, (n - k) * sizeof *out);
        out[k] = r;
        n++;
    }
    return n;
}

/* Asks the running sender to close its stream and return. */
void eta_send_stop(void) { stop = 1; }

int eta_send_main(int argc, char **argv)
{
    memset(&s, 0, sizeof s);   /* run again after a quit, from a clean state */
    memset(g, 0, sizeof g); ng = 1;
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = 1; cfg.cycle_us = ETA_CYCLE_US;
    stop = 0;
    optind = 1; optreset = 1;
    if (setjmp(quit_to)) { if (s.net.fd > 0) close(s.net.fd); return quit_code; }
    return eta_send_run(argc, argv);
}
