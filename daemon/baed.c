/* baed: BAE's sender daemon. SPDX-License-Identifier: MPL-2.0
 *
 * The BAE driver hands what apps play to BAE to baed through shared memory, as ETA's driver does to
 * etad; baed runs BAE's effects and sends the result to the receiver as its own ETA sender
 * (sender/). No process tap, so nobody is asked to allow "record system audio".
 * BAE Player is only the window: it sends settings over XPC (com.etaaudio.baed.app) and reads status.
 * baed keeps the last settings, so BAE sounds the same with BAE Player closed and after a restart.
 * Runs as nobody from /Library/LaunchDaemons/com.etaaudio.baed.plist. Design: docs/designs/eta-bae.md,
 * revision 6. */
#include "bae_shm.h"
#include "eta_proto.h"
#include "io.h"
#include "sender.h"
#include "update.h"
#include <ctype.h>
#include <dispatch/dispatch.h>
#include <ifaddrs.h>
#include <membership.h>
#include <pwd.h>
#include <net/if.h>
#include <net/if_media.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <xpc/xpc.h>

#ifndef STATE_DIR   /* tests point it elsewhere */
#define STATE_DIR  "/Library/Application Support/BAE/data"   /* nobody's; install.sh makes it */
#endif
#define STATE_FILE STATE_DIR "/state"
#define DEVICE_ID  STATE_DIR "/device_id"
#define IR_FILE    STATE_DIR "/ir"   /* Convolution's response: its name in IR_NAME bytes, then the WAV as it came */
#define IR_NAME    256
#ifndef BAE_VERSION   /* the Makefile's; tests have none */
#define BAE_VERSION "test"
#endif
#define CHUNK      1024   /* largest block the sender hands the effects (source_bae.c) */

/* What baed keeps between runs. */
typedef struct {
    bae_settings s;
    uint8_t tone;
    char iface[32];
    uint32_t out_hz;   /* output rate: 0 the source's, 1 the DAC's highest, else at most this; added later */
    uint8_t filter, modulator;   /* upsampling filter, DSD modulator; added later: 0 = the first ones */
    uint8_t proc;                /* processing rate: times the source; added later: 0 = off */
    uint8_t sender_mode;         /* 0 normal, 1 priority, 2 standby; added later in what was padding: 0 = normal */
} state;
_Static_assert((offsetof(state, proc) + 1) % _Alignof(state) != 0, "sender_mode sits in what was padding: the file's size is unchanged");
static state st;

/* The same in 0.4.0, from before Convolution: bae_settings was 316 bytes. */
typedef struct {
    uint8_t s[316];
    uint8_t rest[sizeof(state) - offsetof(state, tone)];
} state_v3;

/* The same, up to 0.3.5: bae_settings was 272 bytes. */
typedef struct {
    uint8_t s[272];
    uint8_t rest[sizeof(state) - offsetof(state, tone)];   /* from tone on, as now */
} state_v2;
#define OLD_FILE STATE_FILE "-0.3.5"   /* a copy of the file as it was before the upgrade */

/* The same, from before B-Mode's notch: bae_settings was 260 bytes, so everything after it sat 12
 * bytes earlier. load() reads these and carries them over. */
typedef struct {
    uint8_t s[260];
    uint8_t tone;
    char iface[32];
    uint32_t out_hz;
    uint8_t filter, modulator, proc;
} state_v1;

static bae_shm *shm;
static size_t shm_size;
static bae_io *io;
static uint32_t built_rate;
static bae_settings built;   /* what the running build was made with */
static bae_ir *ir;            /* Convolution's response, or NULL */
static uint32_t ir_count, built_ir;   /* another one each time; the running build's */
static char ir_name[IR_NAME], ir_info[128];
static int attaches;
static uint32_t settings_rx;   /* settings messages from BAE Player */
static dispatch_queue_t mq;   /* everything but the sender's thread and the effects */
static char cur[32];          /* the interface the sender runs on: st.iface, or automatic's pick */

static void save(void)
{
    FILE *f = fopen(STATE_FILE ".tmp", "wb");
    if (!f) { perror(STATE_FILE); return; }
    int ok = fwrite(&st, sizeof st, 1, f) == 1;
    if (fclose(f) || !ok || rename(STATE_FILE ".tmp", STATE_FILE)) perror(STATE_FILE);
}

static void keep_old(const void *file, size_t n)
{
    FILE *f = fopen(OLD_FILE, "wbx");   /* the first upgrade's stays */
    if (!f) return;
    fwrite(file, n, 1, f);
    fclose(f);
}

static void load(void)
{
    bae_settings_default(&st.s);
    st.tone = 1;
    FILE *f = fopen(STATE_FILE, "rb");
    if (!f) return;
    uint8_t buf[sizeof(state) + 64];
    size_t got = fread(buf, 1, sizeof buf, f);
    fclose(f);
    /* Only sizes this version knows: a file from a newer baed (a downgrade) would be read at the wrong
     * places, so it's left alone and baed starts from its defaults. */
    if (got == sizeof(state)) {   /* this version's */
        memcpy(&st, buf, sizeof st);
    } else if (got == sizeof(state_v3)) {   /* 0.4.0's: Convolution starts at its defaults */
        memcpy(&st.s, buf, 316);
        memcpy(&st.tone, buf + 316, sizeof(state_v3) - 316);
    } else if (got == sizeof(state_v2)) {
        /* 0.3.5's: a saturator moves out of Harmonics, custom harmonics go, drive ends at +12 dB */
        memcpy(&st.s, buf, 272);
        memcpy(&st.tone, buf + 272, sizeof(state_v2) - 272);
        keep_old(buf, got);
        bae_settings_upgrade(&st.s);
        fprintf(stderr, "baed: settings from 0.3.5 or before carried over; the old file is kept as %s\n", OLD_FILE);
    } else if (got == 296 || got == 300 || got == sizeof(state_v1)) {   /* before out_hz, before filter, v1 */
        /* an older one (shorter still from before out_hz, filter or proc: those stay 0). Its settings'
         * last byte was padding, now `bell` (0: the shelf); the notch's other fields keep their defaults. */
        state_v1 o = { 0 };
        memcpy(&o, buf, got);
        memcpy(&st.s, o.s, sizeof o.s);
        st.tone = o.tone;
        memcpy(st.iface, o.iface, sizeof st.iface);
        st.out_hz = o.out_hz; st.filter = o.filter; st.modulator = o.modulator; st.proc = o.proc;
        keep_old(buf, got);
        bae_settings_upgrade(&st.s);
        fprintf(stderr, "baed: settings from an older version carried over\n");
    } else {
        fprintf(stderr, "baed: settings file of %zu bytes is from another version: starting from defaults\n", got);
    }
    st.iface[sizeof st.iface - 1] = 0;
    st.s.os = BAE_OS_AUTO;   /* up to 0.5.0-beta.1 it could be chosen, and less than Auto aliases */
}

/* The response's name for the status JSON: text, without control characters, quotes or backslashes. */
static void set_ir_name(const char *name)
{
    char b[IR_NAME];
    snprintf(b, sizeof b, "%s", name ? name : "");
    for (char *c = b; *c; c++) if ((unsigned char)*c < 0x20 || *c == 0x7f || *c == '"' || *c == '\\') *c = '_';
    size_t n = strlen(b);   /* a cut in the middle of a character: without it */
    CFStringRef s;
    while (!(s = CFStringCreateWithBytes(NULL, (const uint8_t *)b, (CFIndex)n, kCFStringEncodingUTF8, false)) && n && strlen(name) >= sizeof b && n > sizeof b - 5) n--;
    if (s) { CFRelease(s); b[n] = 0; }
    snprintf(ir_name, sizeof ir_name, "%s", s && n ? b : "response.wav");
}

/* Takes a WAV as Convolution's response, or none (n 0). A file that can't be used changes nothing: why, in err. */
static bool take_ir(const char *name, const uint8_t *wav, size_t n, char *err, size_t err_len)
{
    bae_ir *new = NULL;
    if (n && !(new = bae_ir_parse(wav, n, err, err_len))) return false;
    bae_ir_free(ir);
    ir = new;
    ir_count++;
    ir_name[0] = ir_info[0] = 0;
    if (ir) { set_ir_name(name); bae_ir_info(ir, ir_info, sizeof ir_info); }
    return true;
}

static void save_ir(const uint8_t *wav, size_t n)
{
    if (!n) { remove(IR_FILE); return; }
    FILE *f = fopen(IR_FILE ".tmp", "wb");
    if (!f) { perror(IR_FILE); return; }
    char name[IR_NAME] = { 0 };
    snprintf(name, sizeof name, "%s", ir_name);
    int ok = fwrite(name, sizeof name, 1, f) == 1 && fwrite(wav, n, 1, f) == 1;
    if (fclose(f) || !ok || rename(IR_FILE ".tmp", IR_FILE)) { perror(IR_FILE); remove(IR_FILE ".tmp"); }
}

static void load_ir(void)
{
    FILE *f = fopen(IR_FILE, "rb");
    if (!f) return;
    size_t max = IR_NAME + BAE_IR_MAX_BYTES + 1, n = 0;
    uint8_t *b = malloc(max);
    if (b) n = fread(b, 1, max, f);
    fclose(f);
    char err[200] = "it's too short";
    if (n > IR_NAME) b[IR_NAME - 1] = 0;
    if (n <= IR_NAME || !take_ir((char *)b, b + IR_NAME, n - IR_NAME, err, sizeof err)) fprintf(stderr, "baed: " IR_FILE " can't be used: %s\n", err);
    free(b);
}

/* A new build for the rate the effects run at (the driver's, times the output factor), or for a
 * setting that needs one. */
static void rebuild_if_needed(void)
{
    uint32_t r = bae_src_out_rate();
    if (!r) r = atomic_load(&shm->rate);
    if (!r) r = 48000;
    if (r == built_rate && !bae_needs_build(&built, &st.s) && !(st.s.conv_on && built_ir != ir_count)) return;
    bae_io_set_rate(io, r);
    bae_build *b = bae_build_new((float)r, &st.s, ir);
    if (!b) {   /* without a build it's silent (io.c): plain sound until good settings come */
        fprintf(stderr, "baed: settings rejected; defaults until new ones come\n");
        bae_settings d;
        bae_settings_default(&d);
        if (!(b = bae_build_new((float)r, &d, NULL))) return;
    }
    if ((b = bae_io_publish(io, b))) bae_build_free(b);
    built_rate = r;
    built = st.s;
    built_ir = ir_count;
}

static void start_on(const char *i)
{
    bae_sender_stop();
    snprintf(cur, sizeof cur, "%s", i);
    if (cur[0]) { fprintf(stderr, "baed: sending on %s\n", cur); bae_sender_start(cur, DEVICE_ID); }
}

/* ---- automatic network (st.iface "auto"), like ETA's interface_mode auto ---- */

static bool is_wifi(const char *name)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    struct ifmediareq m = { 0 };
    snprintf(m.ifm_name, sizeof m.ifm_name, "%s", name);
    bool w = ioctl(fd, SIOCGIFMEDIA, &m) == 0 && IFM_TYPE(m.ifm_current) == IFM_IEEE80211;
    close(fd);
    return w;
}

/* Ethernet and Wi-Fi interfaces that are up with an IPv6 link-local address, wired first. */
static int candidates(char out[][32], int max)
{
    struct ifaddrs *head;
    if (getifaddrs(&head)) return 0;
    int n = 0;
    for (int pass = 0; pass < 2; pass++) {   /* wired, then Wi-Fi */
        for (struct ifaddrs *i = head; i && n < max; i = i->ifa_next) {
            if (!i->ifa_addr || i->ifa_addr->sa_family != AF_INET6 || strncmp(i->ifa_name, "en", 2)) continue;
            if ((i->ifa_flags & (IFF_UP | IFF_RUNNING)) != (IFF_UP | IFF_RUNNING)) continue;
            if (!IN6_IS_ADDR_LINKLOCAL(&((struct sockaddr_in6 *)i->ifa_addr)->sin6_addr)) continue;
            if (is_wifi(i->ifa_name) != (pass == 1)) continue;
            bool dup = false;
            for (int k = 0; k < n; k++) dup |= !strcmp(out[k], i->ifa_name);
            if (!dup) snprintf(out[n++], 32, "%s", i->ifa_name);
        }
    }
    freeifaddrs(head);
    return n;
}

static bool sender_state_is(const char *want)
{
    static char j[16384];
    if (!bae_sender_status(j, sizeof j)) return !strcmp(want, "");
    char key[48];
    snprintf(key, sizeof key, "\"state\":\"%s\"", want);
    return strstr(j, key) != NULL;
}

static uint64_t now_s(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000000000ull; }

/* Every second: keep the sender on an interface where the receiver answers. A new interface gets
 * 2 s to find it, as ETA's failover does; on Wi-Fi with a wired link up, try the wired one again (never mid-stream, at
 * most once a minute). */
static void auto_tick(void)
{
    static uint64_t since, wired_tried;
    if (strcmp(st.iface, "auto") || bae_updating()) return;   /* the receiver restarts for its update: its cable comes back */
    char c[8][32];
    int n = candidates(c, 8), at = -1;
    for (int k = 0; k < n; k++) if (!strcmp(c[k], cur)) at = k;
    uint64_t now = now_s();
    if (!n) return;
    if (at < 0) { start_on(c[0]); since = now; return; }   /* first pick, or the interface went away */
    bool found = sender_state_is("READY") || sender_state_is("PROBING") || sender_state_is("OPENING") ||
                 sender_state_is("STREAMING") || sender_state_is("CLOSING");
    if (found) since = now;
    else if (now - since >= 2 && n > 1) { start_on(c[(at + 1) % n]); since = now; return; }
    if (at > 0 && !is_wifi(c[0]) && is_wifi(cur) && !sender_state_is("STREAMING") && now - wired_tried >= 60) {
        wired_tried = now;
        start_on(c[0]);
        since = now;
    }
}

static void restart_sender(void)
{
    if (!strcmp(st.iface, "auto")) { cur[0] = 0; bae_sender_stop(); auto_tick(); }
    else start_on(st.iface);
}

/* Text for the sender's commands, from BAE Player: no control characters, quotes or backslashes (it goes back
 * out in status JSON; receiver names may have spaces and UTF-8), `n` items split by `sep`, each 1 to 64 bytes. */
static bool clean_list(const char *v, char sep, int min, int max)
{
    if (!v) return false;
    int n = 0, len = 0;
    for (const char *c = v;; c++) {
        if (!*c || *c == sep) {
            if (len == 0 || len > 64) return !*c && n == 0 && min == 0 && c == v;   /* "" only when allowed */
            n++; len = 0;
            if (!*c) break;
            continue;
        }
        unsigned char u = (unsigned char)*c;
        if (u < 0x20 || u == 0x7f || u == '"' || u == '\\') return false;
        len++;
    }
    return n >= min && n <= max;
}

static bool is_hex32(const char *v)
{
    if (!v || strlen(v) != 32) return false;
    for (int i = 0; i < 32; i++) if (!isxdigit((unsigned char)v[i])) return false;
    return true;
}

/* `cycle <us>`, `rx_buffer <ms>`, `rx_usb <ms|auto>`, `autoswitch on|off` and `dsd auto|native|dop|pcm`: asked of the sender, or why not. */
static const char *sender_setting(const char *t, const char *v)
{
    if (!strcmp(t, "cycle")) {
        char *e;
        unsigned long us = strtoul(v, &e, 10);
        if (!isdigit((unsigned char)*v) || *e || us > 4000 || !eta_cycle_ok((unsigned)us)) return "cycle: 125 us, or 250 to 4000 in steps of 250";
        bae_sender_set_cycle((uint32_t)us);
    } else if (!strcmp(t, "rx_buffer")) {
        uint32_t us = eta_buffer_parse(v);
        if (!us) return "rx_buffer: 0.25 to 500 ms, whole ms from 10 up";
        bae_sender_set_rx_buffer(us);
    } else if (!strcmp(t, "rx_usb")) {
        int us = eta_block_parse(v);
        if (us < 0) return "rx_usb: auto, 0.125, 0.25, 0.5, 1, 2, 5 or 10 (ms)";
        bae_sender_set_rx_block((uint32_t)us);
    } else if (!strcmp(t, "autoswitch")) {
        if (strcmp(v, "on") && strcmp(v, "off")) return "autoswitch: on or off";
        bae_sender_autoswitch(!strcmp(v, "on"));
    } else {
        int how = !strcmp(v, "auto") ? 0 : !strcmp(v, "native") ? 1 : !strcmp(v, "dop") ? 2 : !strcmp(v, "pcm") ? 3 : -1;
        if (how < 0) return "dsd: auto, native, dop or pcm";
        bae_sender_set_dsd(how);
    }
    return NULL;
}

/* unpair: root or a member of admin (gid 80), as etad does for pair_reset. */
static bool is_admin(xpc_connection_t p)
{
    uid_t u = xpc_connection_get_euid(p);
    if (u == 0) return true;
    uuid_t uu, gu;
    int member = 0;
    if (mbr_uid_to_uuid(u, uu) || mbr_gid_to_uuid(80, gu)) return false;
    return mbr_check_membership(uu, gu, &member) == 0 && member;
}

static char *status_json(void)
{
    static char snd[16384], peers[8192];
    if (!bae_sender_status(snd, sizeof snd)) snprintf(snd, sizeof snd, "null");
    if (!bae_sender_peers(peers, sizeof peers)) snprintf(peers, sizeof peers, "null");
    bae_io_stats s;
    bae_io_read_stats(io, &s, 1);
    uint32_t list[16], how[5], kind, dsd, n = bae_src_dac_rates(list, 16, how);
    bae_src_out(&kind, &dsd);
    char rates[200] = "[";
    for (uint32_t i = 0; i < n; i++)
        snprintf(rates + strlen(rates), sizeof rates - strlen(rates), "%s%u", i ? "," : "", list[i]);
    strlcat(rates, "]", sizeof rates);
    uint32_t sc[3];
    bae_io_settings_counts(io, sc);
    char *j = NULL;
    asprintf(&j, "{\"attached\":%s,\"rate\":%u,\"out_rate\":%u,\"stage_rate\":%u,\"proc\":%u,\"target\":%u,\"dac_rates\":%s,\"dsd\":[%u,%u,%u,%u,%u],\"out_kind\":%u,\"out_dsd\":%u,\"running\":%s,\"tone\":%s,\"cpu\":%.2f,\"guard_db\":%.2f,\"settings\":[%u,%u,%u,%u],\"ir\":\"%s\",\"ir_info\":\"%s\",\"iface\":\"%s\",\"active_iface\":\"%s\",\"sender\":%s,\"peers\":%s}",
             attaches ? "true" : "false", atomic_load(&shm->rate), bae_src_out_rate(), bae_src_stage_rate(), st.proc ? st.proc : 1, st.out_hz, rates, how[0], how[1], how[2], how[3], how[4], kind, dsd, atomic_load(&shm->running) ? "true" : "false",
             st.tone ? "true" : "false", s.period_ns > 0 ? s.avg_ns / s.period_ns * 100 : 0, s.guard_db_max, settings_rx, sc[0], sc[1], sc[2], ir_name, ir_info, st.iface, cur, snd, peers);
    return j;
}

/* The driver runs in Core Audio's helper, as _coreaudiod; root may anyway. As etad. */
static bool is_coreaudio(uid_t u)
{
    struct passwd *ca = getpwnam("_coreaudiod");
    return u == 0 || (ca && u == ca->pw_uid);
}

static void on_driver(xpc_connection_t p, xpc_object_t msg)
{
    const char *t = xpc_dictionary_get_string(msg, "type");
    xpc_object_t r = xpc_dictionary_create_reply(msg);
    if (!r) return;
    if (!is_coreaudio(xpc_connection_get_euid(p))) {   /* the memory it would get is the Mac's sound */
        fprintf(stderr, "baed: refused a driver that isn't Core Audio's (pid %d)\n", xpc_connection_get_pid(p));
        xpc_dictionary_set_string(r, "error", "only for Core Audio");
    } else if (t && !strcmp(t, "attach")) {
        xpc_object_t sh = xpc_shmem_create(shm, shm_size);
        xpc_dictionary_set_value(r, "shmem", sh);
        xpc_release(sh);
        attaches++;
        fprintf(stderr, "baed: driver attached (pid %d)\n", xpc_connection_get_pid(p));
    } else {
        xpc_dictionary_set_string(r, "error", "unknown request");
    }
    xpc_connection_send_message(p, r);
    xpc_release(r);
}

/* Why a request was refused: to whoever asked for a reply, else to the log. XPC stops the process for a NULL reply. */
static void refuse(xpc_object_t r, const char *why)
{
    if (r) xpc_dictionary_set_string(r, "error", why);
    else fprintf(stderr, "baed: refused: %s\n", why);
}

/* "update": an update file for the receiver (SPEC 7.5), open in "fd". It's read whole here: BAE Player may close or move
 * it then. With "ask", nothing starts: the reply says which version it would install. */
static void on_update(xpc_object_t msg, xpc_object_t r)
{
    const char *err = "The file can't be read.";
    int fd = xpc_dictionary_dup_fd(msg, "fd");
    off_t len = fd < 0 ? 0 : lseek(fd, 0, SEEK_END);
    uint8_t *file = NULL;
    if (len > 256 << 20) err = "This isn't an update file.";
    else if (len > 0 && (file = malloc((size_t)len))) {
        off_t got = 0;
        ssize_t n;
        while (got < len && (n = pread(fd, file + got, (size_t)(len - got), got)) > 0) got += n;
        if (got < len) { free(file); file = NULL; }
    }
    if (fd >= 0) close(fd);
    eta_update what;
    bool ask = xpc_dictionary_get_bool(msg, "ask");
    if (file) err = bae_update_start(file, (size_t)len, ask ? &what : NULL);
    if (err) refuse(r, err);
    else if (ask && r) xpc_dictionary_set_string(r, "version", what.version);
}

/* What would get in the way of the receiver's update */
static bool changes_receiver(const char *t)
{
    static const char *const all[] = { "rx_pair", "rx_output", "group", "cycle", "rx_buffer", "rx_usb", "autoswitch", "dsd", "sender_mode", "unpair", "update" };
    for (size_t i = 0; i < sizeof all / sizeof *all; i++) if (!strcmp(t, all[i])) return true;
    return false;
}

static void on_app(xpc_connection_t p, xpc_object_t msg)
{
    /* settings, tone, iface and others come without asking for a reply: r is NULL for them. */
    const char *t = xpc_dictionary_get_string(msg, "type");
    xpc_object_t r = xpc_dictionary_create_reply(msg);
    if (!t) t = "";
    if (!strcmp(t, "status")) {
        if (!r) return;
        char *j = status_json();
        xpc_dictionary_set_string(r, "json", j ? j : "{}");
        free(j);
    } else if (bae_updating() && changes_receiver(t)) {
        refuse(r, "the receiver is being updated: wait until that is done");
    } else if (!strcmp(t, "update")) {
        if (is_admin(p)) on_update(msg, r);
        else refuse(r, "needs an administrator");
    } else if (!strcmp(t, "settings")) {
        size_t n = 0;
        const void *d = xpc_dictionary_get_data(msg, "settings", &n);
        if (n != sizeof st.s) {
            refuse(r, "settings: wrong size (BAE Player and baed from different builds?)");
        } else {
            memcpy(&st.s, d, sizeof st.s);
            st.s.os = BAE_OS_AUTO;
            settings_rx++;
            bae_io_set_settings(io, &st.s);   /* the running effects take them at the next block, no rebuild */
            if (!st.s.conv_on) rebuild_if_needed();   /* a long response takes a moment: the timer makes one build of a whole slider's drag */
            save();
        }
    } else if (!strcmp(t, "ir")) {   /* a WAV for Convolution, or no data: none */
        size_t n = 0;
        const uint8_t *wav = xpc_dictionary_get_data(msg, "wav", &n);
        char err[200] = "";
        if (!take_ir(xpc_dictionary_get_string(msg, "name"), wav, n, err, sizeof err)) refuse(r, err);
        else save_ir(wav, n);   /* the timer builds with it */
    } else if (!strcmp(t, "tone")) {
        st.tone = xpc_dictionary_get_bool(msg, "on");
        bae_io_set_on(io, st.tone);
        save();
    } else if (!strcmp(t, "iface")) {
        const char *i = xpc_dictionary_get_string(msg, "iface");
        if (!i || !*i || strlen(i) >= sizeof st.iface || strchr(i, '/')) {
            refuse(r, "bad interface name");
        } else if (bae_updating() && strcmp(i, st.iface)) {
            refuse(r, "the receiver is being updated: wait until that is done");
        } else if (strcmp(i, st.iface)) {
            snprintf(st.iface, sizeof st.iface, "%s", i);
            save();
            restart_sender();
        }
    } else if (!strcmp(t, "out_rate")) {
        uint64_t hz = xpc_dictionary_get_uint64(msg, "hz");
        st.out_hz = hz > 1536000 ? 1536000 : (uint32_t)hz;
        bae_src_set_target(st.out_hz);   /* the sender re-opens the stream at the new rate */
        save();
    } else if (!strcmp(t, "filter")) {
        st.filter = (uint8_t)xpc_dictionary_get_uint64(msg, "kind");
        bae_src_set_filter(st.filter);
        save();
    } else if (!strcmp(t, "modulator")) {
        st.modulator = (uint8_t)xpc_dictionary_get_uint64(msg, "kind");
        bae_src_set_modulator(st.modulator);
        save();
    } else if (!strcmp(t, "proc")) {
        st.proc = (uint8_t)xpc_dictionary_get_uint64(msg, "kind");
        bae_src_set_processing(st.proc);
        save();
    } else if (!strcmp(t, "rx_pair") || !strcmp(t, "rx_output") || !strcmp(t, "group")) {
        /* who plays where: administrators, as etad's socket (and unpair) */
        const char *v = xpc_dictionary_get_string(msg, "value");
        if (!is_admin(p)) refuse(r, "needs an administrator");
        else if (!strcmp(t, "rx_pair")) { if (is_hex32(v)) bae_sender_rx_pair(v); else refuse(r, "rx_pair: a DEVICE_ID, 32 hex digits"); }
        else if (!strcmp(t, "rx_output")) { if (clean_list(v, ' ', 1, 4)) bae_sender_rx_output(v); else refuse(r, "rx_output: 1 to 4 ids, space-separated"); }
        else if (clean_list(v, ',', 0, 8)) bae_sender_group(v);
        else refuse(r, "group: up to 8 receivers, comma-separated");
    } else if (!strcmp(t, "cycle") || !strcmp(t, "rx_buffer") || !strcmp(t, "rx_usb") || !strcmp(t, "autoswitch") || !strcmp(t, "dsd")) {   /* ETA's settings, as its socket takes them */
        const char *v = xpc_dictionary_get_string(msg, "value"), *err = !is_admin(p) ? "needs an administrator" : sender_setting(t, v ? v : "");
        if (err) refuse(r, err);
    } else if (!strcmp(t, "sender_mode")) {   /* normal, priority or standby; kept */
        const char *v = xpc_dictionary_get_string(msg, "value");
        int m = !v ? -1 : !strcmp(v, "normal") ? 0 : !strcmp(v, "priority") ? 1 : !strcmp(v, "standby") ? 2 : -1;
        if (m < 0) refuse(r, "sender_mode: normal, priority or standby");
        else {
            bae_sender_mode(m);
            atomic_store(&shm->standby, m == 2);
            if (st.sender_mode != m) { st.sender_mode = (uint8_t)m; save(); }
        }
    } else if (!strcmp(t, "unpair")) {
        if (is_admin(p)) bae_sender_unpair();
        else refuse(r, "needs an administrator");
    } else {
        refuse(r, "unknown request");
    }
    if (!r) return;
    xpc_connection_send_message(p, r);
    xpc_release(r);
}

/* Both listeners share mq, so the handlers and the timer never run at once. */
static void listen_on(const char *name, void (*handler)(xpc_connection_t, xpc_object_t))
{
    xpc_connection_t l = xpc_connection_create_mach_service(name, mq, XPC_CONNECTION_MACH_SERVICE_LISTENER);
    xpc_connection_set_event_handler(l, ^(xpc_object_t peer) {
        if (xpc_get_type(peer) != XPC_TYPE_CONNECTION) return;
        xpc_connection_set_target_queue(peer, mq);
        xpc_connection_set_event_handler(peer, ^(xpc_object_t m) {
            if (xpc_get_type(m) == XPC_TYPE_DICTIONARY) handler(peer, m);
        });
        xpc_connection_resume(peer);
    });
    xpc_connection_resume(l);
}

int main(void)
{
    setvbuf(stderr, NULL, _IOLBF, 0);
    load();
    bae_sender_mode(st.sender_mode < 3 ? st.sender_mode : 0);   /* before the sender starts: its first loop takes it */
    long page = sysconf(_SC_PAGESIZE);
    shm_size = (sizeof(bae_shm) + (size_t)page - 1) / (size_t)page * (size_t)page;
    shm = mmap(NULL, shm_size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    if (shm == MAP_FAILED) { perror("baed: mmap"); return 1; }
    shm->magic = BAE_SHM_MAGIC;
    shm->version = BAE_SHM_VERSION;
    bae_ring_resync(&shm->ring);
    atomic_store(&shm->standby, st.sender_mode == 2);

    if (!(io = bae_io_create(CHUNK))) { fprintf(stderr, "baed: out of memory\n"); return 1; }
    bae_io_set_on(io, st.tone);
    bae_io_set_settings(io, &st.s);
    bae_src_init(shm, io);
    bae_src_set_target(st.out_hz);
    bae_src_set_filter(st.filter);
    bae_src_set_modulator(st.modulator);
    bae_src_set_processing(st.proc);

    mq = dispatch_queue_create("com.etaaudio.baed", DISPATCH_QUEUE_SERIAL);
    dispatch_sync(mq, ^{ load_ir(); rebuild_if_needed(); });
    listen_on(BAE_XPC_DRIVER, on_driver);
    listen_on(BAE_XPC_APP, on_app);
    dispatch_source_t t = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, mq);
    dispatch_source_set_timer(t, dispatch_time(DISPATCH_TIME_NOW, 0), 100 * NSEC_PER_MSEC, 20 * NSEC_PER_MSEC);
    dispatch_source_set_event_handler(t, ^{
        static int ticks;
        if (++ticks % 10 == 0) auto_tick();
        bae_update_tick();
        rebuild_if_needed();   /* an app changed BAE's rate, or the output rate changed */
        static uint32_t over;
        if (bae_src_overloads() != over) { over = bae_src_overloads(); fprintf(stderr, "baed: too much for this Mac: silent for 5 s; choose a lower processing or output rate\n"); }
        bae_build *b;
        while ((b = bae_io_take_retired(io))) bae_build_free(b);
    });
    dispatch_resume(t);
    dispatch_async(mq, ^{ restart_sender(); });
    fprintf(stderr, "baed: running; version " BAE_VERSION "; network %s\n", st.iface[0] ? st.iface : "(not set yet: BAE Player sets it)");
    dispatch_main();
}
