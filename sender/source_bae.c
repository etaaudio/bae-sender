/* The BAE device as the sender's source (ETA's source_drv.h interface). SPDX-License-Identifier: MPL-2.0
 *
 * Apps play to BAE; the driver writes the mix into the ring baed shares with it (shared/bae_shm.h).
 * The sender reads it here, 30 ms behind, and turns it into what BAE's output rate asks for:
 *   PCM:  upsampled once (resample.c) to a rate from the DAC's list, the effects (app/io.c) at that
 *         rate, sent as it is.
 *   DSD:  DSD64 to DSD1024. Upsampled once to 8x the source family (352.8 or 384 kHz), the effects
 *         there, then a short sinc stage to 64x (2.8 or 3.1 MHz), straight lines the rest of the
 *         way to the DSD bit rate, and a noise-shaping modulator (dsd.c, 5th or 7th order) to 1 bit,
 *         left and right on two real-time threads; sent as native DSD if the receiver lists it,
 *         else as DoP inside PCM.
 * The first upsampling filter is the listener's choice: linear phase, long linear phase, minimum
 * phase or Sinc (resample.c). The processing rate can run the whole Tone chain higher still (2x to 16x
 * the source, up to 1.536 MHz): upsample to it, the effects there, then filter down (BAE_RS_DOWN) to
 * the rate above.
 * Upsampling first and doing everything after at the high rate is the usual pro-audio order: the
 * harmonics Harmonics and the peak guard make have room above 20 kHz instead of folding back.
 * Nothing jumps: a cut (another rate, filter or processing rate, a late writer, the end of a stream that is
 * about to change format) becomes a 4 ms fade, and effects this Mac can't keep up with fade to silence.
 * drv_set_ppb sets how fast the driver's clock runs, so apps play at the DAC's pace and the ring's
 * level holds (ETA windows/source_drv.c does the same). */
#include "source_drv.h"
#include "bae_shm.h"
#include "dsd.h"
#include "eta_format.h"
#include "eta_proto.h"
#include "io.h"
#include "resample.h"
#include <dispatch/dispatch.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <time.h>
#include <string.h>

#define LAG_MS 30.0   /* the driver writes a Core Audio buffer at a time */
#define CHUNK  1024   /* frames per pass through the effects */
#define MAX_RATES 16
#define WORDS  256    /* DSD/DoP frames packed per pass */

uint32_t eta_send_rate(void);
int eta_send_dsd(void);   /* 0 auto (native if the DAC takes it, else DoP), 1 native only, 2 DoP only */
uint32_t eta_send_caps(eta_cap_entry *out, uint32_t max);

enum { PCM, NATIVE, DOP };

static bae_shm *shm;
static bae_io *io;
static _Atomic uint32_t target;            /* 0 the source's rate, 1 the DAC's highest, 64/128/256 DSD, else Hz */
static _Atomic uint32_t out_rate, out_kind, out_dsd;   /* what drv_read last produced */
static _Atomic uint32_t given_rate, given_phys;        /* what drv_get_format last asked the sender for */
static _Atomic uint32_t want_rate, want_phys;          /* what the settings ask for: until it's given, silence */
static _Atomic uint32_t over_count;
static _Atomic uint64_t read_at;                       /* mach time of the last drv_read */
static _Atomic bool hush;                              /* the receiver is being updated: fade out and stay silent */
static _Atomic int quiet;                              /* faded out, for the change of format */
static _Atomic int filter_kind = BAE_RS_LINEAR, mod_kind = BAE_SDM_STANDARD;
static _Atomic uint32_t proc_factor = 1;   /* processing rate: 1 the rate above, else this many times the source */
static _Atomic uint32_t stage_rate;       /* what the effects' output is filtered down to: the wire's, or DSD's 8x stage */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
#define NDSD 5   /* DSD64, 128, 256, 512, 1024 */
static uint32_t rates[MAX_RATES], nrates, dsd_how[NDSD];  /* for the window, under mu */

/* sender thread */
static uint32_t cur_in, cur_p, cur_kind, cur_bits;
static int cur_filter = -1, cur_mod = -1, filter_ready;
static uint32_t cur_q, cur_factor;   /* the processing rate the effects run at */
static bae_rs rs_down;               /* processing rate -> the stage rate (a copy when they're equal) */
static float down_stage[2 * (CHUNK + 64)];
static uint32_t down_staged;
static bae_rs rs, rs_b, rs2;   /* source -> effects' rate (with Sinc: rs to double, rs_b the rest); effects' rate -> 8x it, for DSD */
static float stage[2 * (CHUNK + 64)];
static uint32_t staged;
static bae_sdm sdm[2];
static float prev[2];
static uint8_t bits[2][WORDS * 32 + 256];   /* + one effected sample's worth at DSD1024 */
static uint32_t nbits, marker;
typedef struct { float last[2], from[2]; uint32_t left, len; } cut;   /* a jump made into a fade */
static cut in_cut, out_cut;
static bool was_silent = true, was_mute;
static double over_limit = 1.0;      /* processor time per time of sound past which it can't keep up */
static uint64_t cpu_ns, sound_ns;
static uint32_t over_left;           /* frames of silence left after an overload */
static double owed_ms;   /* audio due after this drv_read that the next ones ask for: a late sender's backlog */
static bool heard;   /* any non-zero sample from the apps in the last drv_read */

bool bae_src_heard(void) { return heard; }
void bae_src_hush(bool on) { atomic_store(&hush, on); }

void bae_src_init(bae_shm *s, bae_io *i) { shm = s; io = i; }
void bae_src_set_target(uint32_t hz) { atomic_store(&target, hz); }
void bae_src_set_filter(int kind) { atomic_store(&filter_kind, kind == BAE_RS_LONG || kind == BAE_RS_MINIMUM || kind == BAE_RS_SINC ? kind : BAE_RS_LINEAR); }
void bae_src_set_modulator(int kind) { atomic_store(&mod_kind, kind == BAE_SDM_PRECISION ? kind : BAE_SDM_STANDARD); }
uint32_t bae_src_out_rate(void) { return atomic_load(&out_rate); }
uint32_t bae_src_stage_rate(void) { return atomic_load(&stage_rate); }
void bae_src_set_processing(uint32_t factor) { atomic_store(&proc_factor, factor == 2 || factor == 4 || factor == 8 || factor == 16 ? factor : 1); }
uint32_t bae_src_overloads(void) { return atomic_load(&over_count); }
void bae_src_set_over_limit(double x) { over_limit = x; }   /* tests */
void bae_src_out(uint32_t *kind, uint32_t *dsd) { *kind = atomic_load(&out_kind); *dsd = atomic_load(&out_dsd); }

uint32_t bae_src_dac_rates(uint32_t *out, uint32_t max, uint32_t how[NDSD])
{
    pthread_mutex_lock(&mu);
    uint32_t n = nrates < max ? nrates : max;
    memcpy(out, rates, n * sizeof *out);
    memcpy(how, dsd_how, sizeof dsd_how);
    pthread_mutex_unlock(&mu);
    return n;
}

static uint32_t family(uint32_t r) { return r % 44100 == 0 ? 44100 : 48000; }

static bool listed(const eta_cap_entry *c, uint32_t n, eta_format f, uint32_t rate)
{
    for (uint32_t i = 0; i < n; i++) if (c[i].format == f && c[i].rate == rate) return true;
    return false;
}

static bool pcm_ok(const eta_cap_entry *c, uint32_t n, eta_phys p, uint32_t rate)
{
    eta_caps k = { 0 };
    for (uint32_t i = 0; i < n; i++) k.e[k.n++] = c[i];
    return eta_choose_wire(p, rate, &k) != 0;
}

/* How the DAC takes DSD at `bitrate`: NATIVE (DSD_U32 at bitrate / 32), DOP (24-bit PCM at
 * bitrate / 16), or PCM (not at all, or not the way chosen). */
static uint32_t dsd_way(const eta_cap_entry *c, uint32_t n, uint32_t bitrate)
{
    int d = eta_send_dsd();
    if (d != 2 && (listed(c, n, ETA_FMT_DSD_U32_BE, bitrate / 32) || listed(c, n, ETA_FMT_DSD_U32_LE, bitrate / 32))) return NATIVE;
    if (d != 1 && pcm_ok(c, n, ETA_PHYS_S24_4, bitrate / 16)) return DOP;
    return PCM;
}

/* A jump lies ahead: what follows fades in over 4 ms while the last sample fades out. (Longer is worse: the
 * last sample, held, is a push below 20 Hz.) */
static void cut_here(cut *c, uint32_t rate)
{
    c->from[0] = c->last[0]; c->from[1] = c->last[1];
    c->left = c->len = rate / 250;
}

static void smooth(cut *c, float *x, uint32_t frames)
{
    if (!frames) return;
    for (uint32_t i = 0; i < frames && c->left; i++, c->left--) {
        float w = 0.5f + 0.5f * cosf((float)M_PI * (float)c->left / (float)c->len);
        for (int ch = 0; ch < 2; ch++) x[2 * i + ch] = c->from[ch] + w * (x[2 * i + ch] - c->from[ch]);
    }
    memcpy(c->last, x + 2 * (frames - 1), sizeof c->last);
}

int drv_open(void) { return atomic_load(&shm->rate) ? 0 : -1; }

/* What to send: the source's rate, a rate from the DAC's list, or DSD as the DAC takes it (stepping
 * down 256 -> 128 -> 64, then to the DAC's highest PCM). BAE never resamples down. Sound at another
 * rate or format than the stream's makes the sender re-open the stream at this one. */
static drv_format plan(void)
{
    eta_cap_entry c[ETA_CAPS_MAX];
    uint32_t r = atomic_load(&shm->rate), t = atomic_load(&target), n = eta_send_caps(c, ETA_CAPS_MAX);
    uint32_t list[MAX_RATES], nl = 0, how[NDSD], fam = family(r ? r : 44100);
    for (uint32_t i = 0; i < n; i++) {   /* the PCM rates the effects' float output can go out at, lowest first */
        uint32_t x = c[i].rate, k = 0;
        if (!pcm_ok(c, n, ETA_PHYS_F32, x)) continue;
        while (k < nl && list[k] < x) k++;
        if ((k < nl && list[k] == x) || nl == MAX_RATES) continue;
        memmove(list + k + 1, list + k, (nl - k) * sizeof *list);
        list[k] = x;
        nl++;
    }
    for (int i = 0; i < NDSD; i++) how[i] = dsd_way(c, n, (64u << i) * fam);
    pthread_mutex_lock(&mu);
    memcpy(rates, list, nl * sizeof *list);
    nrates = nl;
    memcpy(dsd_how, how, sizeof how);
    pthread_mutex_unlock(&mu);

    if (t == 64 || t == 128 || t == 256 || t == 512 || t == 1024) {
        for (uint32_t d = t, i = (uint32_t)__builtin_ctz(t / 64); d >= 64; d /= 2, i--) {
            uint32_t b = d * fam, way = how[i];
            if (way == PCM) continue;
            return (drv_format){ way == NATIVE ? b / 32 : b / 16, way == NATIVE ? ETA_PHYS_DSD32 : ETA_PHYS_S24_4,
                                 r != 0, atomic_load(&shm->running) != 0 };
        }
        t = 1;   /* no DSD at all: the DAC's highest PCM */
    }
    uint32_t out = r;
    for (uint32_t i = 0; t && i < nl; i++)
        if (list[i] > out && (t == 1 || list[i] <= t)) out = list[i];
    return (drv_format){ out, ETA_PHYS_F32, r != 0, atomic_load(&shm->running) != 0 };
}

static uint64_t ms_since(uint64_t t)
{
    static mach_timebase_info_data_t tb;
    if (!tb.denom) mach_timebase_info(&tb);
    return (mach_absolute_time() - t) * tb.numer / tb.denom / 1000000;
}

/* A stream that is playing first fades out (drv_read), then gets its new format. */
drv_format drv_get_format(void)
{
    drv_format f = plan();
    atomic_store(&want_rate, f.rate);
    atomic_store(&want_phys, f.phys);
    uint32_t gr = atomic_load(&given_rate), gp = atomic_load(&given_phys);
    if (gr && gr == eta_send_rate() && (f.rate != gr || f.phys != gp) && !atomic_load(&quiet) && ms_since(atomic_load(&read_at)) < 200) {
        f.rate = gr;
        f.phys = (eta_phys)gp;
        return f;
    }
    atomic_store(&given_rate, f.rate);
    atomic_store(&given_phys, f.phys);
    return f;
}

/* k frames (k <= CHUNK) of the source, upsampled to cur_p and through the effects, into wet. */
static void at_processing_rate(uint32_t r, uint32_t k, float *wet)
{
    static float in[2 * CHUNK], mid[2 * (2 * CHUNK + 4)];
    while (staged < k) {
        uint64_t l = (uint64_t)rs.l * rs_b.l, mm = (uint64_t)rs.m * rs_b.m;   /* the whole ratio */
        uint32_t m = (uint32_t)(((k - staged) * mm + l - 1) / l);
        if (!m) m = 1;
        if (m > CHUNK / 2) m = CHUNK / 2;   /* mid holds up to 2x of it */
        uint64_t jumps = atomic_load(&shm->ring.resyncs);
        uint32_t real = bae_ring_read(&shm->ring, in, m, r, LAG_MS + owed_ms);   /* the backlog is due, so being that much fuller is no reason to jump */
        for (uint32_t i = 0; i < 2 * m && !heard; i++) heard = in[i] != 0;
        if (real && (was_silent || atomic_load(&shm->ring.resyncs) != jumps)) cut_here(&in_cut, r);
        smooth(&in_cut, in, real);
        if (real < m) {   /* the writer is late: down to silence, not off */
            if (real || !was_silent) cut_here(&in_cut, r);
            smooth(&in_cut, in + 2 * real, m - real);
        }
        was_silent = real < m;
        uint32_t n = bae_rs_run(&rs, in, m, mid);
        staged += bae_rs_run(&rs_b, mid, n, stage + 2 * staged);
    }
    AudioBufferList a = { 1, { { 2, k * 8, stage } } }, b = { 1, { { 2, k * 8, wet } } };
    bae_io_proc(0, NULL, &a, NULL, &b, NULL, io);
    staged -= k;
    memmove(stage, stage + 2 * k, (size_t)staged * 2 * sizeof(float));
}

/* k frames (k <= CHUNK) at the stage rate: through the effects at the processing rate, then filtered down. */
static void effected(uint32_t r, uint32_t k, float *wet)
{
    if (rs_down.l == rs_down.m) { at_processing_rate(r, k, wet); return; }
    static float q[2 * CHUNK];
    while (down_staged < k) {
        uint32_t n = (uint32_t)(((uint64_t)(k - down_staged) * rs_down.m + rs_down.l - 1) / rs_down.l);
        if (!n) n = 1;
        if (n > CHUNK) n = CHUNK;
        at_processing_rate(r, n, q);
        down_staged += bae_rs_run(&rs_down, q, n, down_stage + 2 * down_staged);
    }
    memcpy(wet, down_stage, (size_t)k * 2 * sizeof(float));
    down_staged -= k;
    memmove(down_stage, down_stage + 2 * k, (size_t)down_staged * 2 * sizeof(float));
}

/* One channel's bits for m samples at 8x the effects' rate (already through the sinc stage), from
 * bits[ch][at]: each is interpolated the rest of the way to the bit rate (straight lines: their images
 * sit at multiples of 2.8 MHz, out of everything's reach) and modulated at 50% for full scale, as
 * SACD does. */
static void modulate(int ch, const float *wet, uint32_t m, uint32_t k_per, uint32_t at)
{
    for (uint32_t i = 0; i < m; i++) {
        float x = wet[2 * i + ch];
        x = x > 1 ? 1 : x < -1 ? -1 : x;
        for (uint32_t j = 0; j < k_per; j++)
            bits[ch][at + i * k_per + j] = (uint8_t)bae_sdm_bit(&sdm[ch], 0.5 * (prev[ch] + (x - prev[ch]) * (float)(j + 1) / (float)k_per));
        prev[ch] = x;
    }
}

/* The right channel's modulator runs here while the sender's thread does the left. */
static struct { const float *wet; uint32_t m, k_per, at; } job;
static dispatch_semaphore_t go, done;

static void *right_channel(void *arg)
{
    (void)arg;
    pthread_setname_np("BAE DSD right");
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    uint32_t ms = (uint32_t)(1000000ull * tb.denom / tb.numer);   /* 1 ms in ticks */
    thread_time_constraint_policy_data_t p = { ms / 2, ms / 4, ms * 2 / 5, 1 };   /* as the sender's own thread */
    thread_policy_set(mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&p, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
    for (;;) {
        dispatch_semaphore_wait(go, DISPATCH_TIME_FOREVER);
        modulate(1, job.wet, job.m, job.k_per, job.at);
        dispatch_semaphore_signal(done);
    }
    return NULL;
}

/* The last thing done to the sound: silence while it's muted, and no jump. */
static bool mute;
static void finish(float *x, uint32_t frames)
{
    if (mute) memset(x, 0, (size_t)frames * 2 * sizeof(float));
    smooth(&out_cut, x, frames);
}

/* Bits for both channels until there are `need`; k_per bits per effected sample. */
static void make_bits(uint32_t r, uint32_t need, uint32_t k_per)
{
    static float wet[2 * CHUNK], up8[2 * (8 * CHUNK + 8)];
    if (!go) {   /* ponytail: the helper lives for the process, idle unless DSD goes out */
        go = dispatch_semaphore_create(0);
        done = dispatch_semaphore_create(0);
        pthread_t t;
        pthread_create(&t, NULL, right_channel, NULL);
        pthread_detach(t);
    }
    while (nbits < need) {
        uint32_t m = (need - nbits + k_per - 1) / k_per;
        if (m > CHUNK) m = CHUNK;
        effected(r, m, wet);
        uint32_t m8 = bae_rs_run(&rs2, wet, m, up8);   /* exactly 8 per sample: the ratio is 8/1 */
        finish(up8, m8);
        job.wet = up8; job.m = m8; job.k_per = k_per / 8; job.at = nbits;
        dispatch_semaphore_signal(go);
        modulate(0, up8, m8, k_per / 8, nbits);
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        nbits += m * k_per;
    }
}

/* Silence as the stream carries it: zeros, or DSD's resting pattern (half ones), with DoP's markers going on. */
static void silence_out(uint32_t kind, uint8_t *out, uint32_t frames, uint32_t bpf, eta_format w)
{
    if (kind == PCM) { memset(out, 0, (size_t)frames * bpf); return; }
    if (kind == NATIVE) { memset(out, 0x69, (size_t)frames * bpf); return; }
    for (uint32_t i = 0; i < frames; i++, marker ^= 1) {
        uint8_t f[8];
        for (int ch = 0; ch < 2; ch++) eta_put32(f + 4 * ch, (marker ? 0xFAu : 0x05u) << 16 | 0x6969u);
        if (eta_convert(ETA_PHYS_S24_4, w, f, out + (size_t)i * bpf, 1)) memset(out + (size_t)i * bpf, 0, bpf);
    }
}

/* `frames` of the stream at `out`: the source through the filters and effects, as PCM, DSD or DoP. */
static void make(uint32_t kind, eta_format w, uint8_t *out, uint32_t frames, uint32_t r, uint32_t b, uint32_t p, uint32_t bpf)
{
    static float wet[2 * CHUNK];
    static uint8_t packed[WORDS * 8];
    if (kind == PCM) {
        while (frames) {
            uint32_t k = frames < CHUNK ? frames : CHUNK;
            effected(r, k, wet);
            finish(wet, k);
            if (eta_convert(ETA_PHYS_F32, w, (const uint8_t *)wet, out, k)) memset(out, 0, (size_t)k * bpf);
            out += (size_t)k * bpf;
            frames -= k;
        }
        return;
    }
    uint32_t per = kind == NATIVE ? 32 : 16, k_per = b / p;   /* bits per frame per channel; bits per effected sample */
    while (frames) {
        uint32_t f = frames < WORDS ? frames : WORDS;
        make_bits(r, f * per, k_per);
        for (uint32_t i = 0; i < f; i++)
            for (int ch = 0; ch < 2; ch++) {
                uint32_t v = 0;
                for (uint32_t j = 0; j < per; j++) v = v << 1 | bits[ch][i * per + j];   /* oldest bit first */
                uint8_t *o = packed + 8 * i + 4 * ch;
                if (kind == NATIVE) { o[0] = (uint8_t)(v >> 24); o[1] = (uint8_t)(v >> 16); o[2] = (uint8_t)(v >> 8); o[3] = (uint8_t)v; }
                else eta_put32(o, (marker ? 0xFAu : 0x05u) << 16 | v);   /* DoP: the marker, then 16 DSD bits */
                if (ch == 1) marker ^= 1;
            }
        for (int ch = 0; ch < 2; ch++) memmove(bits[ch], bits[ch] + f * per, nbits - f * per);
        nbits -= f * per;
        if (eta_convert(kind == NATIVE ? ETA_PHYS_DSD32 : ETA_PHYS_S24_4, w, packed, out, f)) memset(out, 0, (size_t)f * bpf);
        out += (size_t)f * bpf;
        frames -= f;
    }
}

void drv_read(eta_format w, uint8_t *out, uint32_t frames, uint32_t owed)
{
    uint32_t r = atomic_load(&shm->rate), bpf = eta_bytes_per_frame(w), wire = eta_send_rate();
    if (!r) r = 48000;
    heard = false;
    owed_ms = wire ? owed * 1000.0 / wire : 0;
    atomic_store(&read_at, mach_absolute_time());
    static uint32_t seen_r, seen_t;
    uint32_t t = atomic_load(&target), gr = atomic_load(&given_rate), gp = atomic_load(&given_phys);
    if (r != seen_r || t != seen_t) {   /* maybe another format soon: fade out now, not when the sender next asks */
        seen_r = r; seen_t = t;
        drv_format f = plan();
        atomic_store(&want_rate, f.rate);
        atomic_store(&want_phys, f.phys);
    }
    uint32_t kind = PCM, b = 0;
    if (w == ETA_FMT_DSD_U32_BE || w == ETA_FMT_DSD_U32_LE) kind = NATIVE, b = wire * 32;
    else if (gp == ETA_PHYS_S24_4 && wire == gr) kind = DOP, b = wire * 16;
    uint32_t p = kind == PCM ? (wire > r ? wire : r) : family(b) * 8;
    int fk = atomic_load(&filter_kind), mk = atomic_load(&mod_kind);
    uint32_t pf = atomic_load(&proc_factor);
    static uint32_t cur_wire;   /* the stream itself: p can change within it, when the source's rate goes past it */
    if (r != cur_in || p != cur_p || wire != cur_wire || kind != cur_kind || b != cur_bits || fk != cur_filter || mk != cur_mod || pf != cur_factor) {
        bool same_bits = kind == cur_kind && b == cur_bits && mk == cur_mod, fresh = kind != cur_kind || wire != cur_wire || b != cur_bits;
        uint32_t fin = kind == PCM ? p : p * 8;   /* the rate finish() works at */
        if (fresh) out_cut = (cut){ 0 };          /* another stream: up from silence */
        cut_here(&out_cut, fin);
        in_cut = (cut){ 0 };
        was_silent = true;
        cur_wire = wire; cur_in = r; cur_p = p; cur_kind = kind; cur_bits = b; cur_filter = fk; cur_mod = mk; cur_factor = pf;
        staged = 0; nbits = 0; down_staged = 0;
        if (fresh) marker = 0;   /* else the DAC would lose the DoP stream */
        /* the processing rate: pf times the source, never below the stage rate, at most 1.536 MHz (the DSP's limit) */
        uint32_t f = pf;
        while (f > 1 && (uint64_t)r * f > 1536000) f /= 2;
        uint32_t q = r * f > p ? r * f : p;
        cur_q = q;
        bae_rs_init(&rs_down, q, p, BAE_RS_DOWN);   /* a copy when q == p */
        if (fk == BAE_RS_SINC) {   /* two stages: the long sinc for the first doubling, a short one after */
            uint32_t mid;
            bae_rs_sinc_stages(r, q, &mid);
            bae_rs_init(&rs, r, mid, BAE_RS_SINC);
            bae_rs_init(&rs_b, mid, q, BAE_RS_SINC_REST);
            filter_ready = 1;
        } else {
            bae_rs_init(&rs_b, q, q, BAE_RS_LINEAR);   /* none: a copy */
            filter_ready = bae_rs_init_fast(&rs, r, q, fk) != 0;   /* minimum phase: built in the background */
        }
        bae_rs_init(&rs2, p, kind == PCM ? p : p * 8, BAE_RS_DSD_STEP);
        if (!same_bits) { bae_sdm_init(&sdm[0], mk, b); bae_sdm_init(&sdm[1], mk, b); }
        if (fresh) prev[0] = prev[1] = 0;
        bae_ring_resync(&shm->ring);
        bae_io_set_rate(io, q);   /* baed builds the effects for the processing rate */
        atomic_store(&out_rate, q);
        atomic_store(&stage_rate, p);
        atomic_store(&out_kind, kind);
        atomic_store(&out_dsd, b ? b / family(b) : 0);
    }
    if (!filter_ready && bae_rs_init_fast(&rs, r, cur_q, fk) == 1) {   /* it's built: in from here */
        filter_ready = 1;
        cut_here(&out_cut, kind == PCM ? p : p * 8);
    }
    bool m = over_left || atomic_load(&hush) || atomic_load(&want_rate) != gr || atomic_load(&want_phys) != gp || (gr && gr != wire);
    if (m != was_mute) cut_here(&out_cut, kind == PCM ? p : p * 8);
    mute = was_mute = m;
    atomic_store(&quiet, m && !out_cut.left);
    if (over_left && !out_cut.left) {   /* too much for this Mac: nothing is worked out while it rests */
        silence_out(kind, out, frames, bpf, w);
        over_left -= over_left < frames ? over_left : frames;
        if (!over_left) { bae_ring_resync(&shm->ring); in_cut = (cut){ 0 }; was_silent = true; }
        return;
    }
    uint64_t cpu0 = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
    make(kind, w, out, frames, r, b, p, bpf);
    if (over_left) return;
    cpu_ns += clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID) - cpu0;
    sound_ns += (uint64_t)frames * 1000000000u / (wire ? wire : r);
    if (sound_ns >= 200000000u) {
        if ((double)cpu_ns > over_limit * (double)sound_ns) { over_left = 5 * (wire ? wire : r); atomic_fetch_add(&over_count, 1); }
        cpu_ns = sound_ns = 0;
    }
}
void drv_set_ppb(int64_t p) { atomic_store(&shm->ppb, p > BAE_PPB_CAP ? BAE_PPB_CAP : p < -BAE_PPB_CAP ? -BAE_PPB_CAP : p); }

drv_stats drv_get_stats(void)
{
    bae_ring_stats s = bae_ring_get_stats(&shm->ring, atomic_load(&shm->rate));
    return (drv_stats){ s.silent, s.resyncs, s.level_ms };
}
