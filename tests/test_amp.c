/* The whole path to the DAC with the style that made the most DC, Asymmetric at full drive: every upsampler, output
 * rate, processing rate and DSD, one after another without stopping. What goes out has no DC and changing over leaves
 * no thump. SPDX-License-Identifier: MPL-2.0 */
#include "bae_shm.h"
#include "eta_format.h"
#include "eta_proto.h"
#include "io.h"
#include "source_drv.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void bae_src_init(bae_shm *s, bae_io *i);
void bae_src_set_target(uint32_t hz);
void bae_src_set_processing(uint32_t factor);
void bae_src_set_filter(int kind);
uint32_t bae_src_out_rate(void);
static uint32_t wire = 48000;
uint32_t eta_send_rate(void) { return wire; }
int eta_send_dsd(void) { return 0; }
static const eta_cap_entry caps[] = { { ETA_FMT_S32_LE, 48000 }, { ETA_FMT_S32_LE, 96000 }, { ETA_FMT_S32_LE, 192000 }, { ETA_FMT_DSD_U32_BE, 384000 } };
uint32_t eta_send_caps(eta_cap_entry *out, uint32_t max) { (void)max; memcpy(out, caps, sizeof caps); return 4; }

static bae_io *io;
static bae_settings s;
static double t48, lp1, lp2, thump;   /* a 5 Hz low-pass's peak */

/* `ms` of music out at the current setting; the DC of its last second, and the thump over all of it. */
static double play(bae_shm *shm, int ms)
{
    static uint8_t out[4096 * 8];
    static uint32_t built;
    double dc = 0, n = 0;
    for (int at = 0; at < ms; at += 10) {
        float in[2 * 480];
        for (int i = 0; i < 480; i++, t48 += 1.0 / 48000)
            in[2 * i] = in[2 * i + 1] = (float)(0.3 * (sin(2 * M_PI * 50 * t48) + sin(2 * M_PI * 60 * t48) + sin(2 * M_PI * 1000 * t48)));
        bae_ring_write(&shm->ring, in, 480);
        drv_format f = drv_get_format();
        wire = f.rate;
        uint32_t frames = wire / 100;
        eta_format w = f.phys == ETA_PHYS_DSD32 ? ETA_FMT_DSD_U32_BE : ETA_FMT_S32_LE;
        drv_read(w, out, frames, 0);
        if (bae_src_out_rate() != built) {   /* as baed does */
            built = bae_src_out_rate();
            bae_io_set_rate(io, built);
            bae_build *b = bae_io_publish(io, bae_build_new((float)built, &s));
            bae_build_free(b);
        }
        bae_build_free(bae_io_take_retired(io));
        for (uint32_t i = 0; i < frames; i++) {
            uint32_t v = eta_get32(out + 8 * i);
            double x;
            if (f.phys == ETA_PHYS_DSD32) x = 2 * (2.0 * __builtin_popcount(v) / 32 - 1);   /* 50% is full scale */
            else if (f.phys == ETA_PHYS_S24_4) x = 2 * (2.0 * __builtin_popcount(v >> 8 & 0xFFFF) / 16 - 1);
            else x = (int32_t)v / 2147483648.0;
            double k = 2 * M_PI * 5 / wire;
            lp1 += (x - lp1) * k; lp2 += (lp1 - lp2) * k;
            thump = fmax(thump, fabs(lp2));
            if (at >= ms - 1000) { dc += x; n++; }
        }
    }
    return dc / n;
}

static double db(double x) { return 20 * log10(fabs(x) + 1e-12); }

int main(void)
{
    bae_shm *shm = calloc(1, sizeof *shm);
    bae_ring_resync(&shm->ring);
    atomic_store(&shm->rate, 48000);
    atomic_store(&shm->running, 1);
    io = bae_io_create(1024);
    bae_settings_default(&s);
    s.harm_kind = BAE_HARM_SAT; s.sat = 2; s.drive_db = 24; s.mix = 1; s.hp_hz = 60;
    bae_io_set_settings(io, &s);
    bae_src_init(shm, io);
    static const struct { const char *name; uint32_t target; int filter; uint32_t proc; } way[] = {
        { "48 kHz", 0, 0, 1 }, { "192 kHz, linear", 1, 0, 1 }, { "192 kHz, long", 1, 1, 1 }, { "192 kHz, minimum phase", 1, 2, 1 },
        { "192 kHz, processed at 768", 1, 0, 16 }, { "192 kHz, sinc", 1, 4, 1 }, { "48 kHz, processed at 384", 0, 1, 8 }, { "DSD64 or up", 64, 0, 1 }, { "DSD256", 256, 2, 1 }, { "48 kHz again", 0, 0, 1 },
    };
    int bad = 0;
    for (size_t k = 0; k < sizeof way / sizeof *way; k++) {
        bae_src_set_target(way[k].target); bae_src_set_filter(way[k].filter); bae_src_set_processing(way[k].proc);
        thump = 0;
        double dc = play(shm, 2000);
        printf("Asymmetric +24 dB, %-26s out %7u: DC %6.1f dBFS, below 5 Hz while changing %6.1f\n", way[k].name, wire, db(dc), db(thump));
        bad += db(dc) > -55 || db(thump) > -20;
    }
    assert(!bad);
    puts("test_amp: ok");
    return 0;
}
