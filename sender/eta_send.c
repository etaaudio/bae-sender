/* eta-send: Linux test sender (design item 32). SPDX-License-Identifier: MIT
 *
 * eta-bae: copied from ETA 0.3.0 (etaaudio/ETA e78fcd0, linux/eta-send/main.c), merged up to ETA 0.5.0, to run inside BAE Player
 * as BAE's own ETA sender. Changes, each marked "eta-bae:": the Mac counts as a driver host (the
 * driver is the BAE device, source_bae.c); main is eta_send_main, run on a thread; quitting returns
 * to BAE Player instead of exiting; no signal handlers (the app owns them); eta_send_stop(); saved
 * settings (the group) beside the DEVICE_ID file.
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
#include <ctype.h>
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
#define IDLE_TICK_NS (20 * MS)   /* no stream: enough for the socket, HELLO, the receivers' replies and new sound */
#define STANDBY_TICK_NS (100 * MS)   /* standby: nothing to start, just the socket and the receivers' replies */
enum { MODE_NORMAL, MODE_PRIORITY, MODE_STANDBY };   /* `sender`; normal first: the zeroed default */
enum st { DISCOVERING, READY, PROBING, OPENING, STREAMING, CLOSING, FAULT };
static const char *const stname[] = { "DISCOVERING", "READY", "PROBING", "OPENING", "STREAMING", "CLOSING", "FAULT" };

static struct {
    const char *iface, *file;
    eta_format fmt;
    uint32_t rate, max_packet;   /* max_packet 0 = interface MTU */
    uint32_t cycle_us;           /* --cycle (SPEC 1.6): 125..4000 us, default 500 */
    uint32_t cycle_set;          /* the chosen cycle; cycle_us falls back to 500 for an older receiver */
    int dsd;                     /* DSD files: 0 auto (native if the DAC lists it, else DoP), 1 native, 2 DoP */
    double seconds;
    uint64_t seed;
    int binding;                 /* NET_RAW, or NET_UDP with --udp */
    const char *loopback;        /* Windows: capture this output (WASAPI loopback); format/rate from the device and DAC */
    bool driver;                 /* Windows: the ETA speaker driver; format/rate from the device and DAC */
    const char *device_id_file;  /* where our DEVICE_ID lives (SPEC 11.1); NULL = the per-user default */
    const char *status_socket;   /* --status-socket; NULL = status_default_path() */
    bool player_only;            /* --player: no other source; streams only what eta-tui plays */
    const char *receivers;       /* --receivers a,b (revision 1.9); NULL = the saved group, else one receiver */
} cfg = { .seed = 1, .cycle_us = ETA_CYCLE_US, .cycle_set = 0 };
#if HAVE_DRV
static const char *const dsd_names[3] = { "auto", "native", "dop" };   /* cfg.dsd */
static const char *const mode_names[3] = { "normal", "priority", "standby" };   /* s.mode */
#endif

/* One receiver the sender streams to (SPEC 11.4, revision 1.9: a group has several). Each
 * member runs its own SPEC 12.1 session; the group shares one source, one cycle and one clock. */
#define MAX_MEMBERS 8
typedef struct {
    char sel[65];                /* --receivers / `group`: a receiver NAME or DEVICE_ID hex; "" = whoever answers first */
    enum st st;
    bool paired, have_peer_epoch, pair_ok;
    net_addr peer;
    uint16_t peer_epoch, gen;
    uint8_t peer_id[ETA_DEVID_LEN];   /* SPEC 11.1 */
    bool have_peer_id;           /* the receiver sent DEVICE_ID: recognise it by that, not by address */
    uint32_t caps_max_packet, max_packet, probe_size;   /* max_packet 0 = not agreed */
    int tries;
    uint64_t timer, next_hello, last_status, retry_at;
    bool status_armed, busy_said;
    bool yielded;                /* TAKEN_OVER: no TAKEOVER until our audio starts anew */
    /* its stream */
    uint32_t ppc, cap_frames, seq;
    uint64_t base;               /* group position at its OPEN_OK: its wire position 0 */
    uint64_t join_at;            /* when it got OPEN_OK */
    /* the receiver's view, from STATUS */
    uint8_t rstate;
    uint32_t counters[6], underruns_seen;
    bool rx_running;
    bool have_lag;               /* revision 1.9: STATUS SYNC_LAG (SPEC 10.3) */
    int32_t lag_ns;
    uint32_t slips;
    uint64_t lag_at;
    eta_caps caps;               /* its last CAPS formats */
    uint32_t buffer_us, buffer_min_us;   /* CAPS BUFFER_MS or BUFFER_US (SPEC 1.4, 1.12), and the smallest it can do; 0 = 50 ms */
    char rx_name[64], dac_name[64], last_error[96];
    struct { char id[65], name[41]; uint8_t flags; } rx_out[8];   /* CAPS OUTPUTS (SPEC 1.5): bit 0 in use, bit 1 leader (1.10) */
    int n_rx_out;
    struct { char id[2 * ETA_DEVID_LEN + 1], name[41]; } rx_wait[4];   /* senders waiting to pair, CAPS WAITING (revision 1.8) */
    int n_rx_wait;
} member;

static member g[MAX_MEMBERS];
static int ng = 1;

static struct {
    net_tx net;
    FILE *src;
    uint16_t epoch, next_gen;
    bool finished;
    uint8_t my_id[ETA_DEVID_LEN];
    bool have_my_id;             /* ours is loaded */
    uint64_t next_hello, next_report, give_up, next_sync;
    /* the group stream: one source, one cycle, one clock */
    bool streaming;              /* the cycle runs */
    int mode;                    /* MODE_NORMAL, MODE_PRIORITY or MODE_STANDBY (no stream); baed keeps it */
    uint64_t first_ok;           /* a member's OPEN_OK while the group waits for the others (0 = none yet) */
    uint32_t cycles;             /* turns the send order (SPEC 11.4) */
    uint16_t bpf;
    uint64_t pos, limit;         /* group positions */
    uint64_t sent_ns;            /* when the frames before pos left */
    eta_ts ts;
    eta_lap cur, next;
    int64_t cur_ppb, saved_ppb;
    double saved_integral;
    eta_clock clk;
    int leader;                  /* the member whose DAC the clock follows; -1 = none streaming */
    /* our counters */
    uint64_t packets, late_cycles, dropped;
    eta_caps caps;               /* formats every member with a DAC lists: the group's choice */
    bool reformat;               /* driver: Windows switched format; re-open */
    bool drv_playing, fmt_wait;  /* fmt_wait: driver plays a rate the DAC doesn't take */
    uint64_t drv_check_at, drv_idle_since;
    /* switching between senders (SPEC 1.7), driver sources: */
    uint64_t last_sound;         /* when the source last had a non-zero sample (0 = not since it started) */
    uint64_t sound_since;        /* start of the current run of sound (gaps under 300 ms don't break it) */
    uint64_t peek_last;          /* between streams: the source read up to here, listening for sound */
    char last_error[96];         /* for the status socket */
    uint64_t next_publish;
    /* receivers that answered HELLO but aren't members, for `peers` and `group` */
    struct { char id[80], name[64]; uint64_t at; } seen[16];
    int nseen;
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
static void wait_until(uint64_t t, bool spin)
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
    while (spin && mono() < t) {}   /* idle: a little early is fine */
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

/* "eta-send" in a one-receiver setup, as before; "eta-send [Kitchen]" for a group member. */
static const char *who(const member *m)
{
    static char b[96];
    if (ng == 1) return "eta-send";
    snprintf(b, sizeof b, "eta-send [%.64s]", m->rx_name[0] ? m->rx_name : m->sel[0] ? m->sel : "?");
    return b;
}

static void go(member *m, enum st n)
{
    if (n != m->st) fprintf(stderr, "%s: %s -> %s\n", who(m), stname[m->st], stname[n]);
    m->st = n;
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
    if (eta_host_id(host) == 0) ADD(ETA_TAG_HOST_ID, host, ETA_DEVID_LEN);   /* revision 1.8: same computer, pairs by itself */
    send_ctrl(dst);
}

/* SPEC 8.3: a PROBE whose whole packet is exactly probe_size bytes. */
static void send_probe(member *m, uint64_t now)
{
    uint8_t v[2], pad[255] = { 0 };
    eta_put16(v, (uint16_t)m->probe_size);
    eta_ctrl_begin(cbuf, sizeof cbuf, ETA_T_PROBE, s.epoch);
    ADD(ETA_TAG_PROBE_SIZE, v, 2);
    uint32_t left = m->probe_size - ETA_CTRL_HDR - 4;
    while (left) {   /* each PAD costs 2 + n bytes; never leave 1, which nothing can fill */
        uint32_t n = left - 2 > 255 ? 255 : left - 2;
        if (left - (n + 2) == 1) n--;
        ADD(ETA_TAG_PAD, pad, (uint8_t)n);
        left -= n + 2;
    }
    send_ctrl(&m->peer);
    m->timer = now + 200 * MS;
}

static void send_open(member *m, uint64_t now)
{
    uint8_t gg[2], f = (uint8_t)cfg.fmt, r[4], mp[2], ppc = (uint8_t)m->ppc, cy[2];
    eta_put16(gg, m->gen); eta_put32(r, cfg.rate); eta_put16(mp, (uint16_t)m->max_packet); eta_put16(cy, (uint16_t)cfg.cycle_us);
    eta_ctrl_begin(cbuf, sizeof cbuf, ETA_T_OPEN, s.epoch);
    ADD(ETA_TAG_GENERATION, gg, 2);
    ADD(ETA_TAG_FORMAT, &f, 1);
    ADD(ETA_TAG_RATE, r, 4);
    ADD(ETA_TAG_MAX_PACKET, mp, 2);
    ADD(ETA_TAG_PACKETS_PER_CYCLE, &ppc, 1);
    ADD(ETA_TAG_CYCLE_US, cy, 2);
    if (!m->yielded) ADD(ETA_TAG_TAKEOVER, NULL, 0);   /* new audio wins the receiver (SPEC 1.7) */
    send_ctrl(&m->peer);
    m->timer = now + 200 * MS;
}

static void send_close(member *m, uint64_t now)
{
    uint8_t gg[2];
    eta_put16(gg, m->gen);
    eta_ctrl_begin(cbuf, sizeof cbuf, ETA_T_CLOSE, s.epoch);
    ADD(ETA_TAG_GENERATION, gg, 2);
    send_ctrl(&m->peer);
    m->timer = now + 200 * MS;
}

/* Revision 1.9 (SPEC 10.3): a follower holds the leader's lag. */
static void send_sync(member *m, int32_t target_ns)
{
    uint8_t gg[2], t[4];
    eta_put16(gg, m->gen);
    eta_put32(t, (uint32_t)target_ns);
    eta_ctrl_begin(cbuf, sizeof cbuf, ETA_T_SYNC, s.epoch);
    ADD(ETA_TAG_GENERATION, gg, 2);
    ADD(ETA_TAG_TARGET_LAG, t, 4);
    send_ctrl(&m->peer);
}

/* ---- the group ---- */

/* The clock follows the first member in the user's order that streams (SPEC 11.4). */
static int pick_leader(void)
{
    for (int i = 0; i < ng; i++) if (g[i].st == STREAMING) return i;
    return -1;
}

#if HAVE_DRV
/* The smallest level every paired receiver can do (revision 1.12). */
static uint32_t group_min_us(void)
{
    uint32_t us = 0;
    for (int i = 0; i < ng; i++) if (g[i].paired && g[i].buffer_min_us > us) us = g[i].buffer_min_us;
    return us ? us : ETA_BUFFER_MIN_MS * 1000;
}
#endif

/* SPEC 11.4: the leader holds the largest buffer level any member asked for. */
static uint32_t group_buffer_us(void)
{
    uint32_t us = 0;
    for (int i = 0; i < ng; i++) {
        uint32_t b = g[i].buffer_us ? g[i].buffer_us : ETA_TARGET_MS * 1000;
        if (g[i].paired && b > us) us = b;
    }
    return us ? us : ETA_TARGET_MS * 1000;
}

/* Formats every member with a DAC lists (a group plays one stream format). */
static void group_caps(void)
{
    bool first = true;
    s.caps.n = 0;
    for (int i = 0; i < ng; i++) {
        const eta_caps *c = &g[i].caps;
        if (!g[i].paired || !c->n) continue;
        if (first) { s.caps = *c; first = false; continue; }
        uint32_t k = 0;
        for (uint32_t a = 0; a < s.caps.n; a++)
            for (uint32_t b = 0; b < c->n; b++)
                if (s.caps.e[a].format == c->e[b].format && s.caps.e[a].rate == c->e[b].rate) { s.caps.e[k++] = s.caps.e[a]; break; }
        s.caps.n = k;
    }
}

static bool lists(const eta_caps *c, eta_format f, uint32_t rate)
{
    for (uint32_t i = 0; i < c->n; i++) if (c->e[i].format == f && c->e[i].rate == rate) return true;
    return false;
}

#if HAVE_DRV
static void unyield_all(void) { for (int i = 0; i < ng; i++) g[i].yielded = false; }
#endif

static void start_probe(member *m, uint64_t now)
{
    uint32_t sz = s.net.max_packet;   /* interface MTU; minus 48 on the UDP binding (SPEC 2.5) */
    if (cfg.max_packet && cfg.max_packet < sz) sz = cfg.max_packet;
    if (m->caps_max_packet < sz) sz = m->caps_max_packet;
    if (sz > ETA_MAX_PACKET) sz = ETA_MAX_PACKET;
    if (sz < ETA_MIN_PACKET) sz = ETA_MIN_PACKET;   /* the peer's MAX_PACKET is input: 24 would divide by zero */
    m->probe_size = sz;
    m->tries = 1;
    go(m, PROBING);
    send_probe(m, now);
}

static void start_open(member *m, uint64_t now)
{
    uint32_t payload = m->max_packet - ETA_AUDIO_HDR;
    m->ppc = eta_packets_per_cycle(cfg.rate, s.bpf, (uint16_t)payload, cfg.cycle_us);
    m->cap_frames = payload / s.bpf;
    if (m->ppc < 1 || m->ppc > 255) quit(1, "rate too high for this packet size (more than 255 packets per cycle)");
    m->gen = s.next_gen++;
    m->tries = 1;
    go(m, OPENING);
    send_open(m, now);
}

/* The cycle starts: every member that has answered OPEN starts at group position 0. */
static void start_group(uint64_t now)
{
    s.pos = 0;
    s.sent_ns = now;
    eta_clock_init(&s.clk, cfg.rate, s.saved_ppb, s.saved_integral);
    eta_clock_set_target_us(&s.clk, group_buffer_us());
    eta_lap_init(&s.cur, now, cfg.rate * ETA_MAC_RING_MS / 1000, cfg.rate, (eta_timebase){ 1, 1 });
    s.cur_ppb = s.clk.ppb;
    s.next = s.cur;
    eta_lap_next(&s.next, s.cur_ppb);
    s.next_report = now + 1000 * MS;
    s.streaming = true;
    s.first_ok = 0;
    s.leader = pick_leader();
    for (int i = 0; i < ng; i++) if (g[i].st == STREAMING) g[i].base = 0;
}

/* OPEN_OK: the member's stream starts at the group's present (SPEC 11.4). */
static void member_streams(member *m, uint64_t now)
{
    m->seq = 0;
    m->base = s.pos;
    m->underruns_seen = 0;
    m->busy_said = false;
    m->yielded = false;   /* we hold the receiver again */
    m->have_lag = false;
    m->join_at = now;
    fprintf(stderr, "%s: streaming generation %u: %u packets/cycle, max_packet %u%s\n", who(m), m->gen, m->ppc, m->max_packet,
            s.streaming ? ", joining the group" : "");
    go(m, STREAMING);
    if (!s.streaming && !s.first_ok) s.first_ok = now;
}

/* Stop the cycle, keeping the clock's offset for the next stream. close: CLOSE every member streaming. */
static void stop_group(uint64_t now, bool close)
{
    if (s.streaming) eta_clock_save(&s.clk, &s.saved_ppb, &s.saved_integral);
    s.streaming = false;
    s.first_ok = 0;
    s.leader = -1;
    for (int i = 0; i < ng; i++) {
        member *m = &g[i];
        if (m->st != STREAMING) continue;
        if (close) {
            m->tries = 1;
            go(m, CLOSING);
            send_close(m, now);
        } else {
            go(m, READY);
        }
    }
}

/* One member leaves the stream (an error, a lost link, a restart); the others play on. */
static void member_stop(member *m, uint64_t now, enum st next)
{
    (void)now;
    go(m, next);
    if (!s.streaming) return;
    int l = pick_leader();
    if (l < 0) {   /* nobody left to play to */
        eta_clock_save(&s.clk, &s.saved_ppb, &s.saved_integral);
        s.streaming = false;
        s.leader = -1;
    } else if (l != s.leader) {
        fprintf(stderr, "eta-send: %s now leads the group's clock\n", g[l].rx_name[0] ? g[l].rx_name : "the next receiver");
        s.leader = l;
        eta_clock_set_target_us(&s.clk, group_buffer_us());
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
        drv_read(cfg.fmt, buf, k, f - k);
        if (has_sound(buf, (size_t)k * s.bpf)) heard(now);
        f -= k;
    }
}
#endif

/* One cycle: the frames due by the timeline, read once from the source, then split over
 * each member's packets. Members take turns going first, and their packets interleave, so
 * no member's cycle-start packet is always later than another's (SPEC 11.4). */
static void send_cycle(uint64_t now)
{
    static uint8_t gbuf[255 * ETA_MAX_PACKET];   /* one cycle at most: 255 packets */
#if HAVE_DRV
    static uint8_t pbuf[255 * ETA_MAX_PACKET];
#endif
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
#if HAVE_DRV
    int64_t all = due;
#endif
    for (int i = 0; i < ng; i++)   /* what every member can carry this cycle; the rest waits for the next */
        if (g[i].st == STREAMING && due > (int64_t)g[i].ppc * g[i].cap_frames) due = (int64_t)g[i].ppc * g[i].cap_frames;
    uint32_t f = (uint32_t)due;
#if HAVE_DRV
    uint32_t owed = (uint32_t)(all - due > cfg.rate ? cfg.rate : all - due);   /* after a late wake-up: the backlog the next cycles send */
#endif
    bool eof = false;
    if (!f) {
#if HAVE_DRV
    } else if (s.playing) {   /* decoded samples in their own format; the wire's is at least as wide */
        uint32_t got = player_read(pbuf, f);
        if (got < f) { f = got; eof = true; }   /* the queue's end or a format change: timers() re-opens or closes */
        if (f && eta_convert(s.pfmt, cfg.fmt, pbuf, gbuf, f)) f = 0;
#endif
    } else if (s.src) {
        size_t got = fread(gbuf, s.bpf, f, s.src);
        if (got < f) { f = (uint32_t)got; eof = true; }
#ifdef _WIN32
    } else if (cfg.loopback) {
        loop_read(cfg.fmt, gbuf, f);
#endif
#if HAVE_DRV
    } else if (cfg.driver) {
        drv_read(cfg.fmt, gbuf, f, owed);
        if (has_sound(gbuf, (size_t)f * s.bpf)) heard(now);
#endif
    } else {
        eta_ts_fill(&s.ts, cfg.fmt, s.pos, f, gbuf);
    }

    uint32_t n[MAX_MEMBERS][255], off[MAX_MEMBERS] = { 0 }, most = 0;
    for (int i = 0; i < ng; i++)
        if (g[i].st == STREAMING) {
            eta_split(f, g[i].ppc, g[i].cap_frames, n[i]);
            if (g[i].ppc > most) most = g[i].ppc;
        }
    for (uint32_t p = 0; p < most; p++)
        for (int k = 0; k < ng; k++) {
            int i = (int)((s.cycles + (uint32_t)k) % (uint32_t)ng);
            member *m = &g[i];
            if (m->st != STREAMING || p >= m->ppc) continue;
            uint32_t fr = n[i][p];
            memcpy(abuf + ETA_AUDIO_HDR, gbuf + (size_t)off[i] * s.bpf, (size_t)fr * s.bpf);
            eta_audio_hdr h = { m->gen, (uint16_t)fr, m->seq++, p == 0 ? ETA_F_CYCLE_START : 0, s.pos - m->base + off[i] };
            eta_audio_hdr_write(abuf, &h);
            int r = net_tx_send(&s.net, &m->peer, abuf, ETA_AUDIO_HDR + (size_t)fr * s.bpf);
            if (r < 0) fprintf(stderr, "%s: audio send failed: %s\n", who(m), strerror(-r));
            off[i] += fr;
            s.packets++;
        }
    s.cycles++;
    s.pos += f;
    s.sent_ns = now;
    if ((eof && !s.playing) || (s.limit && s.pos >= s.limit) || stop) {
        s.finished = true;
        stop_group(now, true);
    }
}

/* ---- control packets in ---- */

/* Last value of each tag; list tags (VERSIONS, FORMATS) and WAITING (revision 1.8) joined (SPEC 6.2). */
typedef struct {
    const uint8_t *v[256];
    uint8_t n[256];
    uint8_t list[4][1280];
    size_t nlist[4];
} tlvs;

static int parse(const uint8_t *b, size_t len, tlvs *t)
{
    memset(t->v, 0, sizeof t->v);
    t->nlist[0] = t->nlist[1] = t->nlist[2] = t->nlist[3] = 0;
    size_t off = ETA_CTRL_HDR;
    uint8_t tag, vlen;
    const uint8_t *val;
    int r;
    while ((r = eta_ctrl_next_tlv(b, len, &off, &tag, &val, &vlen)) > 0) {
        t->v[tag] = val;
        t->n[tag] = vlen;
        int li = tag == ETA_TAG_VERSIONS ? 0 : tag == ETA_TAG_FORMATS ? 1 : tag == ETA_TAG_WAITING ? 2 : tag == ETA_TAG_OUTPUTS ? 3 : -1;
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
static bool new_epoch(member *m, uint16_t epoch)
{
    bool changed = m->have_peer_epoch && epoch != m->peer_epoch;
    m->have_peer_epoch = true;
    m->peer_epoch = epoch;
    if (changed) {
        fprintf(stderr, "%s: receiver restarted (new epoch)\n", who(m));
        m->max_packet = 0;
    }
    return changed;
}

/* The format to send, chosen from the formats every member lists (driver and loopback sources). */
static void choose_format(void)
{
    if (!(cfg.loopback || cfg.driver) || !s.caps.n || s.playing || s.streaming) return;
#if HAVE_DRV
    eta_phys ph = cfg.driver ? drv_get_format().phys : ETA_PHYS_F32;   /* loopback: a float mix */
    if (cfg.driver) {   /* the device's format now, not the one at startup */
        drv_format df = drv_get_format();
        if (df.known) cfg.rate = df.rate;
    }
#else
    eta_phys ph = ETA_PHYS_F32;
#endif
    eta_format w = eta_choose_wire(ph, cfg.rate, &s.caps);
    s.fmt_wait = !w && cfg.driver;
    if (s.fmt_wait) {   /* driver: Windows may switch format any time; wait for one the DAC takes */
        fprintf(stderr, "eta-send: the DAC%s doesn't take %u Hz; waiting for " HOST " to play at a rate it lists\n", ng > 1 ? "s" : "", cfg.rate);
    } else if (!w) {
        fprintf(stderr, "eta-send: the DAC%s don't take %u Hz. Set the Windows output to a rate listed:", ng > 1 ? "s" : "", cfg.rate);
        for (uint32_t i = 0; i < s.caps.n; i++) fprintf(stderr, " %s@%u", fmt_name(s.caps.e[i].format), s.caps.e[i].rate);
        quit(1, "");
    } else {
        if (w != cfg.fmt) fprintf(stderr, "eta-send: sending as %s at %u Hz\n", fmt_name((uint8_t)w), cfg.rate);
        cfg.fmt = w;
        s.bpf = eta_bytes_per_frame(w);
    }
}

/* Whether each member lists the format we send; one that doesn't sits out (alone, we stop). */
static void check_members(uint64_t now)
{
    for (int i = 0; i < ng; i++) {
        member *m = &g[i];
        if (!m->paired) continue;
        bool was = m->pair_ok;
        m->pair_ok = !s.fmt_wait && lists(&m->caps, cfg.fmt, cfg.rate);
        if (!m->pair_ok && m->caps.n && !s.fmt_wait && !s.playing && !cfg.player_only) {
            fprintf(stderr, "%s: receiver doesn't list %s at %u Hz. It lists:", who(m), fmt_name((uint8_t)cfg.fmt), cfg.rate);
            for (uint32_t k = 0; k < m->caps.n; k++) fprintf(stderr, " %s@%u", fmt_name(m->caps.e[k].format), m->caps.e[k].rate);
            if (ng == 1) quit(1, "");
            fprintf(stderr, "; it sits this stream out\n");
            snprintf(m->last_error, sizeof m->last_error, "doesn't list %s at %u Hz", fmt_name((uint8_t)cfg.fmt), cfg.rate);
        }
        if (was && !m->pair_ok && m->st == STREAMING) member_stop(m, now, READY);
    }
}

/* Revision 1.9: does a CAPS answer this member's selector (its NAME, or its DEVICE_ID in hex)? */
static bool selected(const member *m, const tlvs *t)
{
    if (!m->sel[0]) return true;
    if (has(t, ETA_TAG_NAME, 0) && strlen(m->sel) == t->n[ETA_TAG_NAME] && !memcmp(m->sel, t->v[ETA_TAG_NAME], t->n[ETA_TAG_NAME])) return true;
    if (!has(t, ETA_TAG_DEVICE_ID, ETA_DEVID_LEN)) return false;
    char hex[2 * ETA_DEVID_LEN + 1];
    eta_devid_hex(t->v[ETA_TAG_DEVICE_ID], hex);
    size_t k = strlen(m->sel);
    if (k < 8) return false;   /* an id prefix: 8 hex digits at least */
    for (size_t i = 0; i < k; i++) if (tolower((unsigned char)m->sel[i]) != hex[i]) return false;
    return true;
}

/* A receiver that answered but isn't a member, for `peers` and `group` (docs/status-socket.md). */
static void note_seen(const tlvs *t, const net_addr *src, uint64_t now)
{
    char id[80], nm[64];
    if (has(t, ETA_TAG_DEVICE_ID, ETA_DEVID_LEN)) eta_devid_hex(t->v[ETA_TAG_DEVICE_ID], id);
    else net_addr_str(src, id, sizeof id);
    snprintf(nm, sizeof nm, "%.*s", has(t, ETA_TAG_NAME, 0) ? t->n[ETA_TAG_NAME] : 0, has(t, ETA_TAG_NAME, 0) ? (const char *)t->v[ETA_TAG_NAME] : "");
    int i = 0;
    while (i < s.nseen && strcmp(s.seen[i].id, id)) i++;
    if (i == s.nseen) {
        if (s.nseen == (int)(sizeof s.seen / sizeof s.seen[0])) i = s.nseen - 1;
        else s.nseen++;
    }
    snprintf(s.seen[i].id, sizeof s.seen[i].id, "%s", id);
    snprintf(s.seen[i].name, sizeof s.seen[i].name, "%s", nm);
    s.seen[i].at = now;
}

static void on_caps(member *m, const tlvs *t, const net_addr *src, uint16_t epoch, uint64_t now)
{
    if (!memchr(t->list[0], ETA_VERSION, t->nlist[0])) return;
    bool has_id = has(t, ETA_TAG_DEVICE_ID, ETA_DEVID_LEN);
    if (!m->paired) {
        char a[80], hex[48] = "none (1.2: matched by address)";
        m->peer = *src;
        m->paired = true;
        m->have_peer_id = false;
        if (has_id) eta_devid_hex(t->v[ETA_TAG_DEVICE_ID], hex);
        fprintf(stderr, "eta-send: paired with %s \"%.*s\", device %s\n", net_addr_str(src, a, sizeof a),
                t->n[ETA_TAG_NAME], (const char *)t->v[ETA_TAG_NAME], hex);
    }
    if (has_id && !m->have_peer_id) {   /* from pairing, or a 1.2 receiver upgraded at the same address */
        memcpy(m->peer_id, t->v[ETA_TAG_DEVICE_ID], ETA_DEVID_LEN);
        m->have_peer_id = true;
    }
    snprintf(m->rx_name, sizeof m->rx_name, "%.*s", t->n[ETA_TAG_NAME], t->v[ETA_TAG_NAME] ? (const char *)t->v[ETA_TAG_NAME] : "");
    snprintf(m->dac_name, sizeof m->dac_name, "%.*s", t->n[ETA_TAG_DAC_NAME], t->v[ETA_TAG_DAC_NAME] ? (const char *)t->v[ETA_TAG_DAC_NAME] : "");
    m->last_error[0] = 0;
    bool restarted = new_epoch(m, epoch);
    m->caps_max_packet = eta_get16(t->v[ETA_TAG_MAX_PACKET]);
    m->buffer_us = eta_buffer_caps(t->v[ETA_TAG_BUFFER_MS], t->n[ETA_TAG_BUFFER_MS], t->v[ETA_TAG_BUFFER_US], t->n[ETA_TAG_BUFFER_US], &m->buffer_min_us);
    eta_clock_set_target_us(&s.clk, group_buffer_us());   /* SPEC 10.2, 11.4: aim for the largest level asked */
    m->n_rx_wait = 0;   /* revision 1.8: senders waiting to pair, for ETA Player's Allow (`rx pair <id>`) */
    for (size_t i = 0; i + ETA_DEVID_LEN + 1 <= t->nlist[2] && m->n_rx_wait < 4;) {
        size_t nl = t->list[2][i + ETA_DEVID_LEN];
        if (nl > 40 || i + ETA_DEVID_LEN + 1 + nl > t->nlist[2]) break;
        eta_devid_hex(t->list[2] + i, m->rx_wait[m->n_rx_wait].id);
        memcpy(m->rx_wait[m->n_rx_wait].name, t->list[2] + i + ETA_DEVID_LEN + 1, nl);
        m->rx_wait[m->n_rx_wait++].name[nl] = 0;
        i += ETA_DEVID_LEN + 1 + nl;
    }
    m->n_rx_out = 0;   /* revision 1.5: flags (1), id length (1), id, name length (1), name; for `rx output` and eta-tui's o */
    for (size_t i = 0; i + 3 <= t->nlist[3] && m->n_rx_out < 8;) {
        size_t il = t->list[3][i + 1];
        if (il > 64 || i + 3 + il > t->nlist[3]) break;
        size_t nl = t->list[3][i + 2 + il];
        if (nl > 40 || i + 3 + il + nl > t->nlist[3]) break;
        m->rx_out[m->n_rx_out].flags = t->list[3][i];
        memcpy(m->rx_out[m->n_rx_out].id, t->list[3] + i + 2, il);
        m->rx_out[m->n_rx_out].id[il] = 0;
        memcpy(m->rx_out[m->n_rx_out].name, t->list[3] + i + 3 + il, nl);
        m->rx_out[m->n_rx_out++].name[nl] = 0;
        i += 3 + il + nl;
    }
    m->caps.n = 0;
    for (size_t i = 0; i + 5 <= t->nlist[1] && m->caps.n < ETA_CAPS_MAX; i += 5)
        m->caps.e[m->caps.n++] = (eta_cap_entry){ t->list[1][i], eta_get32(t->list[1] + i + 1) };
    group_caps();
    choose_format();
    check_members(now);
    if (!m->pair_ok && !s.fmt_wait && !s.playing && !m->caps.n) fprintf(stderr, "%s: receiver has no DAC; waiting\n", who(m));
    m->last_status = now;   /* CAPS re-arms T_STATUS like STATUS (SPEC 12.1 FAULT row) */
    if (restarted) send_hello(&m->peer);   /* a restarted receiver relearns our name and HOST_ID (revision 1.8) only from HELLO */
    if (restarted) {
        if (m->st == STREAMING) member_stop(m, now, READY);
        else go(m, READY);
    } else if (m->st == DISCOVERING || m->st == FAULT) {
        go(m, READY);
    }
}

static void on_status(member *m, const tlvs *t, uint16_t epoch, uint64_t now)
{
    if (!has(t, ETA_TAG_STATE, 1) || !has(t, ETA_TAG_OUTPUT_RUNNING, 1)) { s.dropped++; return; }
    m->rstate = t->v[ETA_TAG_STATE][0];
    bool streaming = m->rstate == ETA_ST_STREAMING;
    if (streaming && !(has(t, ETA_TAG_GENERATION, 2) && has(t, ETA_TAG_PLAYED_POS, 8) && has(t, ETA_TAG_COUNTERS, 24) &&
                       has(t, ETA_TAG_OUTPUT_DELAY, 4) && has(t, ETA_TAG_RING_LEVEL, 4))) { s.dropped++; return; }
    m->status_armed = true;
    m->last_status = now;
    if (new_epoch(m, epoch) && m->st != CLOSING && m->st != DISCOVERING) {
        if (m->st == STREAMING) member_stop(m, now, READY);
        else go(m, READY);
        return;
    }
    if (m->st == FAULT) { go(m, READY); return; }
    /* closed once it isn't playing our stream: another sender may have taken it at once (SPEC 12.1) */
    if (m->st == CLOSING && (!streaming || eta_get16(t->v[ETA_TAG_GENERATION]) != m->gen)) { go(m, READY); return; }
    if (m->st == STREAMING && m->rstate == ETA_ST_IDLE && now - m->join_at > 300 * MS) {
        /* the receiver ended our stream (`output` switched its DACs, T_IDLE, a restart we missed): open a new one at
         * once rather than at the next track, as the Mac's etad does (SPEC 12.1) */
        fprintf(stderr, "%s: receiver is IDLE but we are streaming; opening a new stream\n", who(m));
        m->yielded = true;   /* no TAKEOVER: if another sender got it first (its TAKEN_OVER to us late or lost), we get BUSY and wait */
        member_stop(m, now, READY);
        return;
    }
    if (m->st != STREAMING || !streaming || eta_get16(t->v[ETA_TAG_GENERATION]) != m->gen) return;

    for (int i = 0; i < 6; i++) m->counters[i] = eta_get32(t->v[ETA_TAG_COUNTERS] + 4 * i);
    m->rx_running = t->v[ETA_TAG_OUTPUT_RUNNING][0];
    m->have_lag = has(t, ETA_TAG_SYNC_LAG, 8);   /* revision 1.9 */
    if (m->have_lag) {
        m->lag_ns = (int32_t)eta_get32(t->v[ETA_TAG_SYNC_LAG]);
        m->slips = eta_get32(t->v[ETA_TAG_SYNC_LAG] + 4);
        m->lag_at = now;
    }
    if (!s.streaming || m != &g[s.leader]) return;   /* the clock follows the leader's DAC only */
    if (m->counters[3] != m->underruns_seen) {   /* receiver underrun: pause integration */
        m->underruns_seen = m->counters[3];
        eta_clock_underrun(&s.clk);
    }
    eta_clock_on_status(&s.clk, eta_clock_sent(&s.clk, s.pos, s.sent_ns, now, cfg.cycle_us) - m->base, eta_get64(t->v[ETA_TAG_PLAYED_POS]), m->rx_running, now);
}

static void on_error(member *m, const tlvs *t, uint64_t now)
{
    if (!has(t, ETA_TAG_ERROR_CODE, 2)) { s.dropped++; return; }
    uint16_t code = eta_get16(t->v[ETA_TAG_ERROR_CODE]);
    fprintf(stderr, "%s: receiver ERROR 0x%04x %.*s\n", who(m), code,
            has(t, ETA_TAG_ERROR_TEXT, 0) ? t->n[ETA_TAG_ERROR_TEXT] : 0, (const char *)t->v[ETA_TAG_ERROR_TEXT]);
    switch (code) {
    case ETA_ERR_UNSUPPORTED_VERSION:
        if (ng == 1) quit(1, "no protocol version in common");
        snprintf(m->last_error, sizeof m->last_error, "no protocol version in common");
        m->pair_ok = false;
        if (m->st == STREAMING) member_stop(m, now, READY);
        break;
    case ETA_ERR_NOT_PAIRED:
        snprintf(m->last_error, sizeof m->last_error, "receiver is paired with another sender: pair this PC from the receiver");
        if (!cfg.driver && ng == 1) quit(1, "receiver is paired with another sender (eta-rx --unpair clears it)");
        if (m->st == STREAMING) member_stop(m, now, DISCOVERING);   /* driver or group: run on, so pairing from the receiver just works */
        m->paired = false;
        m->have_peer_id = false;
        go(m, DISCOVERING);
        break;
    case ETA_ERR_UNSUPPORTED_FORMAT:
        if (ng == 1) quit(1, "receiver refused the format");
        snprintf(m->last_error, sizeof m->last_error, "refused %s at %u Hz", fmt_name((uint8_t)cfg.fmt), cfg.rate);
        m->pair_ok = false;   /* until its next CAPS */
        if (m->st == STREAMING) member_stop(m, now, READY); else go(m, READY);
        break;
    case ETA_ERR_NO_DAC:              m->pair_ok = false; if (m->st == STREAMING) member_stop(m, now, READY); else go(m, READY); break;
    case ETA_ERR_BUSY:   /* another paired sender is playing: wait, then try again */
        if (m->st != OPENING) break;   /* only ever a reply to OPEN */
        if (!m->busy_said) fprintf(stderr, "%s: the receiver is playing from another sender; waiting\n", who(m));
        m->busy_said = true;
        m->retry_at = now + 1000 * MS;
        go(m, READY);
        break;
    case ETA_ERR_TAKEN_OVER:   /* SPEC 1.7: another sender's new audio has the receiver */
        if (m->st != STREAMING && m->st != OPENING) break;
        fprintf(stderr, "%s: another sender started playing; we resume when it stops\n", who(m));
        snprintf(m->last_error, sizeof m->last_error, "another sender took over the receiver");
        m->yielded = true;
        m->retry_at = now + 1000 * MS;
        if (m->st == STREAMING) member_stop(m, now, READY); else go(m, READY);
        break;
    case ETA_ERR_BAD_PACKET_SIZE:     /* SPEC 9.1: re-probe; a receiver before 1.6 only takes the 500 us cycle */
        if (cfg.cycle_us != ETA_CYCLE_US && s.streaming) {   /* the group's cycle is fixed while it plays */
            snprintf(m->last_error, sizeof m->last_error, "needs the 500 us cycle (older than revision 1.6)");
            m->pair_ok = false;
            go(m, READY);
            break;
        }
        if (cfg.cycle_us != ETA_CYCLE_US) {
            fprintf(stderr, "%s: the receiver refused a %u us cycle (older than revision 1.6?): using 500\n", who(m), cfg.cycle_us);
            cfg.cycle_us = ETA_CYCLE_US;
        }
        m->max_packet = 0;
        if (m->st == STREAMING) member_stop(m, now, READY); else go(m, READY);
        break;
    case ETA_ERR_BAD_SETTING:   /* SPEC 7.4: our SET (rx buffer, rx output, rx pair) was refused; nothing changed, the stream plays on */
        snprintf(m->last_error, sizeof m->last_error, "receiver refused the setting: %.*s",
                 has(t, ETA_TAG_ERROR_TEXT, 0) ? (int)t->n[ETA_TAG_ERROR_TEXT] : 0, (const char *)t->v[ETA_TAG_ERROR_TEXT]);
        break;
    default:                          if (m->st == STREAMING) member_stop(m, now, FAULT); else go(m, FAULT); break;
    }
}

/* SPEC 11.1: the paired receiver's CAPS came from another address (it moved
 * interface or binding, or restarted elsewhere). Answer there from now on;
 * any stream on the old path is over (the receiver ends it), so open a new
 * one, probing again: the new path may carry a different packet size. */
static void move_peer(member *m, const net_addr *src, uint64_t now)
{
    char a[80], b[80];
    fprintf(stderr, "%s: receiver moved: %s -> %s\n", who(m), net_addr_str(&m->peer, a, sizeof a), net_addr_str(src, b, sizeof b));
    m->peer = *src;
    m->max_packet = 0;
    if (m->st == STREAMING) member_stop(m, now, READY);
    else if (m->st != DISCOVERING && m->st != FAULT) go(m, READY);   /* on_caps takes DISCOVERING and FAULT to READY */
}

static void on_packet(const uint8_t *b, int len, const net_addr *src, uint64_t now)
{
    eta_ctrl_hdr h;
    tlvs t;
    if (len < 4 || b[0] != ETA_MAGIC0 || b[1] != ETA_MAGIC1) return;   /* not ours: drop silently */
    if (eta_ctrl_hdr_read(b, (size_t)len, &h) || parse(b, (size_t)len, &t) < 0) { s.dropped++; return; }
    /* SPEC 11.1: recognise each receiver by DEVICE_ID when it sent one, else by address */
    bool caps_id = h.type == ETA_T_CAPS && has(&t, ETA_TAG_DEVICE_ID, ETA_DEVID_LEN);
    member *m = NULL;
    for (int i = 0; i < ng && !m; i++)
        if (g[i].paired && caps_id && g[i].have_peer_id && !memcmp(t.v[ETA_TAG_DEVICE_ID], g[i].peer_id, ETA_DEVID_LEN)) m = &g[i];
    if (m && !net_addr_same(src, &m->peer)) move_peer(m, src, now);
    for (int i = 0; i < ng && !m; i++)
        if (g[i].paired && net_addr_same(src, &g[i].peer)) {
            if (caps_id && g[i].have_peer_id) {
                /* its address with another DEVICE_ID. The same NAME: the receiver was set up again (a new card, a
                 * lost state directory), so take the new ID (SPEC 11.1). Another name: another device lives there now. */
                size_t nl = has(&t, ETA_TAG_NAME, 0) ? t.n[ETA_TAG_NAME] : 0;
                if (nl && nl < sizeof g[i].rx_name && strlen(g[i].rx_name) == nl && !memcmp(g[i].rx_name, t.v[ETA_TAG_NAME], nl)) {
                    fprintf(stderr, "%s: %s was set up again: paired with its new identity\n", who(&g[i]), g[i].rx_name);
                    g[i].have_peer_id = false;   /* on_caps stores the new one */
                } else {
                    static const char why[] = "another receiver answers at the paired one's address: unpair, then pair again";
                    if (strcmp(g[i].last_error, why)) fprintf(stderr, "%s: %s\n", who(&g[i]), why);
                    snprintf(g[i].last_error, sizeof g[i].last_error, "%s", why);   /* until the CAPS that pairs it */
                    s.dropped++;
                    return;
                }
            }
            m = &g[i];
        }
    if (!m && h.type == ETA_T_CAPS) {   /* a receiver answering HELLO: the first member waiting for one like it */
        for (int i = 0; i < ng && !m; i++) if (!g[i].paired && selected(&g[i], &t)) m = &g[i];
        if (!m && has(&t, ETA_TAG_NAME, 0)) note_seen(&t, src, now);
    }
    if (!m) { s.dropped++; return; }
    m->peer.port = src->port;   /* UDP: answer the port it last used; identity ignores it */
    switch (h.type) {
    case ETA_T_CAPS:
        if (has(&t, ETA_TAG_VERSIONS, 0) && has(&t, ETA_TAG_NAME, 0) && has(&t, ETA_TAG_FORMATS, 0) &&
            has(&t, ETA_TAG_MAX_PACKET, 2) && has(&t, ETA_TAG_STATE, 1)) on_caps(m, &t, src, h.epoch, now);
        else s.dropped++;
        break;
    case ETA_T_STATUS:
        on_status(m, &t, h.epoch, now);
        break;
    case ETA_T_PROBE_OK:
        if (m->st == PROBING && has(&t, ETA_TAG_PROBE_SIZE, 2) && eta_get16(t.v[ETA_TAG_PROBE_SIZE]) == m->probe_size) {
            m->max_packet = m->probe_size;
            start_open(m, now);
        }
        break;
    case ETA_T_OPEN_OK:
        if (m->st == OPENING && has(&t, ETA_TAG_GENERATION, 2) && eta_get16(t.v[ETA_TAG_GENERATION]) == m->gen) member_streams(m, now);
        break;
    case ETA_T_ERROR:
        on_error(m, &t, now);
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
        if (!s.streaming && df.known && s.caps.n) {   /* between streams: follow Windows' format */
            eta_format w = eta_choose_wire(df.phys, df.rate, &s.caps);
            if (w && (s.fmt_wait || w != cfg.fmt || df.rate != cfg.rate)) {
                fprintf(stderr, "eta-send: " HOST " plays at %u Hz: sending as %s\n", df.rate, fmt_name((uint8_t)w));
                cfg.rate = df.rate;
                cfg.fmt = w;
                s.bpf = eta_bytes_per_frame(w);
                s.fmt_wait = false;
                check_members(now);
            } else if (!w && !s.fmt_wait) {   /* after the player's stream, too: never the device's sound in another format */
                s.fmt_wait = true;
                check_members(now);
            }
        }
    }
    return s.drv_playing;
}

/* JSON string: valid UTF-8 kept, quotes and backslashes escaped, control characters and invalid bytes '?'. */
static const char *jstr(const char *in, char *out, size_t cap)
{
    size_t k = 0;
    out[k++] = '"';
    for (; *in && k + 3 < cap; in++) {
        unsigned char c = (unsigned char)*in;
        int u = c >= 0x80 ? eta_utf8_len((const unsigned char *)in) : 1;
        if (c == '"' || c == '\\') { out[k++] = '\\'; out[k++] = (char)c; }
        else if (c >= 0x80 && u && k + (size_t)u + 2 < cap) { memcpy(out + k, in, (size_t)u); k += (size_t)u; in += u - 1; }
        else out[k++] = c >= 0x20 && c < 0x7f ? (char)c : '?';
    }
    out[k++] = '"';
    out[k] = 0;
    return out;
}

/* The member shown at the top level of `status`: the leader, else the first. */
static member *shown(void) { return s.leader >= 0 ? &g[s.leader] : &g[0]; }

/* Snapshots for the status socket (docs/status-socket.md, sender role). */
static void publish_status(uint64_t now)
{
    static const char *const physname[] = { "S16", "S24_3", "S24_4", "S32", "float", "DSD" };
    static char st[16384], pe[8192];
    char in[512], peer[80] = "", a[160], b[160], c[160], d[200], e[160], pl[1200];
    member *m = shown();
    if (m->paired) net_addr_str(&m->peer, peer, sizeof peer);
    drv_format df = cfg.driver ? drv_get_format() : (drv_format){ 0 };
    drv_stats ds = cfg.driver ? drv_get_stats() : (drv_stats){ 0 };
    bool streaming = s.streaming && m->st == STREAMING;
    int n = snprintf(st, sizeof st,
        "{\"ok\":true,\"version\":1,\"role\":\"sender\",\"state\":\"%s\",\"interface\":%s,\"interface_mode\":%s,"
        "\"paired\":%s,\"peer\":%s,\"receiver\":%s,\"dac\":%s,\"device_format\":\"%s\",\"rate\":%u,"
        "\"sender_mode\":\"%s\",\"io_running\":%s,\"playing\":%s,\"bit_perfect\":%s,\"source\":\"%s\",",
        stname[m->st], jstr(cfg.iface, a, sizeof a), jstr(cfg.iface, b, sizeof b), m->paired ? "true" : "false",
        jstr(peer, c, sizeof c), jstr(m->rx_name, d, sizeof d), jstr(m->dac_name, e, sizeof e),
        s.playing ? physname[s.pfmt] : cfg.driver && df.known ? physname[df.phys] : "?", cfg.rate, mode_names[s.mode],
        s.playing || (cfg.driver && df.running) ? "true" : "false", s.playing && streaming ? "true" : "false",
        s.playing || (cfg.driver && df.known && df.phys != ETA_PHYS_F32) ? "true" : "false",
        s.playing ? "ETA player" : cfg.driver ? (df.running ? HOST " (ETA driver)" : "idle (ETA driver)") : cfg.loopback ? "loopback capture" : cfg.file ? "file" : "test signal");
    n += snprintf(st + n, sizeof st - (size_t)n,
        "\"cycle_us\":%u,\"cycle_setting_us\":%u,\"dsd\":\"%s\",\"wire_format\":%s,\"max_packet\":%u,\"packets_per_cycle\":%u,\"generation\":%u,\"ppm\":%.2f,\"level_ms\":%.2f,\"buffer_ms\":%g,\"buffer_min_ms\":%g,"
        "\"gaps\":%u,\"late_cycles\":%llu,\"underruns\":%u,\"packets\":%llu,\"overwrites\":0,\"late_io\":0,\"dropped\":%llu,",
        cfg.cycle_us, cfg.cycle_set, dsd_names[cfg.dsd], streaming ? jstr(fmt_name((uint8_t)cfg.fmt), a, sizeof a) : "null", m->max_packet, streaming ? m->ppc : 0, m->gen,
        s.clk.ppb / 1000.0, streaming ? eta_clock_level_ms(&s.clk) : 0.0, group_buffer_us() / 1000.0, group_min_us() / 1000.0, m->counters[0], (unsigned long long)s.late_cycles,
        m->counters[3], (unsigned long long)s.packets, (unsigned long long)s.dropped);
    const char *err = s.last_error[0] ? s.last_error : m->last_error;
    if (err[0]) n += snprintf(st + n, sizeof st - (size_t)n, "\"last_error\":%s,", jstr(err, a, sizeof a));
    if (cfg.driver)
        n += snprintf(st + n, sizeof st - (size_t)n, "\"driver\":{\"level_ms\":%.2f,\"silent\":%llu,\"resyncs\":%llu},",
                      ds.level_ms, (unsigned long long)ds.silent, (unsigned long long)ds.resyncs);
    player_json(pl, sizeof pl);
    n += snprintf(st + n, sizeof st - (size_t)n, "\"player\":%s,", pl);
    {   /* the first receiver's (revision 1.5, 1.8): `rx output` and `rx pair` go to it */
        const member *r = &g[0];
        n += snprintf(st + n, sizeof st - (size_t)n, "\"rx_waiting\":[");
        for (int i = 0; i < r->n_rx_wait; i++)
            n += snprintf(st + n, sizeof st - (size_t)n, "%s{\"id\":\"%s\",\"name\":%s}", i ? "," : "", r->rx_wait[i].id, jstr(r->rx_wait[i].name, d, sizeof d));
        n += snprintf(st + n, sizeof st - (size_t)n, "],\"rx_outputs\":[");
        for (int i = 0; i < r->n_rx_out; i++)
            n += snprintf(st + n, sizeof st - (size_t)n, "%s{\"id\":%s,\"name\":%s,\"current\":%s,\"leader\":%s}", i ? "," : "",
                          jstr(r->rx_out[i].id, a, sizeof a), jstr(r->rx_out[i].name, d, sizeof d),
                          r->rx_out[i].flags & 1 ? "true" : "false", r->rx_out[i].flags & 2 ? "true" : "false");   /* leader: revision 1.10 */
        n += snprintf(st + n, sizeof st - (size_t)n, "],");
    }
    /* revision 1.9: every member of the group, in order (the leader leads the clock); null for one receiver */
    if (ng > 1) {
        const member *L = s.leader >= 0 ? &g[s.leader] : NULL;
        bool lead_lag = L && L->have_lag && now - L->lag_at < 500 * MS;
        n += snprintf(st + n, sizeof st - (size_t)n, "\"group\":[");
        for (int i = 0; i < ng; i++) {
            const member *x = &g[i];
            char id[80] = "";
            if (x->have_peer_id) eta_devid_hex(x->peer_id, id); else if (x->paired) net_addr_str(&x->peer, id, sizeof id);
            bool lag = x->have_lag && now - x->lag_at < 500 * MS;
            n += snprintf(st + n, sizeof st - (size_t)n,
                "%s{\"select\":%s,\"id\":%s,\"name\":%s,\"dac\":%s,\"state\":\"%s\",\"role\":\"%s\",\"lag_ms\":",
                i ? "," : "", jstr(x->sel, a, sizeof a), x->paired ? jstr(id, b, sizeof b) : "null", jstr(x->rx_name, c, sizeof c),
                jstr(x->dac_name, d, sizeof d), stname[x->st], x == L ? "leader" : x->st == STREAMING ? "follower" : "waiting");
            n += lag ? snprintf(st + n, sizeof st - (size_t)n, "%.3f", x->lag_ns * 1e-6) : snprintf(st + n, sizeof st - (size_t)n, "null");
            n += snprintf(st + n, sizeof st - (size_t)n, ",\"sync_error_us\":");
            n += lag && lead_lag && x != L ? snprintf(st + n, sizeof st - (size_t)n, "%.1f", (x->lag_ns - L->lag_ns) * 1e-3)
                                           : snprintf(st + n, sizeof st - (size_t)n, x == L && lag ? "0" : "null");
            n += snprintf(st + n, sizeof st - (size_t)n, ",\"slips\":%u,\"gaps\":%u,\"underruns\":%u,\"last_error\":%s}",
                          x->slips, x->counters[0], x->counters[3], x->last_error[0] ? jstr(x->last_error, e, sizeof e) : "null");
        }
        n += snprintf(st + n, sizeof st - (size_t)n, "],");
    } else {
        n += snprintf(st + n, sizeof st - (size_t)n, "\"group\":null,");
    }
    snprintf(st + n, sizeof st - (size_t)n,
        "\"rx\":{\"state\":%u,\"output_running\":%s,\"gaps\":%u,\"late\":%u,\"too_far\":%u,\"underruns\":%u}}",
        m->rstate, m->rx_running ? "true" : "false", m->counters[0], m->counters[1], m->counters[2], m->counters[3]);
    /* peers: the paired receiver(s), and receivers heard that aren't members (pick them with `group`) */
    n = m->paired ? snprintf(pe, sizeof pe, "{\"ok\":true,\"paired\":{\"id\":%s,\"mac\":\"\",\"name\":%s},\"group\":[",
                             jstr(peer, a, sizeof a), jstr(m->rx_name, b, sizeof b))
                  : snprintf(pe, sizeof pe, "{\"ok\":true,\"paired\":null,\"group\":[");
    for (int i = 0, k = 0; i < ng; i++) {
        if (!g[i].paired) continue;
        char id[80];
        if (g[i].have_peer_id) eta_devid_hex(g[i].peer_id, id); else net_addr_str(&g[i].peer, id, sizeof id);
        n += snprintf(pe + n, sizeof pe - (size_t)n, "%s{\"id\":%s,\"name\":%s}", k++ ? "," : "", jstr(id, a, sizeof a), jstr(g[i].rx_name, b, sizeof b));
    }
    n += snprintf(pe + n, sizeof pe - (size_t)n, "],\"seen\":[");
    for (int i = 0, k = 0; i < s.nseen; i++) {
        if (now - s.seen[i].at > 60000 * MS) continue;
        n += snprintf(pe + n, sizeof pe - (size_t)n, "%s{\"id\":%s,\"mac\":\"\",\"name\":%s,\"detail\":\"\",\"status\":\"available\",\"last_seen_s\":%.1f}",
                      k++ ? "," : "", jstr(s.seen[i].id, a, sizeof a), jstr(s.seen[i].name, b, sizeof b), (double)(now - s.seen[i].at) * 1e-9);
    }
    snprintf(pe + n, sizeof pe - (size_t)n, "]}");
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
    stop_group(now, true);
    check_members(now);
}
#endif

#if HAVE_DRV
/* A saved setting (cycle_us, dsd, group) next to the DEVICE_ID: the service's state directory, or ~/.local/state/eta. */
static const char *state_path(const char *name)
{
    static char p[1024];
#ifdef _WIN32
    const char *base = getenv("LOCALAPPDATA");
    snprintf(p, sizeof p, "%s\\ETA\\%s", base ? base : ".", name);
#elif defined(__APPLE__)   /* eta-bae: beside the DEVICE_ID file, in BAE's own folder (baed runs as nobody) */
    const char *f = cfg.device_id_file ? cfg.device_id_file : "./x", *sl = strrchr(f, '/');
    snprintf(p, sizeof p, "%.*s/%s", sl ? (int)(sl - f) : 1, sl ? f : ".", name);
#else
    const char *xdg = getenv("XDG_STATE_HOME"), *home = getenv("HOME");
    if (xdg && *xdg) snprintf(p, sizeof p, "%s/eta/%s", xdg, name);
    else snprintf(p, sizeof p, "%s/.local/state/eta/%s", home ? home : ".", name);
#endif
    return p;
}

/* `dsd <mode>` from ETA Player or eta-tui: saved, as the Mac's etad does; from the next DSD track. */
static void set_dsd(int mode)
{
    FILE *f = fopen(state_path("dsd"), "w");
    if (f) { fprintf(f, "%s\n", dsd_names[mode]); fclose(f); }
    cfg.dsd = mode;
    player_dsd_changed();
    fprintf(stderr, "eta-send: dsd %s (from the next track)\n", dsd_names[mode]);
}

#endif

/* Revision 1.9: the receivers to play to, comma-separated (NAME or DEVICE_ID hex), the first leading
 * the clock. "" = one receiver, the first to answer, as before groups. */
static int set_group(const char *list, uint64_t now)
{
    char sel[MAX_MEMBERS][65];
    int k = 0;
    for (const char *p = list; *p; ) {
        const char *e = strchr(p, ',');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        while (len && (*p == ' ')) { p++; len--; }
        while (len && p[len - 1] == ' ') len--;
        if (len) {
            if (k == MAX_MEMBERS || len >= sizeof sel[0]) return -1;
            memcpy(sel[k], p, len);
            sel[k++][len] = 0;
        }
        if (!e) break;
        p = e + 1;
    }
    if (!k) sel[k++][0] = 0;
    stop_group(now, true);
    member old[MAX_MEMBERS];
    int nold = ng;
    memcpy(old, g, sizeof old);
    for (int i = 0; i < k; i++) {   /* a receiver already in the group keeps its session */
        int j = 0;
        while (j < nold && strcmp(old[j].sel, sel[i])) j++;
        if (j < nold) { g[i] = old[j]; old[j].sel[0] = 1; }
        else { memset(&g[i], 0, sizeof g[i]); snprintf(g[i].sel, sizeof g[i].sel, "%.64s", sel[i]); g[i].st = DISCOVERING; }
    }
    for (int j = 0; j < nold; j++)
        if (old[j].sel[0] != 1 && old[j].st == CLOSING) send_close(&old[j], now);   /* leaving: one more CLOSE, then forgotten */
    ng = k;
    s.leader = -1;
    group_caps();
    fprintf(stderr, "eta-send: %s", ng > 1 ? "group:" : "one receiver");
    for (int i = 0; i < ng && ng > 1; i++) fprintf(stderr, "%s %s", i ? "," : "", g[i].sel);
    fprintf(stderr, "\n");
    return 0;
}

#if HAVE_DRV
/* `cycle <us>` from eta-tui or the ETA tab: saved; a stream reopens at it (fixed per stream, SPEC 8.2). */
static void set_cycle(uint64_t now, uint32_t us)
{
    if (us * 2 > group_buffer_us()) { snprintf(s.last_error, sizeof s.last_error, "cycle: the %g ms buffer needs half that or less", group_buffer_us() / 1000.0); return; }
    s.last_error[0] = 0;
    FILE *f = fopen(state_path("cycle_us"), "w");
    if (f) { fprintf(f, "%u\n", us); fclose(f); }
    bool changed = us != cfg.cycle_us;
    cfg.cycle_us = cfg.cycle_set = us;
    fprintf(stderr, "eta-send: send cycle %u us\n", us);
    if (changed && s.streaming) stop_group(now, true);
}

/* `rx buffer <ms>`: SET to every paired receiver (SPEC 7.4); each answers with CAPS or ERROR BAD_SETTING. */
static void rx_set_buffer(uint32_t us)
{
    bool any = false;
    uint8_t bv[4], tag;
    uint8_t bn = (uint8_t)eta_buffer_set(us, bv, &tag);
    if (us < group_min_us()) { snprintf(s.last_error, sizeof s.last_error, "rx buffer: the receiver's smallest is %g ms", group_min_us() / 1000.0); return; }
    if (us < 2 * cfg.cycle_us) { snprintf(s.last_error, sizeof s.last_error, "rx buffer: %g ms needs a send cycle of half that or less", us / 1000.0); return; }
    for (int i = 0; i < ng; i++) {
        if (!g[i].paired) continue;
        eta_ctrl_begin(cbuf, sizeof cbuf, ETA_T_SET, s.epoch);
        ADD(tag, bv, bn);
        send_ctrl(&g[i].peer);
        any = true;
    }
    if (!any) { snprintf(s.last_error, sizeof s.last_error, "rx buffer: no receiver connected"); return; }
    s.last_error[0] = 0;
    fprintf(stderr, "eta-send: asked for a %g ms buffer\n", us / 1000.0);
}

/* `rx output <id> [<id>...]`: SET with one OUTPUT_ID each, in order, to the first receiver (SPEC 7.4):
 * ids are its rx_outputs. Several play in sync, the first leading (revision 1.10). */
static void rx_set_output(const char *ids)
{
    member *m = &g[0];
    if (!m->paired) { snprintf(s.last_error, sizeof s.last_error, "rx output: no receiver connected"); return; }
    eta_ctrl_begin(cbuf, sizeof cbuf, ETA_T_SET, s.epoch);
    for (const char *p = ids; *p;) {
        p += strspn(p, " ");
        size_t l = strcspn(p, " ");
        if (!l) break;
        ADD(ETA_TAG_OUTPUT_ID, p, (uint8_t)l);   /* status.c checked: up to 4, each under 65 bytes */
        p += l;
    }
    send_ctrl(&m->peer);
    s.last_error[0] = 0;
    fprintf(stderr, "eta-send: asked %s for output %s\n", m->rx_name[0] ? m->rx_name : "the receiver", ids);
}

/* `rx pair <id>`: let a sender in rx_waiting pair with our first receiver (SET PAIR_ID, revision 1.8); CAPS or ERROR BAD_SETTING follows. */
static void rx_pair(const char *hex)
{
    if (!g[0].paired) { snprintf(s.last_error, sizeof s.last_error, "rx pair: no receiver connected"); return; }
    uint8_t id[ETA_DEVID_LEN];
    for (int i = 0; i < ETA_DEVID_LEN; i++) {
        unsigned v = 0;
        sscanf(hex + 2 * i, "%2x", &v);   /* status.c checked the 32 hex digits */
        id[i] = (uint8_t)v;
    }
    eta_ctrl_begin(cbuf, sizeof cbuf, ETA_T_SET, s.epoch);
    ADD(ETA_TAG_PAIR_ID, id, ETA_DEVID_LEN);
    send_ctrl(&g[0].peer);
    fprintf(stderr, "eta-send: asked the receiver to pair sender %s\n", hex);
}
#endif

#if HAVE_DRV
/* The player's track that is due, in a format the DAC takes: cfg.fmt, cfg.rate and s.pfmt set.
 * DSD: as cfg.dsd says (auto: native if the DAC lists it, else DoP); a track the DAC takes in no form is skipped. */
static bool player_pick(uint64_t now)
{
    eta_phys ph;
    uint32_t r;
    for (int tries = 0; tries < 400 && s.caps.n && player_want(&ph, &r); tries++) {
        eta_format w = eta_choose_wire(ph, r, &s.caps);
        if (ph == ETA_PHYS_DSD32 && (cfg.dsd == 2 || (!w && cfg.dsd == 0))) { player_dop(); continue; }
        if (!w) {
            char why[96];
            if (ph == ETA_PHYS_DSD32) snprintf(why, sizeof why, "the DAC lists no native DSD at %u Hz (DSD is set to native)", r * 32);
            else snprintf(why, sizeof why, "the DAC doesn't take this track's format at %u Hz", r);
            player_unplayable(why);
            continue;
        }
        if (w != cfg.fmt || r != cfg.rate || !s.playing) fprintf(stderr, "eta-send: player: sending as %s at %u Hz\n", fmt_name((uint8_t)w), r);
        cfg.fmt = w;
        cfg.rate = r;
        s.bpf = eta_bytes_per_frame(w);
        s.pfmt = ph;
        s.fmt_wait = false;   /* the track's format counts now, not the device's */
        check_members(now);
        return true;
    }
    return false;
}
#endif

/* Between streams: is there audio to send now? (The player, the driver's sound, or a file / test signal.) */
static bool want_audio(uint64_t now)
{
    (void)now;
#if HAVE_DRV
    if (player_take_started()) unyield_all();   /* pressing play is new audio: it takes the receiver */
    s.playing = player_pick(now);
    if (s.playing) return true;
    if (cfg.player_only) return false;
    if (cfg.driver) {   /* open only for sound: an idle or silent computer leaves the receiver free */
        if (!driver_playing(now) || s.fmt_wait) { s.last_sound = 0; s.peek_last = 0; unyield_all(); return false; }
        listen_source(now);
        if (!s.last_sound || now - s.last_sound > QUIET_ANEW_NS) unyield_all();   /* quiet, then new audio */
        if (!s.last_sound || now - s.last_sound > 200 * MS) return false;
        /* a receiver plays from another sender: a short sound (a notification) mustn't cut it off */
        for (int i = 0; i < ng; i++)
            if (g[i].rstate == ETA_ST_STREAMING && now - s.sound_since < TAKEOVER_SOUND_NS) return false;
    }
#endif
    return true;
}

/* While the group plays: does the source still want this stream? false once it closed it. */
static bool keep_streaming(uint64_t now)
{
#if HAVE_DRV
    eta_phys ph;
    uint32_t r;
    bool want = player_want(&ph, &r);
    if (player_take_started()) { unyield_all(); if (s.playing) want = false; }   /* a new queue: open anew */
    if (s.playing ? !want || ph != s.pfmt || r != cfg.rate : want) {
        /* paused, stopped, the end, a new format, or the player taking over from the device: close;
         * the members open again for whatever is due */
        stop_group(now, true);
        return false;
    }
    if (s.playing) return true;
    if (s.reformat) { driver_reformat(now); if (!s.streaming) return false; }
    if (cfg.driver && s.last_sound && now - s.last_sound > SILENCE_RELEASE_NS) {
        fprintf(stderr, "eta-send: only silence for 5 s; giving the receiver back until sound returns\n");
        stop_group(now, true);
        return false;
    }
    if (cfg.driver && !driver_playing(now)) {
        if (!s.drv_idle_since) s.drv_idle_since = now;
        if (now - s.drv_idle_since > 3000 * MS) {   /* Windows stopped: give the receiver back */
            fprintf(stderr, "eta-send: " HOST " stopped playing; closing the stream\n");
            stop_group(now, true);
            return false;
        }
    } else {
        s.drv_idle_since = 0;
    }
#endif
    (void)now;
    return true;
}

static void report(uint64_t now)
{
    if (now < s.next_report) return;
    s.next_report += 1000 * MS;
    const member *L = s.leader >= 0 ? &g[s.leader] : &g[0];
    fprintf(stderr, "eta-send: %.1f s sent, level %.1f ms, offset %+.1f ppm, gaps %u, late %u, underruns %u\n",
            (double)s.pos / cfg.rate, eta_clock_level_ms(&s.clk), s.clk.ppb / 1000.0,
            L->counters[0], L->counters[1], L->counters[3]);
    for (int i = 0; i < ng && ng > 1; i++) {
        const member *m = &g[i];
        if (m->st != STREAMING || m == L) continue;
        if (m->have_lag && L->have_lag)
            fprintf(stderr, "          %s: sync error %+.1f us, %u slips, gaps %u, underruns %u\n", m->rx_name,
                    (m->lag_ns - L->lag_ns) * 1e-3, m->slips, m->counters[0], m->counters[3]);
        else
            fprintf(stderr, "          %s: no lag reported yet (a receiver older than revision 1.9 doesn't sync)\n", m->rx_name);
    }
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

#define GROUP_WAIT_NS (300 * MS)   /* SPEC 11.4: the cycle waits this long for every member's OPEN_OK */

static void member_timers(member *m, uint64_t now, bool want)
{
    switch (m->st) {
    case FAULT:
        if (now >= m->next_hello) {
            send_hello(&m->peer);
            m->next_hello = now + 1000 * MS;
        }
        break;
    case READY:
        if (want && m->pair_ok && now >= m->retry_at) {
            if (!m->max_packet) start_probe(m, now);
            else start_open(m, now);
        }
        break;
    case PROBING:
        if (now < m->timer) break;
        if (m->tries < 3) { m->tries++; send_probe(m, now); break; }
        fprintf(stderr, "%s: no PROBE_OK at %u bytes; using 1500\n", who(m), m->probe_size);
        m->max_packet = 1500;
        start_open(m, now);
        break;
    case OPENING:
        if (now < m->timer) break;
        if (m->tries < 5) { m->tries++; send_open(m, now); break; }
        fprintf(stderr, "%s: no OPEN_OK after 5 tries\n", who(m));
        go(m, FAULT);
        break;
    case CLOSING:
        if (now < m->timer) break;
        if (++m->tries > 25) {
            if (ng == 1) quit(1, "receiver never reported IDLE after CLOSE");
            fprintf(stderr, "%s: never reported IDLE after CLOSE\n", who(m));
            go(m, FAULT);
            break;
        }
        send_close(m, now);
        break;
    default:
        break;
    }
    bool live = m->st == READY || m->st == PROBING || m->st == OPENING || m->st == STREAMING || m->st == CLOSING;
    if (live && m->status_armed && now - m->last_status > ETA_STATUS_TIMEOUT_NS) {
        fprintf(stderr, "%s: no STATUS for 500 ms\n", who(m));
        if (m->st == STREAMING) member_stop(m, now, FAULT);
        else go(m, FAULT);
        m->next_hello = now;
    }
}

static void timers(uint64_t now)
{
    bool discovering = false, closing = false, starting = false, waiting = false;
    for (int i = 0; i < ng; i++) {
        discovering |= g[i].st == DISCOVERING;
        closing |= g[i].st == CLOSING;
        starting |= g[i].st == PROBING || g[i].st == OPENING;
        waiting |= g[i].st == STREAMING;   /* answered OPEN; the group hasn't started yet */
    }
    if (discovering && now >= s.next_hello) {   /* one broadcast HELLO serves every member still looking */
        net_addr all = net_tx_broadcast(&s.net);
        send_hello(&all);
        s.next_hello = now + 1000 * MS;
    }
    bool want = false;
    if (s.streaming) {
        report(now);
        want = keep_streaming(now);   /* members that come back join the running stream */
    } else {
        if (s.finished && !closing) exit(0);
        bool ready = false;
        /* fmt_wait: the device is at a rate the DAC doesn't take. want_audio() still has to look: the player
         * may have a track the DAC does take, and the device may be at another rate by now. */
        for (int i = 0; i < ng; i++) ready |= g[i].st == READY && (g[i].pair_ok || (s.fmt_wait && s.caps.n));
        if ((ready || waiting) && !s.finished && s.mode != MODE_STANDBY) want = want_audio(now);
        /* the cycle starts once every member asked has answered OPEN, or after GROUP_WAIT_NS */
        if (waiting && !want) stop_group(now, true);
        else if (waiting && (!starting || now - s.first_ok > GROUP_WAIT_NS)) start_group(now);
    }
    for (int i = 0; i < ng; i++) member_timers(&g[i], now, want && !s.finished);
    /* revision 1.9 (SPEC 10.3): every 100 ms, each follower gets the leader's lag to hold */
    if (s.streaming && ng > 1 && now >= s.next_sync) {
        s.next_sync = now + 100 * MS;
        const member *L = s.leader >= 0 ? &g[s.leader] : NULL;
        if (L && L->have_lag && now - L->lag_at < 500 * MS)
            for (int i = 0; i < ng; i++) if (&g[i] != L && g[i].st == STREAMING) send_sync(&g[i], L->lag_ns);
    }
#if HAVE_DRV
    if (now >= s.next_publish) { publish_status(now); s.next_publish = now + 200 * MS; }
    if (status_take_unpair()) {
        stop_group(now, true);
        for (int i = 0; i < ng; i++) {
            g[i].paired = false;
            g[i].have_peer_id = false;
            g[i].n_rx_wait = g[i].n_rx_out = 0;
            go(&g[i], DISCOVERING);
        }
        fprintf(stderr, "eta-send: unpaired from the status socket\n");
    }
    uint32_t us = status_take_cycle(), bus = status_take_rx_buffer();
    if (us) set_cycle(now, us);
    if (bus) rx_set_buffer(bus);
    int dsd = status_take_dsd();
    if (dsd >= 0) set_dsd(dsd);
    int sm = status_take_mode();
    if (sm >= 0 && sm != s.mode) {
        s.mode = sm;
        if (sm == MODE_STANDBY) stop_group(now, true);
        fprintf(stderr, "eta-send: sender %s\n", mode_names[sm]);
    }
    char hex[2 * ETA_DEVID_LEN + 1];
    if (status_take_rx_pair(hex)) rx_pair(hex);
    char outs[4 * 66];
    if (status_take_rx_output(outs, sizeof outs)) rx_set_output(outs);
    char grp[MAX_MEMBERS * 66];
    if (status_take_group(grp, sizeof grp)) {
        if (set_group(grp, now)) snprintf(s.last_error, sizeof s.last_error, "group: at most %d receivers, names under 65 bytes", MAX_MEMBERS);
        else {
            FILE *f = fopen(state_path("group"), "w");
            if (f) { fprintf(f, "%s\n", grp); fclose(f); }
        }
    }
#endif
    if (s.give_up && now > s.give_up) quit(1, "gave up: stream never finished");
}

/* ---- setup ---- */

static void usage(void)
{
    fprintf(stderr,
        "usage: eta-send --iface <if> --format S16_LE|S24_3LE|S24_LE|S32_LE --rate <Hz> [--cycle <us>]\n"
        "                [--udp] [--max-packet <bytes>] [--seconds <n>] [--testsignal <seed> | --file <raw>]\n"
        "  --udp:  the IPv6 link-local UDP binding (SPEC 2.5; no privileges) instead of raw Ethernet.\n"
        "  --receivers <name|id>,...: play to these receivers in sync (SPEC 11.4), the first leading\n"
        "          the clock; a NAME, or 8+ hex digits of a DEVICE_ID. Default: the first to answer.\n"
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
        { "driver", 0, 0, 'D' }, { "device-id-file", 1, 0, 'E' }, { "status-socket", 1, 0, 'S' }, { "player", 0, 0, 'P' },
        { "receivers", 1, 0, 'R' }, { 0, 0, 0, 0 },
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
            if (!eta_cycle_ok(cfg.cycle_us)) { fprintf(stderr, "eta-send: --cycle must be 125 us, or 250..4000 in steps of 250\n"); exit(2); }
            cfg.cycle_set = cfg.cycle_us;
            break;
        case 's': cfg.seconds = strtod(optarg, NULL); break;
        case 't': cfg.seed = strtoull(optarg, NULL, 0); break;
        case 'F': cfg.file = optarg; break;
        case 'u': cfg.binding = NET_UDP; break;
        case 'R': cfg.receivers = optarg; break;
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
#ifdef _WIN32
/* Windows has no eta_conf.c: the same file, %LOCALAPPDATA%\ETA\device_id (next to the status
 * socket and the saved settings), written to a temporary file and renamed into place. */
static int device_id(const char *path, uint8_t id[ETA_DEVID_LEN])
{
    char def[1024], tmp[1040];
    if (!path) {
        const char *base = getenv("LOCALAPPDATA");
        if (!base || !*base) { fprintf(stderr, "eta-send: LOCALAPPDATA is not set\n"); return -1; }
        snprintf(def, sizeof def, "%s\\ETA", base);
        CreateDirectoryA(def, NULL);   /* fails harmlessly when it exists */
        snprintf(def, sizeof def, "%s\\ETA\\device_id", base);
        path = def;
    }
    FILE *f = fopen(path, "rb");
    if (f) {
        size_t n = fread(id, 1, ETA_DEVID_LEN, f);
        fclose(f);
        if (n == ETA_DEVID_LEN) return 0;
    }
    if (plat_entropy(id, ETA_DEVID_LEN)) { fprintf(stderr, "eta-send: no randomness for the DEVICE_ID\n"); return -1; }
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    f = fopen(tmp, "wb");
    bool ok = f && fwrite(id, 1, ETA_DEVID_LEN, f) == ETA_DEVID_LEN;
    if (f && fclose(f)) ok = false;
    if (!ok || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) {
        fprintf(stderr, "eta-send: can't save %s (%lu)\n", path, GetLastError());
        DeleteFileA(tmp);
        return -1;
    }
    return 0;
}
#else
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
/* eta-bae: `dsd` (0 auto, 1 native, 2 DoP), for BAE's DSD output. */
int eta_send_dsd(void) { return cfg.dsd; }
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
    memset(g, 0, sizeof g); ng = 1;
    memset(&cfg, 0, sizeof cfg);
    cfg.seed = 1; cfg.cycle_us = ETA_CYCLE_US;
    stop = 0;
    optind = 1; optreset = 1;
    if (setjmp(quit_to)) { if (s.net.fd > 0) close(s.net.fd); return quit_code; }
    parse_args(argc, argv);
    if (device_id(cfg.device_id_file, s.my_id)) quit(1, "can't read or save this sender's DEVICE_ID (--device-id-file sets where)");
    s.have_my_id = true;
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
        FILE *f = fopen(state_path("cycle_us"), "r");
        unsigned us = 0;
        if (f && fscanf(f, "%u", &us) == 1 && eta_cycle_ok(us)) cfg.cycle_us = us;
        if (f) fclose(f);
    }
    /* eta-bae: no saved sender_mode here; baed keeps the mode and gives it at each start */
    FILE *df = fopen(state_path("dsd"), "r");
    char dm[16] = "";
    if (df && fscanf(df, "%15s", dm) == 1)
        for (int i = 0; i < 3; i++) if (!strcmp(dm, dsd_names[i])) cfg.dsd = i;
    if (df) fclose(df);
    cfg.cycle_set = cfg.cycle_us;
    char grp[8 * 66] = "";
    FILE *gf = cfg.receivers ? NULL : fopen(state_path("group"), "r");   /* `group` from eta-tui or the app, last time */
    if (gf) { if (!fgets(grp, sizeof grp, gf)) grp[0] = 0; grp[strcspn(grp, "\r\n")] = 0; fclose(gf); }
    if (grp[0] && set_group(grp, mono())) fprintf(stderr, "eta-send: ignoring the saved group %s\n", state_path("group"));
#endif
    s.leader = -1;
    if (cfg.receivers && set_group(cfg.receivers, mono())) quit(2, "--receivers: at most 8, each under 65 bytes");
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
    bool idle = false;
    for (;;) {
        wait_until(deadline, !idle);
        uint64_t now = mono();
        uint64_t cycle_ns = (uint64_t)cfg.cycle_us * 1000;   /* SPEC 1.6: may drop to 500 after an older receiver refuses */
        if (now - deadline >= cycle_ns) {   /* woke a cycle late or more: skip, never burst */
            if (s.streaming) s.late_cycles++;
            deadline += (now - deadline) / cycle_ns * cycle_ns;
        }
        if (s.streaming) send_cycle(now);
        int r;
        net_addr src;
        while ((r = net_tx_recv(&s.net, rbuf, sizeof rbuf, &src)) > 0) on_packet(rbuf, r, &src, now);
        if (r < 0) {   /* e.g. the adapter was unplugged (ENXIO on macOS, ENETDOWN on Linux) */
            fprintf(stderr, "eta-send: receive failed: %s\n", strerror(-r));
            quit(1, "network interface gone; restart with --iface <current interface>");
        }
        bool closing = false;
        for (int i = 0; i < ng; i++) closing |= g[i].st == CLOSING;
        if (stop && !s.streaming && !closing) quit(0, "stopped");
        timers(now);
        /* no stream opening, playing or closing, outside priority: sleep, don't spin. New sound waits at most a tick. */
        idle = !s.streaming && s.mode != MODE_PRIORITY;
        for (int i = 0; i < ng && idle; i++) idle = !(g[i].st == PROBING || g[i].st == OPENING || g[i].st == STREAMING || g[i].st == CLOSING);
        deadline += !idle ? cycle_ns : s.mode == MODE_STANDBY ? STANDBY_TICK_NS : IDLE_TICK_NS;
    }
}
