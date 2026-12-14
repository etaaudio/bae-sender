/* eta-send: Linux test sender (design item 32). SPDX-License-Identifier: MIT
 *
 * eta-bae: copied from ETA 0.3.0 (etaaudio/ETA e78fcd0, linux/eta-send/main.c) to run inside BAE Player
 * as BAE's own ETA sender. Changes, each marked "eta-bae:": the Mac counts as a driver host (the
 * driver is the BAE device, source_bae.c); main is eta_send_main, run on a thread; quitting returns
 * to BAE Player instead of exiting; no signal handlers (the app owns them); eta_send_stop().
 *
 * Plays the Mac's part so eta-rx can be built and tested on Linux alone:
 * the SPEC 12.1 state machine, the 500 µs cycle, and the clock loop, on a
 * local timeline instead of the plug-in's. One thread: each cycle sends its
 * audio, then drains control packets and runs timers.
 *
 * ponytail: pairing lives in memory only (a test tool restarts fresh), and an
 * error a real sender would recover from by choosing again exits instead.
 * DSD and DoP sources come with M6. */
#include "net_tx.h"
#include "eta_clock.h"
#include "eta_proto.h"
#include "eta_testsignal.h"
#include "eta_timeline.h"
#include "eta_tuning.h"
#include "eta_format.h"
#include <errno.h>
#include <getopt.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32   /* windows/: Winsock UDP, waitable timers, WASAPI loopback */
#include "win_plat.h"
#include "source_wasapi.h"
#include "source_drv.h"
void net_win_list_interfaces(void);
#else
#include "eta_conf.h"
#include <sched.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef __linux__   /* the ETA loopback card (snd-aloop) behind --driver */
#include "../../windows/source_drv.h"
#include <time.h>
#define Sleep(ms) nanosleep(&(struct timespec){ (ms) / 1000, (long)((ms) % 1000) * 1000000 }, NULL)
#define HOST "Linux"
#define RATE_HINT "play another rate to the eta device"
#elif defined(__APPLE__)   /* eta-bae: the BAE device behind --driver (source_bae.c) */
#include "source_drv.h"
#include <setjmp.h>
#define Sleep(ms) nanosleep(&(struct timespec){ (ms) / 1000, (long)((ms) % 1000) * 1000000 }, NULL)
#define HOST "the Mac"
#define RATE_HINT "play another rate to BAE"
#else
#define HOST "Windows"
#define RATE_HINT "choose another format for ETA in Sound settings"
#endif
#if defined(_WIN32) || defined(__linux__) || defined(__APPLE__)   /* eta-bae: the Mac too */
#define HAVE_DRV 1
#include "player.h"   /* the file player and the status socket: Linux and Windows */
#include "status.h"
#else
#define HAVE_DRV 0
#endif
#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/thread_policy.h>
#endif

#define MS 1000000ull
enum st { DISCOVERING, READY, PROBING, OPENING, STREAMING, CLOSING, FAULT };
static const char *const stname[] = { "DISCOVERING", "READY", "PROBING", "OPENING", "STREAMING", "CLOSING", "FAULT" };

static struct {
    const char *iface, *file;
    eta_format fmt;
    uint32_t rate, max_packet;   /* max_packet 0 = interface MTU */
    uint32_t cycle_us;           /* --cycle (SPEC 1.6): 250..4000 us, default 500 */
    uint32_t cycle_set;          /* the chosen cycle; cycle_us falls back to 500 for an older receiver */
    double seconds;
    uint64_t seed;
    int binding;                 /* NET_RAW, or NET_UDP with --udp */
    const char *loopback;        /* Windows: capture this output (WASAPI loopback); format/rate from the device and DAC */
    bool driver;                 /* Windows: the ETA speaker driver; format/rate from the device and DAC */
    const char *device_id_file;  /* where our DEVICE_ID lives (SPEC 11.1); NULL = the per-user default */
    const char *status_socket;   /* --status-socket; NULL = status_default_path() */
    bool player_only;            /* --player: no other source; streams only what eta-tui plays */
} cfg = { .seed = 1, .cycle_us = ETA_CYCLE_US, .cycle_set = 0 };

static struct {
    net_tx net;
    FILE *src;
    enum st st;
    uint16_t epoch, gen, next_gen;
    bool paired, have_peer_epoch, pair_ok, finished;
    net_addr peer;
    uint16_t peer_epoch;
    uint8_t my_id[ETA_DEVID_LEN], peer_id[ETA_DEVID_LEN];   /* SPEC 11.1 */
    bool have_peer_id;           /* the receiver sent DEVICE_ID: recognise it by that, not by address */
    bool have_my_id;             /* ours is loaded (not yet on Windows) */
    uint32_t caps_max_packet, max_packet, probe_size;   /* max_packet 0 = not agreed */
    int tries;
    uint64_t timer, next_hello, last_status, next_report, give_up;
    bool status_armed;
    /* stream */
    uint16_t bpf;
    uint32_t ppc, cap_frames, seq;
    uint64_t pos, limit;
    eta_ts ts;
    eta_lap cur, next;
    int64_t cur_ppb, saved_ppb;
    double saved_integral;
    eta_clock clk;
    /* receiver's view, from STATUS */
    uint8_t rstate;
    uint32_t counters[6], underruns_seen;
    /* our counters */
    uint64_t packets, late_cycles, dropped;
    eta_caps caps;               /* the receiver's last CAPS formats */
    uint32_t buffer_ms;          /* the receiver's buffer level, CAPS BUFFER_MS (SPEC 1.4); 0 = 50 */
    bool reformat;               /* driver: Windows switched format; re-open */
    uint64_t retry_at;           /* BUSY: another sender has the receiver; open again after this */
    bool busy_said, drv_playing, fmt_wait;   /* fmt_wait: driver plays a rate the DAC doesn't take */
    uint64_t drv_check_at, drv_idle_since;
    /* switching between senders (SPEC 1.7), driver sources: */
    uint64_t last_sound;         /* when the source last had a non-zero sample (0 = not since it started) */
    uint64_t sound_since;        /* start of the current run of sound (gaps under 300 ms don't break it) */
    uint64_t peek_last;          /* between streams: the source read up to here, listening for sound */
    bool yielded;                /* TAKEN_OVER: no TAKEOVER until our audio starts anew */
    char rx_name[64], dac_name[64], last_error[96];   /* for the status socket */
    bool rx_running;
    uint64_t next_publish;
    /* the file player (player.c): the stream carries its audio, in this decoded format */
    bool playing;
    eta_phys pfmt;
} s;

static volatile sig_atomic_t stop;
static void on_signal(int sig) { (void)sig; stop = 1; }

static uint64_t mono(void)
{
#ifdef _WIN32
    return plat_mono_ns();
#endif
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* Sleep to just before t, then spin: wake-up jitter stays out of the cycle. */
static void wait_until(uint64_t t)
{
#if defined(_WIN32)
    plat_sleep_until(t);   /* high-resolution waitable timer to just before t */
#elif defined(__APPLE__)   /* no clock_nanosleep: relative sleep, same early-wake margin */
    uint64_t now = mono();
    if (t > now + ETA_SEND_EARLY_WAKE_NS) {
        uint64_t d = t - ETA_SEND_EARLY_WAKE_NS - now;
        struct timespec ts = { (time_t)(d / 1000000000ull), (long)(d % 1000000000ull) };
        nanosleep(&ts, NULL);
    }
#else
    if (t > ETA_SEND_EARLY_WAKE_NS) {
        uint64_t w = t - ETA_SEND_EARLY_WAKE_NS;
        struct timespec ts = { (time_t)(w / 1000000000ull), (long)(w % 1000000000ull) };
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL) == EINTR && !stop) {}
    }
#endif
    while (mono() < t) {}
}

/* Best effort: steadier cycles. Without privileges it still runs. */
static void realtime(void)
{
#if defined(_WIN32)
    plat_realtime();
#elif defined(__APPLE__)   /* design: Pacing, step 1: Mach time-constraint policy for the 500 µs cycle */
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
#define TICKS(ns) ((uint32_t)((uint64_t)(ns) * tb.denom / tb.numer))
    thread_time_constraint_policy_data_t p = {
        .period = TICKS(ETA_CYCLE_NS), .computation = TICKS(100000), .constraint = TICKS(400000), .preemptible = 1,
    };
    kern_return_t k = thread_policy_set(mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&p,
                                        THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    if (k != KERN_SUCCESS) fprintf(stderr, "eta-send: warning: no time-constraint policy (%d)\n", k);
#else
    struct sched_param sp = { .sched_priority = 80 };
    if (mlockall(MCL_CURRENT | MCL_FUTURE) || sched_setscheduler(0, SCHED_FIFO, &sp))
        fprintf(stderr, "eta-send: warning: no real-time priority (%s); timing may be jittery\n", strerror(errno));
#endif
}

static void go(enum st n)
{
    if (n != s.st) fprintf(stderr, "eta-send: %s -> %s\n", stname[s.st], stname[n]);
    s.st = n;
}

/* eta-bae: quitting returns to eta_send_main's caller (BAE Player restarts it), never exits the app. */
static jmp_buf quit_to;
static int quit_code;
_Noreturn static void quit(int code, const char *why)
{
    fprintf(stderr, "eta-send: %s\n", why);
    quit_code = code;
    longjmp(quit_to, 1);
}
#define exit(code) quit((code), "exit")

/* ---- control packets out ---- */

static uint8_t cbuf[ETA_MAX_PACKET], abuf[ETA_MAX_PACKET], rbuf[ETA_MAX_PACKET + 64];
#define ADD(tag, p, n) eta_ctrl_add_tlv(cbuf, sizeof cbuf, (tag), (p), (n))

static void send_ctrl(const net_addr *dst)
{
    int r = net_tx_send(&s.net, dst, cbuf, (size_t)eta_ctrl_finish(cbuf));
    if (r < 0) fprintf(stderr, "eta-send: send failed: %s\n", strerror(-r));
}

static void send_hello(const net_addr *dst)
{
    char name[64] = { 0 };
#ifdef _WIN32
    if (plat_hostname(name, sizeof name - 1)) strcpy(name, "eta-send");
#elif defined(__APPLE__)
    void bae_sender_name(char *out, size_t cap);
    bae_sender_name(name, sizeof name);   /* eta-bae: "BAE on <Computer Name>", told apart from the Mac's ETA */
#else
    if (gethostname(name, sizeof name - 1)) strcpy(name, "eta-send");
#endif
    uint8_t v = ETA_VERSION;
    eta_ctrl_begin(cbuf, sizeof cbuf, ETA_T_HELLO, s.epoch);
    ADD(ETA_TAG_VERSIONS, &v, 1);
    ADD(ETA_TAG_NAME, name, (uint8_t)strlen(name));
    if (s.have_my_id) ADD(ETA_TAG_DEVICE_ID, s.my_id, ETA_DEVID_LEN);
    uint8_t host[ETA_DEVID_LEN];
    if (eta_host_id(host) == 0) ADD(ETA_TAG_HOST_ID, host, ETA_DEVID_LEN);   /* ETA revision 1.8: next to ETA on this Mac, BAE pairs by itself */
    send_ctrl(dst);
}

/* SPEC 8.3: a PROBE whose whole packet is exactly probe_size bytes. */
static void send_probe(uint64_t now)
{
    uint8_t v[2], pad[255] = { 0 };
    eta_put16(v, (uint16_t)s.probe_size);
    eta_ctrl_begin(cbuf, sizeof cbuf, ETA_T_PROBE, s.epoch);
    ADD(ETA_TAG_PROBE_SIZE, v, 2);
    uint32_t left = s.probe_size - ETA_CTRL_HDR - 4;
    while (left) {   /* each PAD costs 2 + n bytes; never leave 1, which nothing can fill */
        uint32_t n = left - 2 > 255 ? 255 : left - 2;
        if (left - (n + 2) == 1) n--;
        ADD(ETA_TAG_PAD, pad, (uint8_t)n);
        left -= n + 2;
    }
    send_ctrl(&s.peer);
    s.timer = now + 200 * MS;
}

static void send_open(uint64_t now)
{
    uint8_t g[2], f = (uint8_t)cfg.fmt, r[4], mp[2], ppc = (uint8_t)s.ppc, cy[2];
    eta_put16(g, s.gen); eta_put32(r, cfg.rate); eta_put16(mp, (uint16_t)s.max_packet); eta_put16(cy, (uint16_t)cfg.cycle_us);
    eta_ctrl_begin(cbuf, sizeof cbuf, ETA_T_OPEN, s.epoch);
    ADD(ETA_TAG_GENERATION, g, 2);
    ADD(ETA_TAG_FORMAT, &f, 1);
    ADD(ETA_TAG_RATE, r, 4);
    ADD(ETA_TAG_MAX_PACKET, mp, 2);
    ADD(ETA_TAG_PACKETS_PER_CYCLE, &ppc, 1);
    ADD(ETA_TAG_CYCLE_US, cy, 2);
    if (!s.yielded) ADD(ETA_TAG_TAKEOVER, NULL, 0);   /* new audio wins the receiver (SPEC 1.7) */
    send_ctrl(&s.peer);
    s.timer = now + 200 * MS;
}

static void send_close(uint64_t now)
{
    uint8_t g[2];
    eta_put16(g, s.gen);
    eta_ctrl_begin(cbuf, sizeof cbuf, ETA_T_CLOSE, s.epoch);
    ADD(ETA_TAG_GENERATION, g, 2);
    send_ctrl(&s.peer);
    s.timer = now + 200 * MS;
}

/* ---- stream ---- */

static void start_probe(uint64_t now)
{
    uint32_t sz = s.net.max_packet;   /* interface MTU; minus 48 on the UDP binding (SPEC 2.5) */
    if (cfg.max_packet && cfg.max_packet < sz) sz = cfg.max_packet;
    if (s.caps_max_packet < sz) sz = s.caps_max_packet;
    if (sz > ETA_MAX_PACKET) sz = ETA_MAX_PACKET;
    s.probe_size = sz;
    s.tries = 1;
    go(PROBING);
    send_probe(now);
}

static void start_open(uint64_t now)
{
    uint32_t payload = s.max_packet - ETA_AUDIO_HDR;
    s.ppc = eta_packets_per_cycle(cfg.rate, s.bpf, (uint16_t)payload, cfg.cycle_us);
    s.cap_frames = payload / s.bpf;
    if (s.ppc < 1 || s.ppc > 255) quit(1, "rate too high for this packet size (more than 255 packets per cycle)");
    s.gen = s.next_gen++;
    s.tries = 1;
    go(OPENING);
    send_open(now);
}

static void start_stream(uint64_t now)
{
    s.pos = 0;
    s.seq = 0;
    eta_clock_init(&s.clk, cfg.rate, s.saved_ppb, s.saved_integral);
    eta_clock_set_target(&s.clk, s.buffer_ms ? s.buffer_ms : ETA_TARGET_MS);
    eta_lap_init(&s.cur, now, cfg.rate * ETA_MAC_RING_MS / 1000, cfg.rate, (eta_timebase){ 1, 1 });
    s.cur_ppb = s.clk.ppb;
    s.next = s.cur;
    eta_lap_next(&s.next, s.cur_ppb);
    s.underruns_seen = 0;
    s.busy_said = false;
    s.yielded = false;   /* we hold the receiver again */
    s.next_report = now + 1000 * MS;
    fprintf(stderr, "eta-send: streaming generation %u: %u packets/cycle, max_packet %u\n", s.gen, s.ppc, s.max_packet);
    go(STREAMING);
}

/* Stop the cycle, keeping the clock's offset for the next stream. */
static void stop_stream(uint64_t now, bool close)
{
    eta_clock_save(&s.clk, &s.saved_ppb, &s.saved_integral);
    if (close) {
        s.tries = 1;
        go(CLOSING);
        send_close(now);
    }
}

#if HAVE_DRV
#define SILENCE_RELEASE_NS (5000 * MS)   /* SPEC 11: only digital silence this long: give the receiver back */
#define QUIET_ANEW_NS      (2000 * MS)   /* sound after this much silence is new audio (TAKEOVER again) */
#define TAKEOVER_SOUND_NS  (1500 * MS)   /* take a playing receiver only for this much sound: not a notification ping */

static void heard(uint64_t now)
{
    if (!s.last_sound || now - s.last_sound > 300 * MS) s.sound_since = now;
    s.last_sound = now;
}

#ifdef __APPLE__
/* eta-bae: whether the audio apps played was silent, judged before BAE's effects and DSD: a DSD
 * stream is never all zero bytes, even for silence. p and n are the block drv_read just made. */
bool bae_src_heard(void);
static bool has_sound(const uint8_t *p, size_t n) { (void)p; (void)n; return bae_src_heard(); }
#else
static bool has_sound(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++) if (p[i]) return true;
    return false;
}
#endif

/* Between streams: read what the source played since the last call and note any sound.
 * ponytail: reads (and so drops) it; the stream that opens starts at the source's present anyway. */
static void listen_source(uint64_t now)
{
    static uint8_t buf[4096 * 8];
    if (!s.peek_last || now - s.peek_last > 200 * MS) { s.peek_last = now; return; }
    uint32_t f = (uint32_t)((now - s.peek_last) * cfg.rate / 1000000000ull);
    if (!f) return;
    s.peek_last += (uint64_t)f * 1000000000ull / cfg.rate;
    while (f) {
        uint32_t k = f < 4096 ? f : 4096;
        drv_read(cfg.fmt, buf, k);
        if (has_sound(buf, (size_t)k * s.bpf)) heard(now);
        f -= k;
    }
}
#endif

/* One cycle: frames due by the timeline, split over exactly ppc packets. */
static void send_cycle(uint64_t now)
{
    int64_t ppb = eta_clock_tick(&s.clk, now);
    while (now >= s.next.host) {   /* a new lap takes the current offset */
        s.cur = s.next;
        s.cur_ppb = ppb;
        eta_lap_next(&s.next, s.cur_ppb);
    }
#if HAVE_DRV
    if (cfg.driver) drv_set_ppb(s.cur_ppb);   /* Windows plays at the DAC's pace: the ring level holds */
#endif
    eta_anchor_val a = { s.cur.sample, s.cur.host, s.cur_ppb };
    int64_t due = eta_target_pos(&a, now, cfg.rate, &s.cur.tb) - (int64_t)s.pos;
    if (due < 0) due = 0;
    if (s.limit && due > (int64_t)(s.limit - s.pos)) due = (int64_t)(s.limit - s.pos);
    if (due > UINT32_MAX) due = UINT32_MAX;

    uint32_t n[255];
    eta_split((uint32_t)due, s.ppc, s.cap_frames, n);
    bool eof = false;
    for (uint32_t i = 0; i < s.ppc; i++) {
        uint32_t f = eof ? 0 : n[i];
        if (!f) {
#if HAVE_DRV
        } else if (s.playing) {   /* decoded samples in their own format; the wire's is at least as wide */
            static uint8_t pbuf[ETA_MAX_PACKET];
            uint32_t got = player_read(pbuf, f);
            if (got < f) { f = got; eof = true; }   /* the queue's end or a format change: timers() re-opens or closes */
            if (f && eta_convert(s.pfmt, cfg.fmt, pbuf, abuf + ETA_AUDIO_HDR, f)) f = 0;
#endif
        } else if (s.src) {
            size_t got = fread(abuf + ETA_AUDIO_HDR, s.bpf, f, s.src);
            if (got < f) { f = (uint32_t)got; eof = true; }
#ifdef _WIN32
        } else if (cfg.loopback) {
            loop_read(cfg.fmt, abuf + ETA_AUDIO_HDR, f);
#endif
#if HAVE_DRV
        } else if (cfg.driver) {
            drv_read(cfg.fmt, abuf + ETA_AUDIO_HDR, f);
            if (has_sound(abuf + ETA_AUDIO_HDR, (size_t)f * s.bpf)) heard(now);
#endif
        } else {
            eta_ts_fill(&s.ts, cfg.fmt, s.pos, f, abuf + ETA_AUDIO_HDR);
        }
        eta_audio_hdr h = { s.gen, (uint16_t)f, s.seq++, i == 0 ? ETA_F_CYCLE_START : 0, s.pos };
        eta_audio_hdr_write(abuf, &h);
        int r = net_tx_send(&s.net, &s.peer, abuf, ETA_AUDIO_HDR + (size_t)f * s.bpf);
        if (r < 0) fprintf(stderr, "eta-send: audio send failed: %s\n", strerror(-r));
        s.pos += f;
        s.packets++;
    }
    if ((eof && !s.playing) || (s.limit && s.pos >= s.limit) || stop) {
        s.finished = true;
        stop_stream(now, true);
    }
}

/* ---- control packets in ---- */

/* Last value of each tag; list tags (VERSIONS, FORMATS) joined (SPEC 6.2). */
typedef struct {
    const uint8_t *v[256];
    uint8_t n[256];
    uint8_t list[2][1280];
    size_t nlist[2];
} tlvs;

static int parse(const uint8_t *b, size_t len, tlvs *t)
{
    memset(t->v, 0, sizeof t->v);
    t->nlist[0] = t->nlist[1] = 0;
    size_t off = ETA_CTRL_HDR;
    uint8_t tag, vlen;
    const uint8_t *val;
    int r;
    while ((r = eta_ctrl_next_tlv(b, len, &off, &tag, &val, &vlen)) > 0) {
        t->v[tag] = val;
        t->n[tag] = vlen;
        int li = tag == ETA_TAG_VERSIONS ? 0 : tag == ETA_TAG_FORMATS ? 1 : -1;
        if (li >= 0 && t->nlist[li] + vlen <= sizeof t->list[li]) {
            memcpy(t->list[li] + t->nlist[li], val, vlen);
            t->nlist[li] += vlen;
        }
    }
    return r;
}

/* Present with exactly this length (0 = any length). */
static bool has(const tlvs *t, uint8_t tag, uint8_t len) { return t->v[tag] && (!len || t->n[tag] == len); }

static const char *fmt_name(uint8_t f)
{
    switch (f) {
    case ETA_FMT_S16_LE: return "S16_LE";       case ETA_FMT_S24_3LE: return "S24_3LE";
    case ETA_FMT_S24_LE: return "S24_LE";       case ETA_FMT_S32_LE: return "S32_LE";
    case ETA_FMT_DSD_U32_BE: return "DSD_U32_BE"; case ETA_FMT_DSD_U32_LE: return "DSD_U32_LE";
    default: return "?";
    }
}

/* A changed epoch means the receiver restarted: version and max_packet are void. */
static bool new_epoch(uint16_t epoch)
{
    bool changed = s.have_peer_epoch && epoch != s.peer_epoch;
    s.have_peer_epoch = true;
    s.peer_epoch = epoch;
    if (changed) {
        fprintf(stderr, "eta-send: receiver restarted (new epoch)\n");
        s.max_packet = 0;
    }
    return changed;
}

static void on_caps(const tlvs *t, const net_addr *src, uint16_t epoch, uint64_t now)
{
    if (!memchr(t->list[0], ETA_VERSION, t->nlist[0])) return;
    bool has_id = has(t, ETA_TAG_DEVICE_ID, ETA_DEVID_LEN);
    if (!s.paired) {
        char a[80], hex[48] = "none (1.2: matched by address)";
        s.peer = *src;
        s.paired = true;
        s.have_peer_id = false;
        if (has_id) eta_devid_hex(t->v[ETA_TAG_DEVICE_ID], hex);
        fprintf(stderr, "eta-send: paired with %s \"%.*s\", device %s\n", net_addr_str(src, a, sizeof a),
                t->n[ETA_TAG_NAME], (const char *)t->v[ETA_TAG_NAME], hex);
    }
    if (has_id && !s.have_peer_id) {   /* from pairing, or a 1.2 receiver upgraded at the same address */
        memcpy(s.peer_id, t->v[ETA_TAG_DEVICE_ID], ETA_DEVID_LEN);
        s.have_peer_id = true;
    }
    snprintf(s.rx_name, sizeof s.rx_name, "%.*s", t->n[ETA_TAG_NAME], t->v[ETA_TAG_NAME] ? (const char *)t->v[ETA_TAG_NAME] : "");
    snprintf(s.dac_name, sizeof s.dac_name, "%.*s", t->n[ETA_TAG_DAC_NAME], t->v[ETA_TAG_DAC_NAME] ? (const char *)t->v[ETA_TAG_DAC_NAME] : "");
    s.last_error[0] = 0;
    bool restarted = new_epoch(epoch);
    s.caps_max_packet = eta_get16(t->v[ETA_TAG_MAX_PACKET]);
    s.buffer_ms = t->v[ETA_TAG_BUFFER_MS] && t->n[ETA_TAG_BUFFER_MS] == 2 ? eta_get16(t->v[ETA_TAG_BUFFER_MS]) : ETA_TARGET_MS;
    eta_clock_set_target(&s.clk, s.buffer_ms);   /* SPEC 10.2: aim for the receiver's level */
    s.caps.n = 0;
    for (size_t i = 0; i + 5 <= t->nlist[1] && s.caps.n < ETA_CAPS_MAX; i += 5)
        s.caps.e[s.caps.n++] = (eta_cap_entry){ t->list[1][i], eta_get32(t->list[1] + i + 1) };
    if ((cfg.loopback || cfg.driver) && t->nlist[1] && !s.playing) {   /* the DAC's best format for the device's */
        eta_caps c = s.caps;
#if HAVE_DRV
        eta_phys ph = cfg.driver ? drv_get_format().phys : ETA_PHYS_F32;   /* loopback: a float mix */
#else
        eta_phys ph = ETA_PHYS_F32;
#endif
#if HAVE_DRV
        if (cfg.driver) {   /* the device's format now, not the one at startup */
            drv_format df = drv_get_format();
            if (df.known) cfg.rate = df.rate;
        }
#endif
        eta_format w = eta_choose_wire(ph, cfg.rate, &c);
        s.fmt_wait = !w && cfg.driver;
        if (s.fmt_wait) {   /* driver: Windows may switch format any time; wait for one the DAC takes */
            fprintf(stderr, "eta-send: the DAC doesn't take %u Hz; waiting for " HOST " to play at a rate it lists\n", cfg.rate);
        } else if (!w) {
            fprintf(stderr, "eta-send: the DAC doesn't take %u Hz. Set the Windows output to a rate it lists:", cfg.rate);
            for (uint32_t i = 0; i < c.n; i++) fprintf(stderr, " %s@%u", fmt_name(c.e[i].format), c.e[i].rate);
            quit(1, "");
        } else {
            if (w != cfg.fmt) fprintf(stderr, "eta-send: sending as %s at %u Hz\n", fmt_name((uint8_t)w), cfg.rate);
            cfg.fmt = w;
            s.bpf = eta_bytes_per_frame(w);
        }
    }
    s.pair_ok = false;
    for (size_t i = 0; i + 5 <= t->nlist[1] && !s.fmt_wait; i += 5)
        if (t->list[1][i] == cfg.fmt && eta_get32(t->list[1] + i + 1) == cfg.rate) s.pair_ok = true;
    if (!s.pair_ok && t->nlist[1] && !s.fmt_wait && !s.playing && !cfg.player_only) {
        fprintf(stderr, "eta-send: receiver doesn't list %s at %u Hz. It lists:", fmt_name((uint8_t)cfg.fmt), cfg.rate);
        for (size_t i = 0; i + 5 <= t->nlist[1]; i += 5)
            fprintf(stderr, " %s@%u", fmt_name(t->list[1][i]), eta_get32(t->list[1] + i + 1));
        quit(1, "");
    }
    if (!s.pair_ok && !s.fmt_wait && !s.playing) fprintf(stderr, "eta-send: receiver has no DAC; waiting\n");
    s.last_status = now;   /* CAPS re-arms T_STATUS like STATUS (SPEC 12.1 FAULT row) */
    bool lost = s.st == STREAMING && !s.pair_ok;
    if (restarted || lost) {
        if (s.st == STREAMING) stop_stream(now, false);
        go(READY);
    } else if (s.st == DISCOVERING || s.st == FAULT) {
        go(READY);
    }
}

static void on_status(const tlvs *t, uint16_t epoch, uint64_t now)
{
    if (!has(t, ETA_TAG_STATE, 1) || !has(t, ETA_TAG_OUTPUT_RUNNING, 1)) { s.dropped++; return; }
    s.rstate = t->v[ETA_TAG_STATE][0];
    bool streaming = s.rstate == ETA_ST_STREAMING;
    if (streaming && !(has(t, ETA_TAG_GENERATION, 2) && has(t, ETA_TAG_PLAYED_POS, 8) && has(t, ETA_TAG_COUNTERS, 24) &&
                       has(t, ETA_TAG_OUTPUT_DELAY, 4) && has(t, ETA_TAG_RING_LEVEL, 4))) { s.dropped++; return; }
    s.status_armed = true;
    s.last_status = now;
    if (new_epoch(epoch) && s.st != CLOSING && s.st != DISCOVERING) {
        if (s.st == STREAMING) stop_stream(now, false);
        go(READY);
        return;
    }
    if (s.st == FAULT) { go(READY); return; }
    if (s.st == CLOSING && !streaming) { go(READY); return; }
    if (s.st != STREAMING || !streaming || eta_get16(t->v[ETA_TAG_GENERATION]) != s.gen) return;

    for (int i = 0; i < 6; i++) s.counters[i] = eta_get32(t->v[ETA_TAG_COUNTERS] + 4 * i);
    if (s.counters[3] != s.underruns_seen) {   /* receiver underrun: pause integration */
        s.underruns_seen = s.counters[3];
        eta_clock_underrun(&s.clk);
    }
    s.rx_running = t->v[ETA_TAG_OUTPUT_RUNNING][0];
    eta_clock_on_status(&s.clk, s.pos, eta_get64(t->v[ETA_TAG_PLAYED_POS]), t->v[ETA_TAG_OUTPUT_RUNNING][0], now);
}

static void on_error(const tlvs *t, uint64_t now)
{
    if (!has(t, ETA_TAG_ERROR_CODE, 2)) { s.dropped++; return; }
    uint16_t code = eta_get16(t->v[ETA_TAG_ERROR_CODE]);
    fprintf(stderr, "eta-send: receiver ERROR 0x%04x %.*s\n", code,
            has(t, ETA_TAG_ERROR_TEXT, 0) ? t->n[ETA_TAG_ERROR_TEXT] : 0, (const char *)t->v[ETA_TAG_ERROR_TEXT]);
    switch (code) {
    case ETA_ERR_UNSUPPORTED_VERSION: quit(1, "no protocol version in common");
    case ETA_ERR_NOT_PAIRED:
        snprintf(s.last_error, sizeof s.last_error, "receiver is paired with another sender: pair this PC from the receiver");
        if (!cfg.driver) quit(1, "receiver is paired with another sender (eta-rx --unpair clears it)");
        if (s.st == STREAMING) stop_stream(now, false);   /* driver: run on, so pairing from the receiver just works */
        s.paired = false;
        s.have_peer_id = false;
        go(DISCOVERING);
        break;
    case ETA_ERR_UNSUPPORTED_FORMAT:  quit(1, "receiver refused the format");
    case ETA_ERR_NO_DAC:              s.pair_ok = false; go(READY); break;
    case ETA_ERR_BUSY:   /* another paired sender is playing: wait, then try again */
        if (s.st != OPENING) break;   /* only ever a reply to OPEN */
        if (!s.busy_said) fprintf(stderr, "eta-send: the receiver is playing from another sender; waiting\n");
        s.busy_said = true;
        s.retry_at = now + 1000 * MS;
        if (s.st == STREAMING) stop_stream(now, false);
        go(READY);
        break;
    case ETA_ERR_TAKEN_OVER:   /* SPEC 1.7: another sender's new audio has the receiver */
        if (s.st != STREAMING && s.st != OPENING) break;
        fprintf(stderr, "eta-send: another sender started playing; we resume when it stops\n");
        snprintf(s.last_error, sizeof s.last_error, "another sender took over the receiver");
        if (s.st == STREAMING) stop_stream(now, false);
        s.yielded = true;
        s.retry_at = now + 1000 * MS;
        go(READY);
        break;
    case ETA_ERR_BAD_PACKET_SIZE:     /* SPEC 9.1: re-probe; a receiver before 1.6 only takes the 500 us cycle */
        if (cfg.cycle_us != ETA_CYCLE_US) {
            fprintf(stderr, "eta-send: the receiver refused a %u us cycle (older than revision 1.6?): using 500\n", cfg.cycle_us);
            cfg.cycle_us = ETA_CYCLE_US;
        }
        s.max_packet = 0; go(READY); break;
    default:                          if (s.st == STREAMING) stop_stream(now, false); go(FAULT); break;
    }
}

/* SPEC 11.1: the paired receiver's CAPS came from another address (it moved
 * interface or binding, or restarted elsewhere). Answer there from now on;
 * any stream on the old path is over (the receiver ends it), so open a new
 * one, probing again: the new path may carry a different packet size. */
static void move_peer(const net_addr *src, uint64_t now)
{
    char a[80], b[80];
    fprintf(stderr, "eta-send: receiver moved: %s -> %s\n", net_addr_str(&s.peer, a, sizeof a), net_addr_str(src, b, sizeof b));
    s.peer = *src;
    s.max_packet = 0;
    if (s.st == STREAMING) stop_stream(now, false);
    if (s.st != DISCOVERING && s.st != FAULT) go(READY);   /* on_caps takes DISCOVERING and FAULT to READY */
}

static void on_packet(const uint8_t *b, int len, const net_addr *src, uint64_t now)
{
    eta_ctrl_hdr h;
    tlvs t;
    if (len < 4 || b[0] != ETA_MAGIC0 || b[1] != ETA_MAGIC1) return;   /* not ours: drop silently */
    if (eta_ctrl_hdr_read(b, (size_t)len, &h) || parse(b, (size_t)len, &t) < 0) { s.dropped++; return; }
    if (s.paired) {   /* SPEC 11.1: recognise the receiver by DEVICE_ID when it sent one, else by address */
        bool caps_id = h.type == ETA_T_CAPS && has(&t, ETA_TAG_DEVICE_ID, ETA_DEVID_LEN);
        bool same_id = caps_id && s.have_peer_id && !memcmp(t.v[ETA_TAG_DEVICE_ID], s.peer_id, ETA_DEVID_LEN);
        if (!net_addr_same(src, &s.peer)) {
            if (!same_id) { s.dropped++; return; }
            move_peer(src, now);
        } else if (caps_id && s.have_peer_id && !same_id) {   /* another device now answers at that address */
            s.dropped++;
            return;
        }
        s.peer.port = src->port;   /* UDP: answer the port it last used; identity ignores it */
    }
    switch (h.type) {
    case ETA_T_CAPS:
        if (has(&t, ETA_TAG_VERSIONS, 0) && has(&t, ETA_TAG_NAME, 0) && has(&t, ETA_TAG_FORMATS, 0) &&
            has(&t, ETA_TAG_MAX_PACKET, 2) && has(&t, ETA_TAG_STATE, 1)) on_caps(&t, src, h.epoch, now);
        else s.dropped++;
        break;
    case ETA_T_STATUS:
        on_status(&t, h.epoch, now);
        break;
    case ETA_T_PROBE_OK:
        if (s.st == PROBING && has(&t, ETA_TAG_PROBE_SIZE, 2) && eta_get16(t.v[ETA_TAG_PROBE_SIZE]) == s.probe_size) {
            s.max_packet = s.probe_size;
            start_open(now);
        }
        break;
    case ETA_T_OPEN_OK:
        if (s.st == OPENING && has(&t, ETA_TAG_GENERATION, 2) && eta_get16(t.v[ETA_TAG_GENERATION]) == s.gen) start_stream(now);
        break;
    case ETA_T_ERROR:
        on_error(&t, now);
        break;
    default:
        s.dropped++;
    }
}

/* ---- timers ---- */

#if HAVE_DRV
/* Is Windows playing to the ETA speaker? Asked of the driver at most every 100 ms. */
static bool driver_playing(uint64_t now)
{
    if (now >= s.drv_check_at) {
        drv_format df = drv_get_format();
        s.drv_playing = df.running;
        s.drv_check_at = now + 100 * MS;
        if (s.st != STREAMING && df.known && s.caps.n) {   /* between streams: follow Windows' format */
            eta_format w = eta_choose_wire(df.phys, df.rate, &s.caps);
            if (w && (s.fmt_wait || w != cfg.fmt || df.rate != cfg.rate)) {
                fprintf(stderr, "eta-send: " HOST " plays at %u Hz: sending as %s\n", df.rate, fmt_name((uint8_t)w));
                cfg.rate = df.rate;
                cfg.fmt = w;
                s.bpf = eta_bytes_per_frame(w);
                s.fmt_wait = false;
                s.pair_ok = true;
            }
        }
    }
    return s.drv_playing;
}

/* JSON string: printable ASCII kept, quotes and backslashes escaped, the rest '?'. */
static const char *jstr(const char *in, char *out, size_t cap)
{
    size_t k = 0;
    out[k++] = '"';
    for (; *in && k + 3 < cap; in++) {
        unsigned char c = (unsigned char)*in;
        if (c == '"' || c == '\\') { out[k++] = '\\'; out[k++] = (char)c; }
        else out[k++] = c >= 0x20 && c < 0x7f ? (char)c : '?';
    }
    out[k++] = '"';
    out[k] = 0;
    return out;
}

/* Snapshots for the status socket (docs/status-socket.md, sender role). */
static void publish_status(uint64_t now)
{
    (void)now;
    static const char *const physname[] = { "S16", "S24_3", "S24_4", "S32", "float", "DSD" };
    char st[4096], pe[512], in[512], peer[80] = "", a[160], b[160], c[160], d[200], e[160], pl[1200];
    if (s.paired) net_addr_str(&s.peer, peer, sizeof peer);
    drv_format df = cfg.driver ? drv_get_format() : (drv_format){ 0 };
    drv_stats ds = cfg.driver ? drv_get_stats() : (drv_stats){ 0 };
    bool streaming = s.st == STREAMING;
    int n = snprintf(st, sizeof st,
        "{\"ok\":true,\"version\":1,\"role\":\"sender\",\"state\":\"%s\",\"interface\":%s,\"interface_mode\":%s,"
        "\"paired\":%s,\"peer\":%s,\"receiver\":%s,\"dac\":%s,\"device_format\":\"%s\",\"rate\":%u,"
        "\"io_running\":%s,\"playing\":%s,\"bit_perfect\":%s,\"source\":\"%s\",",
        stname[s.st], jstr(cfg.iface, a, sizeof a), jstr(cfg.iface, b, sizeof b), s.paired ? "true" : "false",
        jstr(peer, c, sizeof c), jstr(s.rx_name, d, sizeof d), jstr(s.dac_name, e, sizeof e),
        s.playing ? physname[s.pfmt] : cfg.driver && df.known ? physname[df.phys] : "?", cfg.rate,
        s.playing || (cfg.driver && df.running) ? "true" : "false", s.playing && streaming ? "true" : "false",
        s.playing || (cfg.driver && df.known && df.phys != ETA_PHYS_F32) ? "true" : "false",
        s.playing ? "ETA player" : cfg.driver ? (df.running ? HOST " (ETA driver)" : "idle (ETA driver)") : cfg.loopback ? "loopback capture" : cfg.file ? "file" : "test signal");
    n += snprintf(st + n, sizeof st - (size_t)n,
        "\"cycle_us\":%u,\"cycle_setting_us\":%u,\"wire_format\":%s,\"max_packet\":%u,\"packets_per_cycle\":%u,\"generation\":%u,\"ppm\":%.2f,\"level_ms\":%.2f,\"buffer_ms\":%u,"
        "\"gaps\":%u,\"late_cycles\":%llu,\"underruns\":%u,\"packets\":%llu,\"overwrites\":0,\"late_io\":0,\"dropped\":%llu,",
        cfg.cycle_us, cfg.cycle_set, streaming ? jstr(fmt_name((uint8_t)cfg.fmt), a, sizeof a) : "null", s.max_packet, streaming ? s.ppc : 0, s.gen,
        s.clk.ppb / 1000.0, streaming ? eta_clock_level_ms(&s.clk) : 0.0, s.buffer_ms ? s.buffer_ms : ETA_TARGET_MS, s.counters[0], (unsigned long long)s.late_cycles,
        s.counters[3], (unsigned long long)s.packets, (unsigned long long)s.dropped);
    if (s.last_error[0]) n += snprintf(st + n, sizeof st - (size_t)n, "\"last_error\":%s,", jstr(s.last_error, a, sizeof a));
    if (cfg.driver)
        n += snprintf(st + n, sizeof st - (size_t)n, "\"driver\":{\"level_ms\":%.2f,\"silent\":%llu,\"resyncs\":%llu},",
                      ds.level_ms, (unsigned long long)ds.silent, (unsigned long long)ds.resyncs);
    player_json(pl, sizeof pl);
    n += snprintf(st + n, sizeof st - (size_t)n, "\"player\":%s,", pl);
    snprintf(st + n, sizeof st - (size_t)n,
        "\"rx\":{\"state\":%u,\"output_running\":%s,\"gaps\":%u,\"late\":%u,\"too_far\":%u,\"underruns\":%u}}",
        s.rstate, s.rx_running ? "true" : "false", s.counters[0], s.counters[1], s.counters[2], s.counters[3]);
    if (s.paired)
        snprintf(pe, sizeof pe, "{\"ok\":true,\"paired\":{\"id\":%s,\"mac\":\"\",\"name\":%s},\"seen\":[]}",
                 jstr(peer, a, sizeof a), jstr(s.rx_name, b, sizeof b));
    else
        snprintf(pe, sizeof pe, "{\"ok\":true,\"paired\":null,\"seen\":[]}");
    snprintf(in, sizeof in, "{\"ok\":true,\"mode\":%s,\"interfaces\":[{\"name\":%s,\"kind\":\"ethernet\",\"label\":%s,"
             "\"mtu\":%u,\"link\":true,\"selected\":true}]}", jstr(cfg.iface, a, sizeof a), jstr(cfg.iface, b, sizeof b),
             jstr(cfg.iface, c, sizeof c), s.net.mtu);
    status_publish(st, pe, in);
}

/* Windows switched the ETA speaker to another rate or format: close
 * the stream and open it again in the DAC's matching format. */
static void driver_reformat(uint64_t now)
{
    drv_format df = drv_get_format();
    eta_format w = eta_choose_wire(df.phys, df.rate, &s.caps);
    s.reformat = false;
    if (!w) {
        fprintf(stderr, "eta-send: the DAC doesn't take %u Hz; " RATE_HINT "\n", df.rate);
        return;   /* keep streaming the old format: silence until Windows plays something the DAC takes */
    }
    fprintf(stderr, "eta-send: " HOST " switched to %u Hz; re-opening as %s\n", df.rate, fmt_name((uint8_t)w));
    cfg.rate = df.rate;
    cfg.fmt = w;
    s.bpf = eta_bytes_per_frame(w);
    s.pair_ok = true;
    stop_stream(now, true);
}
#endif

#if HAVE_DRV
static const char *cycle_path(void)
{
    static char p[1024];
#ifdef _WIN32
    const char *base = getenv("LOCALAPPDATA");
    if (!p[0]) snprintf(p, sizeof p, "%s\\ETA\\cycle_us", base ? base : ".");
#else   /* next to the DEVICE_ID: the service's state directory, or ~/.local/state/eta */
    const char *xdg = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
    if (!p[0] && xdg && *xdg) snprintf(p, sizeof p, "%s/eta/cycle_us", xdg);
    else if (!p[0]) snprintf(p, sizeof p, "%s/.local/state/eta/cycle_us", home ? home : ".");
#endif
    return p;
}

/* `cycle <us>` from eta-tui or the ETA tab: saved; a stream reopens at it (fixed per stream, SPEC 8.2). */
static void set_cycle(uint64_t now, uint32_t us)
{
    FILE *f = fopen(cycle_path(), "w");
    if (f) { fprintf(f, "%u\n", us); fclose(f); }
    bool changed = us != cfg.cycle_us;
    cfg.cycle_us = cfg.cycle_set = us;
    fprintf(stderr, "eta-send: send cycle %u us\n", us);
    if (changed && s.st == STREAMING) { s.pair_ok = true; stop_stream(now, true); }
}

/* `rx buffer <ms>`: SET to the paired receiver (SPEC 7.4); it answers with CAPS or ERROR BAD_SETTING. */
static void rx_set_buffer(uint32_t ms)
{
    if (!s.paired) { snprintf(s.last_error, sizeof s.last_error, "rx buffer: no receiver connected"); return; }
    uint8_t bm[2];
    eta_put16(bm, (uint16_t)ms);
    eta_ctrl_begin(cbuf, sizeof cbuf, ETA_T_SET, s.epoch);
    ADD(ETA_TAG_BUFFER_MS, bm, 2);
    send_ctrl(&s.peer);
    fprintf(stderr, "eta-send: asked the receiver for a %u ms buffer\n", ms);
}
#endif

#if HAVE_DRV
/* The player's track that is due, in a format the DAC takes: cfg.fmt, cfg.rate and s.pfmt set.
 * Native DSD if the DAC lists it, else DoP; a track the DAC takes in no form is skipped. */
static bool player_pick(void)
{
    eta_phys ph;
    uint32_t r;
    for (int tries = 0; tries < 400 && s.caps.n && player_want(&ph, &r); tries++) {
        eta_format w = eta_choose_wire(ph, r, &s.caps);
        if (!w && ph == ETA_PHYS_DSD32) { player_dop(); continue; }
        if (!w) {
            char why[96];
            snprintf(why, sizeof why, "the DAC doesn't take this track's format at %u Hz", r);
            player_unplayable(why);
            continue;
        }
        if (w != cfg.fmt || r != cfg.rate || !s.playing) fprintf(stderr, "eta-send: player: sending as %s at %u Hz\n", fmt_name((uint8_t)w), r);
        cfg.fmt = w;
        cfg.rate = r;
        s.bpf = eta_bytes_per_frame(w);
        s.pfmt = ph;
        s.pair_ok = true;
        return true;
    }
    return false;
}
#endif

static void timers(uint64_t now)
{
    switch (s.st) {
    case DISCOVERING:
    case FAULT:
        if (now >= s.next_hello) {
            net_addr all = net_tx_broadcast(&s.net);
            send_hello(s.st == FAULT ? &s.peer : &all);
            s.next_hello = now + 1000 * MS;
        }
        break;
    case READY:
        if (s.finished) exit(0);
#if HAVE_DRV
        if (player_take_started()) s.yielded = false;   /* pressing play is new audio: it takes the receiver */
        s.playing = player_pick();
        if (s.playing) {
            if (now < s.retry_at) break;
            if (!s.max_packet) start_probe(now);
            else start_open(now);
            break;
        }
        if (cfg.player_only) break;
        if (cfg.driver) {   /* open only for sound: an idle or silent computer leaves the receiver free */
            if (!driver_playing(now)) { s.last_sound = 0; s.peek_last = 0; s.yielded = false; break; }
            listen_source(now);
            if (s.yielded && (!s.last_sound || now - s.last_sound > QUIET_ANEW_NS)) s.yielded = false;   /* quiet, then new audio */
            if (!s.last_sound || now - s.last_sound > 200 * MS) break;
            /* the receiver plays from another sender: a short sound (a notification) mustn't cut it off */
            if (s.rstate == ETA_ST_STREAMING && now - s.sound_since < TAKEOVER_SOUND_NS) break;
        }
#endif
        if (!s.pair_ok || now < s.retry_at) break;
        if (!s.max_packet) start_probe(now);
        else start_open(now);
        break;
    case PROBING:
        if (now < s.timer) break;
        if (s.tries < 3) { s.tries++; send_probe(now); break; }
        fprintf(stderr, "eta-send: no PROBE_OK at %u bytes; using 1500\n", s.probe_size);
        s.max_packet = 1500;
        start_open(now);
        break;
    case OPENING:
        if (now < s.timer) break;
        if (s.tries < 5) { s.tries++; send_open(now); break; }
        fprintf(stderr, "eta-send: no OPEN_OK after 5 tries\n");
        go(FAULT);
        break;
    case CLOSING:
        if (now < s.timer) break;
        if (++s.tries > 25) quit(1, "receiver never reported IDLE after CLOSE");
        send_close(now);
        break;
    case STREAMING:
        if (now >= s.next_report) {
            s.next_report += 1000 * MS;
            fprintf(stderr, "eta-send: %.1f s sent, level %.1f ms, offset %+.1f ppm, gaps %u, late %u, underruns %u\n",
                    (double)s.pos / cfg.rate, eta_clock_level_ms(&s.clk), s.clk.ppb / 1000.0,
                    s.counters[0], s.counters[1], s.counters[3]);
#if HAVE_DRV
#ifdef _WIN32
            if (cfg.loopback) {
                loop_stats ls = loop_get_stats();
                fprintf(stderr, "          capture: fifo %u ms, dropped %llu, repeated %llu, silent %llu frames\n", ls.fifo_ms,
                        (unsigned long long)ls.dropped, (unsigned long long)ls.repeated, (unsigned long long)ls.silent);
            }
#endif
            if (cfg.driver && !s.playing) {
                drv_stats ds = drv_get_stats();
                fprintf(stderr, "          driver: level %.1f ms, silent %llu frames, resyncs %llu\n", ds.level_ms,
                        (unsigned long long)ds.silent, (unsigned long long)ds.resyncs);
                drv_format df = drv_get_format();
                if (df.known && df.rate != cfg.rate) s.reformat = true;
                if (df.known && s.caps.n && eta_choose_wire(df.phys, df.rate, &s.caps) != cfg.fmt) s.reformat = true;
            }
#endif
        }
#if HAVE_DRV
        {
            eta_phys ph;
            uint32_t r;
            bool want = player_want(&ph, &r);
            if (player_take_started()) { s.yielded = false; if (s.playing) want = false; }   /* a new queue: open anew */
            if (s.playing ? !want || ph != s.pfmt || r != cfg.rate : want) {
                /* paused, stopped, the end, a new format, or the player taking over from the device: close;
                 * READY opens again for whatever is due */
                s.pair_ok = true;
                stop_stream(now, true);
                break;
            }
            if (s.playing) break;
        }
        if (s.reformat) driver_reformat(now);
        if (cfg.driver && s.st == STREAMING && s.last_sound && now - s.last_sound > SILENCE_RELEASE_NS) {
            fprintf(stderr, "eta-send: only silence for 5 s; giving the receiver back until sound returns\n");
            s.pair_ok = true;
            stop_stream(now, true);
        }
        if (cfg.driver && !driver_playing(now) && s.st == STREAMING) {
            if (!s.drv_idle_since) s.drv_idle_since = now;
            if (now - s.drv_idle_since > 3000 * MS) {   /* Windows stopped: give the receiver back */
                fprintf(stderr, "eta-send: " HOST " stopped playing; closing the stream\n");
                stop_stream(now, true);
            }
        } else {
            s.drv_idle_since = 0;
        }
#endif
        break;
    }
#if HAVE_DRV
    if (now >= s.next_publish) { publish_status(now); s.next_publish = now + 200 * MS; }
    if (status_take_unpair()) {
        if (s.st == STREAMING) stop_stream(now, true);
        s.paired = false;
        s.have_peer_id = false;
        fprintf(stderr, "eta-send: unpaired from the status socket\n");
        go(DISCOVERING);
    }
    uint32_t us = status_take_cycle(), ms = status_take_rx_buffer();
    if (us) set_cycle(now, us);
    if (ms) rx_set_buffer(ms);
#endif
    bool live = s.st == READY || s.st == PROBING || s.st == OPENING || s.st == STREAMING || s.st == CLOSING;
    if (live && s.status_armed && now - s.last_status > ETA_STATUS_TIMEOUT_NS) {
        fprintf(stderr, "eta-send: no STATUS for 500 ms\n");
        if (s.st == STREAMING) stop_stream(now, false);
        go(FAULT);
    }
    if (s.give_up && now > s.give_up) quit(1, "gave up: stream never finished");
}

/* ---- setup ---- */

static void usage(void)
{
    fprintf(stderr,
        "usage: eta-send --iface <if> --format S16_LE|S24_3LE|S24_LE|S32_LE --rate <Hz> [--cycle <us>]\n"
        "                [--udp] [--max-packet <bytes>] [--seconds <n>] [--testsignal <seed> | --file <raw>]\n"
        "  --udp:  the IPv6 link-local UDP binding (SPEC 2.5; no privileges) instead of raw Ethernet.\n"
        "  --file: a stereo PCM WAV (format and rate come from it), or headerless interleaved\n"
        "          stereo in the --format given. Default source: test signal, seed 1.\n"
#ifndef _WIN32
        "  --device-id-file <path>: where this sender keeps its DEVICE_ID (SPEC 11.1); made on first\n"
        "          use. Default $XDG_STATE_HOME/eta/device_id (~/.local/state/eta/device_id).\n"
#endif
#ifdef _WIN32
        "Windows: UDP only. --driver sends what Windows plays to Speakers (ETA), bit-perfect in\n"
        "         exclusive mode; --loopback <output|default> captures another output instead (not\n"
        "         bit-perfect); --list-outputs, --list-interfaces show the names to use.\n"
#endif
#ifdef __linux__
        "  --driver: send what apps play to the \"eta\" ALSA device (the ETA loopback card,\n"
        "          snd-aloop id=ETA), bit-perfect for integer formats.\n"
#endif
#if HAVE_DRV
        "  --status-socket <path>: where eta-tui finds this sender (default: the service's\n"
        "          /run/eta-send/eta-send.sock, %%LOCALAPPDATA%%\\ETA\\eta-send.sock on Windows).\n"
        "          eta-tui plays files through it: eta-tui play <files or folders>.\n"
        "  --player: no other source: send only what eta-tui plays (no --format or --rate).\n"
#endif
        );
    exit(2);
}

static void parse_args(int argc, char **argv)
{
    static const struct option o[] = {
        { "iface", 1, 0, 'i' }, { "format", 1, 0, 'f' }, { "rate", 1, 0, 'r' }, { "max-packet", 1, 0, 'm' }, { "cycle", 1, 0, 'c' },
        { "seconds", 1, 0, 's' }, { "testsignal", 1, 0, 't' }, { "file", 1, 0, 'F' }, { "udp", 0, 0, 'u' },
        { "loopback", 1, 0, 'L' }, { "list-outputs", 0, 0, 'O' }, { "list-interfaces", 0, 0, 'I' },
        { "driver", 0, 0, 'D' }, { "device-id-file", 1, 0, 'E' }, { "status-socket", 1, 0, 'S' }, { "player", 0, 0, 'P' }, { 0, 0, 0, 0 },
    };
    static const struct { const char *n; eta_format f; } fm[] = {
        { "S16_LE", ETA_FMT_S16_LE }, { "S24_3LE", ETA_FMT_S24_3LE }, { "S24_LE", ETA_FMT_S24_LE }, { "S32_LE", ETA_FMT_S32_LE },
    };
    int c;
    while ((c = getopt_long(argc, argv, "", o, NULL)) != -1) {
        switch (c) {
        case 'i': cfg.iface = optarg; break;
        case 'r': cfg.rate = (uint32_t)strtoul(optarg, NULL, 10); break;
        case 'm': cfg.max_packet = (uint32_t)strtoul(optarg, NULL, 10); break;
        case 'c':
            cfg.cycle_us = (uint32_t)strtoul(optarg, NULL, 10);
            if (!eta_cycle_ok(cfg.cycle_us)) { fprintf(stderr, "eta-send: --cycle must be 250..4000 us in steps of 250\n"); exit(2); }
            cfg.cycle_set = cfg.cycle_us;
            break;
        case 's': cfg.seconds = strtod(optarg, NULL); break;
        case 't': cfg.seed = strtoull(optarg, NULL, 0); break;
        case 'F': cfg.file = optarg; break;
        case 'u': cfg.binding = NET_UDP; break;
#ifndef _WIN32
        case 'E': cfg.device_id_file = optarg; break;
#endif
#if HAVE_DRV
        case 'D': cfg.driver = true; break;
        case 'S': cfg.status_socket = optarg; break;
        case 'P': cfg.player_only = true; break;
#endif
#ifdef _WIN32
        case 'L': cfg.loopback = optarg; break;
        case 'O': loop_list_outputs(); exit(0);
        case 'I': net_win_list_interfaces(); exit(0);
#endif
        case 'f':
            for (size_t i = 0; i < sizeof fm / sizeof fm[0]; i++) if (!strcmp(optarg, fm[i].n)) cfg.fmt = fm[i].f;
            if (!cfg.fmt) {
                fprintf(stderr, "eta-send: format %s %s\n", optarg,
                        strstr(optarg, "DSD") || strstr(optarg, "DOP") ? "comes with DSD support (M6)" : "unknown");
                exit(2);
            }
            break;
        default: usage();
        }
    }
#ifdef _WIN32
    cfg.binding = NET_UDP;   /* no raw Ethernet without a capture driver */
#endif
    if (!cfg.iface || ((!cfg.fmt || !cfg.rate) && !cfg.file && !cfg.loopback && !cfg.driver && !cfg.player_only) || optind != argc) usage();
    if (cfg.player_only && !cfg.fmt) { cfg.fmt = ETA_FMT_S16_LE; cfg.rate = 44100; }   /* until a track sets them */
    if (cfg.max_packet && (cfg.max_packet < 64 || cfg.max_packet > ETA_MAX_PACKET)) {
        fprintf(stderr, "eta-send: --max-packet must be 64..%u\n", ETA_MAX_PACKET);
        exit(2);
    }
}

/* This sender's DEVICE_ID (SPEC 11.1): read from the file, or made from 16
 * random bytes and saved there the first time. */
#ifndef _WIN32   /* ponytail: Windows sends no DEVICE_ID yet (no eta_conf.c there); matched by address, as in 1.2 */
static int device_id(const char *path, uint8_t id[ETA_DEVID_LEN])
{
    char def[1024];
    if (!path) {   /* XDG Base Directory: state that outlives a restart */
        const char *xdg = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
        if (xdg && *xdg) snprintf(def, sizeof def, "%s/eta/device_id", xdg);
        else snprintf(def, sizeof def, "%s/.local/state/eta/device_id", home ? home : ".");
        for (char *p = def + 1; (p = strchr(p, '/')); p++) {   /* mkdir -p */
            *p = 0;
            mkdir(def, 0700);
            *p = '/';
        }
        path = def;
    }
    int r = eta_device_id(path, id);
    if (r) fprintf(stderr, "eta-send: %s: %s\n", path, strerror(-r));
    return r;
}
#endif

/* If f is a WAV, check it is stereo integer PCM the wire carries unchanged, set
 * format and rate from it, and leave f at the samples. Returns frames in the
 * data chunk, 0 if f isn't a WAV (rewound: raw samples), or exits on a WAV we
 * can't send bit-perfect. */
static uint64_t open_wav(FILE *f)
{
    uint8_t h[12], c[8], fmt[40];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) { rewind(f); return 0; }
    bool have_fmt = false;
    while (fread(c, 1, 8, f) == 8) {
        uint32_t n = eta_get32(c + 4);
        if (!memcmp(c, "fmt ", 4) && n >= 16 && n <= sizeof fmt) {
            if (fread(fmt, 1, n, f) != n) break;
            uint16_t tag = eta_get16(fmt), ch = eta_get16(fmt + 2), bits = eta_get16(fmt + 14);
            uint32_t rate = eta_get32(fmt + 4);
            if (tag == 0xFFFE && n >= 26) tag = eta_get16(fmt + 24);   /* extensible: sub-format GUID starts with the tag */
            eta_format w = bits == 16 ? ETA_FMT_S16_LE : bits == 24 ? ETA_FMT_S24_3LE : bits == 32 ? ETA_FMT_S32_LE : 0;
            if (tag != 1 || ch != 2 || !w || eta_get16(fmt + 12) != eta_bytes_per_frame(w))
                quit(1, "WAV must be stereo 16-, 24- or 32-bit integer PCM to send it unchanged");
            if ((cfg.fmt && cfg.fmt != w) || (cfg.rate && cfg.rate != rate))
                quit(1, "--format/--rate don't match the WAV (leave them out for a WAV)");
            cfg.fmt = w;
            cfg.rate = rate;
            have_fmt = true;
            if (n & 1) fseek(f, 1, SEEK_CUR);
        } else if (!memcmp(c, "data", 4) && have_fmt) {
            return n / eta_bytes_per_frame(cfg.fmt);
        } else if (fseek(f, (long)n + (n & 1), SEEK_CUR)) {
            break;
        }
    }
    quit(1, "not a usable WAV (no fmt or data chunk)");
}

/* eta-bae: for BAE's output upsampling (source_bae.c): the rate on the wire, and whether the
 * receiver's DAC takes a rate (false until its CAPS arrive). */
uint32_t eta_send_rate(void) { return cfg.rate; }
bool eta_send_rate_ok(uint32_t rate) { return s.caps.n && eta_choose_wire(ETA_PHYS_F32, rate, &s.caps) != 0; }
/* eta-bae: the receiver's whole format list (its last CAPS), for BAE's DSD and DoP choices. */
uint32_t eta_send_caps(eta_cap_entry *out, uint32_t max)
{
    uint32_t n = s.caps.n < max ? s.caps.n : max;
    memcpy(out, s.caps.e, n * sizeof *out);
    return n;
}
/* eta-bae: the rates the receiver's DAC takes for BAE's float audio, lowest first (none before CAPS). */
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

/* eta-bae: asks the running sender to close its stream and return. */
void eta_send_stop(void) { stop = 1; }

int eta_send_main(int argc, char **argv)
{
    memset(&s, 0, sizeof s);   /* eta-bae: run again after a quit, from a clean state */
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = 1; cfg.cycle_us = ETA_CYCLE_US;
    stop = 0;
    optind = 1; optreset = 1;
    if (setjmp(quit_to)) { if (s.net.fd > 0) close(s.net.fd); return quit_code; }
    parse_args(argc, argv);
#ifndef _WIN32
    if (device_id(cfg.device_id_file, s.my_id)) quit(1, "can't read or save this sender's DEVICE_ID (--device-id-file sets where)");
    s.have_my_id = true;
#endif
    uint64_t wav_frames = 0;
    if (cfg.file) {
        if (!(s.src = fopen(cfg.file, "rb"))) { perror(cfg.file); return 1; }
        wav_frames = open_wav(s.src);
        if (!wav_frames && (!cfg.fmt || !cfg.rate)) quit(2, "a raw --file needs --format and --rate");
        if (wav_frames) fprintf(stderr, "eta-send: WAV, %.1f s\n", (double)wav_frames / cfg.rate);
    }
#ifdef _WIN32
    if (cfg.loopback) {
        if (loop_open(cfg.loopback, &cfg.rate)) return 1;
        if (!cfg.fmt) cfg.fmt = ETA_FMT_S32_LE;   /* provisional: the receiver's CAPS picks the real one */
    }
#endif
#if HAVE_DRV
    if (cfg.driver) {
        while (drv_open() && !stop) Sleep(1000);   /* at logon or during a driver update the device may not be there yet */
        if (stop) return 1;
        drv_format df = drv_get_format();
        if (!df.known) fprintf(stderr, "eta-send: waiting for " HOST " to play to ETA\n");
        while (!df.known && !stop) { Sleep(200); df = drv_get_format(); }
        cfg.rate = df.rate;
        cfg.fmt = ETA_FMT_S32_LE;   /* provisional: the receiver's CAPS picks the real one */
    }
#endif
    s.bpf = eta_bytes_per_frame(cfg.fmt);
    s.ts = (eta_ts){ cfg.seed, 0, cfg.fmt == ETA_FMT_S16_LE ? 16 : cfg.fmt == ETA_FMT_S32_LE ? 32 : 24 };
    if (net_tx_open(&s.net, cfg.iface, cfg.binding)) return 1;
#if HAVE_DRV
    player_init();
    status_start(cfg.status_socket ? cfg.status_socket : status_default_path());   /* eta-tui on this machine; works without it */
    if (!cfg.cycle_set) {   /* the cycle eta-tui or the ETA tab chose last time; --cycle overrides it */
        FILE *f = fopen(cycle_path(), "r");
        unsigned us = 0;
        if (f && fscanf(f, "%u", &us) == 1 && eta_cycle_ok(us)) cfg.cycle_us = us;
        if (f) fclose(f);
    }
    cfg.cycle_set = cfg.cycle_us;
#endif
    if (s.have_my_id) {
        char hex[2 * ETA_DEVID_LEN + 1];
        eta_devid_hex(s.my_id, hex);
        fprintf(stderr, "eta-send: device %s\n", hex);
    }
#ifdef _WIN32
    if (plat_entropy(&s.epoch, 2) || plat_entropy(&s.next_gen, 2)) { fprintf(stderr, "eta-send: no randomness\n"); return 1; }
#else
    if (getentropy(&s.epoch, 2) || getentropy(&s.next_gen, 2)) { perror("getentropy"); return 1; }
#endif
    s.limit = (uint64_t)(cfg.seconds * cfg.rate);
    if (wav_frames && (!s.limit || s.limit > wav_frames)) s.limit = wav_frames;   /* stop at the data chunk's end, not at trailing chunks */

    realtime();
    (void)on_signal;   /* eta-bae: no signal handlers; BAE Player calls eta_send_stop() */

    uint64_t deadline = mono();
    if (cfg.seconds) s.give_up = deadline + (uint64_t)((cfg.seconds + 30) * 1e9);
    fprintf(stderr, "eta-send: %s (%s), %s at %u Hz, mtu %u\n", cfg.iface, cfg.binding == NET_UDP ? "UDP" : "raw Ethernet",
            fmt_name((uint8_t)cfg.fmt), cfg.rate, s.net.mtu);
    for (;;) {
        wait_until(deadline);
        uint64_t now = mono();
        uint64_t cycle_ns = (uint64_t)cfg.cycle_us * 1000;   /* SPEC 1.6: may drop to 500 after an older receiver refuses */
        if (now - deadline >= cycle_ns) {   /* woke a cycle late or more: skip, never burst */
            if (s.st == STREAMING) s.late_cycles++;
            deadline += (now - deadline) / cycle_ns * cycle_ns;
        }
        if (s.st == STREAMING) send_cycle(now);
        int r;
        net_addr src;
        while ((r = net_tx_recv(&s.net, rbuf, sizeof rbuf, &src)) > 0) on_packet(rbuf, r, &src, now);
        if (r < 0) {   /* e.g. the adapter was unplugged (ENXIO on macOS, ENETDOWN on Linux) */
            fprintf(stderr, "eta-send: receive failed: %s\n", strerror(-r));
            quit(1, "network interface gone; restart with --iface <current interface>");
        }
        if (stop && s.st != STREAMING && s.st != CLOSING) quit(0, "stopped");
        timers(now);
        deadline += cycle_ns;
    }
}
