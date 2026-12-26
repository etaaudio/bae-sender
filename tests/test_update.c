/* An update file from baed's sender to a pretend receiver that keeps SPEC 7.5's rules: sender/eta_send.c, update.c and ETA's
 * code themselves, over a socket pair that loses and repeats packets. Nothing leaves the Mac. SPDX-License-Identifier: MPL-2.0 */
#include "net_tx.h"
#include "sender.h"
#include "sha-256.h"
#include "update.h"
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

enum { LEN = 3000000 };
enum { GOOD, LOSSY, REVERTS, NO_DAC, REFUSES, DIES, LINK_GONE };
static int pair[2], how;
static _Atomic bool quit_rx;
static _Atomic int opens, plays, was_playing;
static uint8_t file[ETA_UPD_HDR + LEN], got[LEN];
static struct { uint16_t epoch; char ver[32]; bool on, playing, begun, dac; uint32_t place; uint64_t back; int pieces, keeps; } R;

bool net_wifi(const char *i) { (void)i; return false; }
int net_udp_open(net_tx *n, const char *i)
{
    if (!strcmp(i, "gone0")) return -1;
    n->fd = dup(pair[0]); n->mtu = 1500; n->max_packet = 1452;
    return 0;
}
void net_udp_close(net_tx *n) { close(n->fd); n->fd = -1; }
int net_list(net_if *out, int cap) { (void)out; (void)cap; return 0; }
int net_udp_send(net_tx *n, const net_addr *d, const void *b, size_t len) { (void)d; return send(n->fd, b, len, 0) < 0 ? 0 : (int)len; }
int net_udp_recv(net_tx *n, uint8_t *b, size_t cap, net_addr *src)
{
    ssize_t r = recv(n->fd, b, cap, MSG_DONTWAIT);
    src->ip6[0] = 0xfe; src->ip6[1] = 0x80; src->ip6[15] = 7; src->scope = 1; src->port = NET_UDP_PORT;
    return r < 0 ? 0 : (int)r;
}

static uint64_t now_ms(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000; }
static bool lost(void) { return how == LOSSY && random() % 100 < 5; }
static void out(uint8_t *b) { int n = eta_ctrl_finish(b); for (int k = 0; k < (how == LOSSY && random() % 100 < 5 ? 2 : 1); k++) if (!lost()) send(pair[1], b, (size_t)n, 0); }
#define TLV(t, x, n) eta_ctrl_add_tlv(b, sizeof b, t, x, n)
static void state(uint8_t st, uint8_t why)
{
    uint8_t b[64], r[2] = { st, why }, p[4];
    eta_ctrl_begin(b, sizeof b, ETA_T_UPDATE_STATE, R.epoch);
    TLV(ETA_TAG_UPDATE_RESULT, r, 2);
    eta_put32(p, R.place);
    if (st == ETA_UPD_RECEIVING) TLV(ETA_TAG_UPDATE_PLACE, p, 4);
    out(b);
}
static void caps_status(bool caps)
{
    uint8_t b[600], v = ETA_VERSION, st = R.playing ? ETA_ST_STREAMING : ETA_ST_IDLE, id[ETA_DEVID_LEN], f[5] = { ETA_FMT_S32_LE }, p[2], run = R.playing, z[24] = { 0 };
    char sys[64];
    memset(id, 0xb1, sizeof id);
    eta_put32(f + 1, 48000);
    eta_ctrl_begin(b, sizeof b, caps ? ETA_T_CAPS : ETA_T_STATUS, R.epoch);
    TLV(ETA_TAG_STATE, &st, 1);
    if (caps) {
        eta_put16(p, 1452);
        TLV(ETA_TAG_VERSIONS, &v, 1); TLV(ETA_TAG_NAME, "Beta-OS", 7); TLV(ETA_TAG_FORMATS, f, R.dac ? 5 : 0); TLV(ETA_TAG_MAX_PACKET, p, 2);
        TLV(ETA_TAG_DEVICE_ID, id, sizeof id); TLV(ETA_TAG_SYSTEM, sys, (uint8_t)snprintf(sys, sizeof sys, "beta-os %s", R.ver));
    } else {
        eta_put16(p, 1);
        TLV(ETA_TAG_OUTPUT_RUNNING, &run, 1);
        if (R.playing) { TLV(ETA_TAG_PLAYED_POS, z, 8); TLV(ETA_TAG_COUNTERS, z, 24); TLV(ETA_TAG_OUTPUT_DELAY, z, 4); TLV(ETA_TAG_RING_LEVEL, z, 4); }
    }
    out(b);
}
static void restart(const char *v, bool dac) { snprintf(R.ver, sizeof R.ver, "%s", v); R.dac = dac; R.on = R.begun = R.playing = false; R.epoch += 7; R.back = now_ms() + 1500; }

static void *receiver(void *arg)
{
    (void)arg;
    uint64_t next = 0;
    while (!atomic_load(&quit_rx)) {
        uint8_t in[2048], b[64], d[1400];
        ssize_t len = recv(pair[1], in, sizeof in, 0);   /* 20 ms at most */
        uint64_t t = now_ms();
        if (!R.on && R.back && t >= R.back) R.on = true;
        if (R.on && t >= next) { caps_status(false); next = t + 50; }
        eta_ctrl_hdr h;
        eta_tlv_index x;
        if (len < 4 || !R.on || lost()) continue;
        if (in[3] == ETA_T_AUDIO) { atomic_fetch_add(&plays, 1); assert(!R.begun); continue; }
        if (eta_ctrl_hdr_read(in, (size_t)len, &h) || eta_tlv_index_build(in, (size_t)len, &x) < 0) continue;
        if (h.type == ETA_T_HELLO) caps_status(true);
        if (h.type == ETA_T_CLOSE) { R.playing = false; caps_status(false); }
        if (h.type == ETA_T_OPEN || h.type == ETA_T_PROBE) {
            uint8_t tag = h.type == ETA_T_OPEN ? ETA_TAG_GENERATION : ETA_TAG_PROBE_SIZE;
            if (h.type == ETA_T_OPEN) { assert(!R.begun); R.playing = true; atomic_fetch_add(&opens, 1); }   /* no music may open during an update */
            eta_ctrl_begin(b, sizeof b, h.type == ETA_T_OPEN ? ETA_T_OPEN_OK : ETA_T_PROBE_OK, R.epoch);
            TLV(tag, x.v[tag], 2);
            out(b);
        }
        if (h.type != ETA_T_UPDATE) continue;
        switch (x.v[ETA_TAG_UPDATE_STEP][0]) {
        case ETA_UPD_BEGIN:
            if (R.playing) { atomic_store(&was_playing, 1); state(ETA_UPD_REFUSED, ETA_UPD_EBUSY); break; }
            assert(x.n[ETA_TAG_UPDATE_HEADER] == ETA_UPD_HDR && !memcmp(x.v[ETA_TAG_UPDATE_HEADER], file, ETA_UPD_HDR));
            if (how == REFUSES) { state(ETA_UPD_REFUSED, ETA_UPD_EKEY); break; }
            R.begun = true;
            state(ETA_UPD_RECEIVING, 0);
            break;
        case ETA_UPD_PIECE: {
            int n = eta_tlv_join(in, (size_t)len, ETA_TAG_UPDATE_DATA, d, sizeof d);
            if (how == LINK_GONE && ++R.pieces == 500) { R.on = false; R.back = t + 1500; break; }
            if (how == DIES && ++R.pieces == 500) { R.on = false; R.back = 0; break; }
            if (n > 0 && eta_get32(x.v[ETA_TAG_UPDATE_PLACE]) == R.place && R.place + (uint32_t)n <= LEN) { memcpy(got + R.place, d, (size_t)n); R.place += (uint32_t)n; }
            state(ETA_UPD_RECEIVING, 0);
            break;
        }
        case ETA_UPD_END:
            assert(R.place == LEN);
            state(ETA_UPD_WRITTEN, 0);
            restart(how == REVERTS ? "1.2.0" : "1.3.0-beta.1", how != NO_DAC);
            break;
        case ETA_UPD_KEEP:
            assert(!strcmp(R.ver, "1.3.0-beta.1") && R.dac);
            R.keeps++;
            state(ETA_UPD_KEPT, 0);
        }
    }
    return NULL;
}

static bool shows(const char *what, int seconds)
{
    static char j[16384];
    for (int i = 0; i < seconds * 50; i++) {
        bae_sender_status(j, sizeof j);
        if (strstr(j, what)) return true;
        usleep(20000);
    }
    fprintf(stderr, "case %d: no %s in %s\n", how, what, j);
    return false;
}
static _Atomic bool quit_app;
static bae_shm *shm;
static void *app(void *arg)   /* a tone into BAE, all the time */
{
    (void)arg;
    static float x[2 * 480];
    for (int i = 0; i < 2 * 480; i++) x[i] = i / 2 % 48 < 24 ? 0.1f : -0.1f;
    while (!atomic_load(&quit_app)) { bae_ring_write(&shm->ring, x, 480); usleep(10000); }
    return NULL;
}
static const char *give(eta_update *what, size_t n) { uint8_t *f = malloc(n); memcpy(f, file, n); return bae_update_start(f, n, what); }

int main(int argc, char **argv)
{
    how = argc > 1 ? atoi(argv[1]) : GOOD;   /* one case each, side by side */
    char dir[] = "/tmp/bae-test-update.XXXXXX", id[64], f[80];
    assert(mkdtemp(dir));
    snprintf(id, sizeof id, "%s/device_id", dir);
    for (int i = 0; i < LEN; i++) file[ETA_UPD_HDR + i] = (uint8_t)random();
    eta_update u = { .system = "beta-os", .board = "rpi", .version = "1.3.0-beta.1", .length = LEN }, w;
    calc_sha_256(u.sha256, file + ETA_UPD_HDR, LEN);
    assert(!eta_update_write(file, &u));
    assert(!socketpair(AF_UNIX, SOCK_DGRAM, 0, pair));
    int big = 1 << 20;
    for (int i = 0; i < 2; i++) { setsockopt(pair[i], SOL_SOCKET, SO_SNDBUF, &big, sizeof big); setsockopt(pair[i], SOL_SOCKET, SO_RCVBUF, &big, sizeof big); }
    setsockopt(pair[1], SOL_SOCKET, SO_RCVTIMEO, &(struct timeval){ 0, 20000 }, sizeof(struct timeval));
    fcntl(pair[0], F_SETFL, O_NONBLOCK);
    R.epoch = 5; R.on = R.dac = true; strcpy(R.ver, "1.2.0");

    shm = calloc(1, sizeof *shm);
    bae_ring_resync(&shm->ring);
    atomic_store(&shm->rate, 48000);
    atomic_store(&shm->running, 1);
    bae_src_init(shm, bae_io_create(1024));
    bae_sender_mode(0);
    assert(!strcmp(give(NULL, sizeof file), "No receiver is connected."));
    pthread_t rt, at;
    pthread_create(&rt, NULL, receiver, NULL);
    pthread_create(&at, NULL, app, NULL);
    assert(!bae_sender_start("lo0", id));
    assert(shows("\"rx_system\":\"beta-os\",\"rx_version\":\"1.2.0\",\"update\":null}", 10) && shows("\"state\":\"STREAMING\"", 10));
    assert(give(&w, 100) && give(&w, sizeof file - 1) && !bae_updating());   /* not whole */
    assert(!give(&w, sizeof file) && !strcmp(w.version, "1.3.0-beta.1") && !bae_updating());   /* only asked */
    assert(!give(NULL, sizeof file) && bae_updating());
    assert(!strcmp(give(NULL, sizeof file), "An update is already running."));
    assert(shows("\"auto_switch\":false", 2));   /* no other receiver in its place */
    if (how == LINK_GONE) {   /* the sender starts again meanwhile: the update goes on */
        usleep(300000);
        bae_sender_stop();
        assert(bae_updating() && !bae_sender_start("lo0", id));
    }
    const char *end = how == REVERTS ? "went back to the old one" : how == REFUSES ? "isn't signed by ETA Audio" : how == DIES ? "stopped answering" : "\"state\":\"done\"";
    if (how == NO_DAC) { sleep(6); assert(bae_updating() && !R.keeps); }   /* no "keep" for a version that finds no DAC */
    else {
        assert(shows(end, 60) && !bae_updating());
        if (how == GOOD || how == LOSSY || how == LINK_GONE) assert(!memcmp(got, file + ETA_UPD_HDR, LEN) && R.keeps && shows("\"rx_version\":\"1.3.0-beta.1\"", 3));
        assert(shows("\"auto_switch\":true", 3));
        if (how != DIES) { R.begun = false; int n = atomic_load(&opens); for (int i = 0; i < 200 && atomic_load(&opens) == n; i++) usleep(20000); assert(atomic_load(&opens) > n); }   /* the music comes back */
    }
    bae_sender_stop();
    atomic_store(&quit_rx, true); atomic_store(&quit_app, true);
    pthread_join(rt, NULL); pthread_join(at, NULL);
    const char *saved[] = { "device_id", "known", "sender_mode", "cycle_us", "group", "auto_switch", "on_wifi" };
    for (size_t i = 0; i < sizeof saved / sizeof *saved; i++) { snprintf(f, sizeof f, "%s/%s", dir, saved[i]); unlink(f); }
    assert(!rmdir(dir));
    printf("test_update %d: ok\n", how);
    return 0;
}
