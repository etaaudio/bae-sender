/* ETA's eta-send inside baed: its main.c, unchanged, from the eta-sender submodule, with BAE around it.
 * The source behind --driver is the BAE device (source_bae.c). eta_send_main runs on a thread and returns where
 * eta-send would exit; eta_send_stop() ends it; no signal handlers. Its saved settings sit beside the DEVICE_ID file.
 * SPDX-License-Identifier: MPL-2.0 */
#include "source_drv.h"
#include <poll.h>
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
volatile bool eta_dec_queue = true;   /* nor its decoder (eta_decode.c), which holds the Album Queue setting: at its default, never used */

#define ETA_SEND_HOST 1
#define HOST "the Mac"
#define RATE_HINT "play another rate to BAE"
#define Sleep(ms) nanosleep(&(struct timespec){ (ms) / 1000, (long)((ms) % 1000) * 1000000 }, NULL)
void bae_sender_name(char *out, size_t cap);
bool bae_src_heard(void);
void bae_src_hush(bool on);
#define host_name bae_sender_name   /* "BAE on <Computer Name>", told apart from the Mac's ETA */
#define host_heard bae_src_heard    /* judged before the effects and DSD: DSD is never all zero bytes, even for silence */
static const char *host_state_dir(void);
/* An update of the receiver runs beside ETA's code: it sees every packet first, and no sound opens a stream meanwhile. */
#include "net_tx.h"
#include "update.h"
static int host_recv(net_tx *n, uint8_t *buf, size_t cap, net_addr *src);
static drv_format host_format(void) { drv_format f = drv_get_format(); if (bae_updating()) f.running = false; return f; }

static jmp_buf quit_to;
static int quit_code;
_Noreturn static void leave(int code) { quit_code = code; longjmp(quit_to, 1); }
#define exit(code) leave(code)
#define signal(sig, handler) ((void)(handler))
#define net_tx_recv host_recv
#define drv_get_format host_format
#define main eta_send_run
#include "../eta-sender/linux/eta-send/main.c"
#undef main
#undef drv_get_format
#undef net_tx_recv
#undef signal
#undef exit

static const char *host_state_dir(void)
{
    static char d[1024];
    const char *f = cfg.device_id_file ? cfg.device_id_file : "./x", *sl = strrchr(f, '/');
    snprintf(d, sizeof d, "%.*s", sl ? (int)(sl - f) : 1, sl ? f : ".");
    return d;
}

/* ---- updating the receiver (update.c) ---- */

static bae_rx rx;            /* the first receiver, as of its last CAPS */
static bool kept, was_off;   /* s.no_switch while an update runs, and what it was */
static bool caps_new;        /* a CAPS main.c is only now looking at: is it from our receiver? Asked at the next call */

static void see_caps(const uint8_t *b, int len)
{
    eta_ctrl_hdr h;
    eta_tlv_index t;
    if (eta_ctrl_hdr_read(b, (size_t)len, &h) || h.type != ETA_T_CAPS || eta_tlv_index_build(b, (size_t)len, &t) < 0) return;
    if (!t.v[ETA_TAG_DEVICE_ID] || t.n[ETA_TAG_DEVICE_ID] != ETA_DEVID_LEN) return;
    bool other = g[0].paired && g[0].have_peer_id && memcmp(g[0].peer_id, t.v[ETA_TAG_DEVICE_ID], ETA_DEVID_LEN);
    if (other) return;
    memset(&rx, 0, sizeof rx);
    memcpy(rx.id, t.v[ETA_TAG_DEVICE_ID], ETA_DEVID_LEN);
    if (t.v[ETA_TAG_SYSTEM] && eta_system_parse(t.v[ETA_TAG_SYSTEM], t.n[ETA_TAG_SYSTEM], rx.system, rx.version)) rx.system[0] = rx.version[0] = 0;
    rx.dac = t.v[ETA_TAG_FORMATS] && t.n[ETA_TAG_FORMATS] >= 5;
    rx.epoch = h.epoch;
    caps_new = true;
}

static void update_tick(uint64_t now)
{
    static uint64_t next;
    static uint8_t b[ETA_MAX_PACKET];
    member *m = &g[0];
    bool same = m->paired && m->have_peer_id && !memcmp(m->peer_id, rx.id, ETA_DEVID_LEN);
    bool again = caps_new && same && !bae_update_caps(&rx);
    if (caps_new || now >= next) {
        bae_rx r = same ? rx : (bae_rx){ 0 };
        r.ready = same && m->st != DISCOVERING && m->st != FAULT;
        r.group = ng > 1;
        r.room = m->caps_max_packet < s.net.max_packet ? m->caps_max_packet : s.net.max_packet;
        r.buffer_us = !s.streaming ? 0 : m->buffer_us ? m->buffer_us : 50000;
        bae_update_seen(&r);
        next = now + 100 * MS;
    }
    caps_new = again;
    /* restarted since its last CAPS: main.c doesn't always ask again, and only a CAPS says which version runs now */
    static uint64_t ask;
    if (same && m->have_peer_epoch && m->peer_epoch != rx.epoch && now >= ask) { send_hello(&m->peer); ask = now + 1000 * MS; }
    bae_src_hush(bae_updating());
    /* another receiver mustn't take its place while it restarts. Status shows that as "off" for the minute */
    if (!bae_updating()) {
        if (kept) { s.no_switch = was_off; s.lost_at = 0; s.lost_rounds = 0; kept = false; }
        return;
    }
    if (!kept) { was_off = s.no_switch; s.no_switch = kept = true; }
    if (bae_update_fading(now)) return;
    if (s.streaming) { s.drv_playing = false; s.drv_check_at = now + 100 * MS; stop_group(now, true); }
    size_t n = bae_update_next(now, s.epoch, same ? m->peer_id : (const uint8_t[ETA_DEVID_LEN]){ 0 }, b, sizeof b);
    if (n) net_tx_send(&s.net, &m->peer, b, n);
}

static int host_recv(net_tx *n, uint8_t *buf, size_t cap, net_addr *src)
{
    uint64_t now = mono(), until = now + 15 * MS;
    if (caps_new) update_tick(now);
    for (;;) {
        int r = net_tx_recv(n, buf, cap, src);
        if (r < 0) return r;
        if (r == 0) {
            now = mono();
            update_tick(now);
            /* without a stream main.c sleeps 20 ms at a time: one piece of the file for each would take an hour */
            if (!bae_updating() || s.streaming || now >= until || stop) return 0;
            struct pollfd p = { n->fd, POLLIN, 0 };
            if (poll(&p, 1, 5) < 0 || (p.revents & ~POLLIN)) return 0;
            continue;
        }
        eta_ctrl_hdr h;
        eta_tlv_index t;
        if (r < 4 || buf[0] != ETA_MAGIC0 || buf[1] != ETA_MAGIC1) return r;
        if (buf[3] == ETA_T_CAPS) see_caps(buf, r);
        if (buf[3] != ETA_T_UPDATE_STATE) return r;
        if (g[0].paired && net_addr_same(src, &g[0].peer) && !eta_ctrl_hdr_read(buf, (size_t)r, &h) && eta_tlv_index_build(buf, (size_t)r, &t) >= 0)
            bae_update_answer(g[0].peer_id, &t, mono());
    }
}

/* for BAE's output upsampling (source_bae.c): the rate on the wire, and whether the
 * receiver's DAC takes a rate (false until its CAPS arrive). */
uint32_t eta_send_rate(void) { return cfg.rate; }
bool eta_send_rate_ok(uint32_t rate) { return s.caps.n && eta_choose_wire(ETA_PHYS_F32, rate, &s.caps) != 0; }
/* `dsd` (0 auto, 1 native, 2 DoP, 3 PCM), for BAE's DSD output. */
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
    memset(&rx, 0, sizeof rx); caps_new = kept = false;
    bae_update_seen(&rx);
    if (setjmp(quit_to)) { bae_update_seen(&(bae_rx){ 0 }); if (s.net.fd > 0) close(s.net.fd); return quit_code; }
    return eta_send_run(argc, argv);
}
