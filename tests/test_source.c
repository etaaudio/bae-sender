/* baed's source: the driver's ring through BAE's effects into the wire format (sender/source_bae.c).
 * SPDX-License-Identifier: MPL-2.0 */
#include "bae_shm.h"
#include "eta_format.h"
#include "io.h"
#include "source_drv.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "eta_proto.h"

void bae_src_init(bae_shm *s, bae_io *i);
bool bae_src_heard(void);
void bae_src_set_target(uint32_t hz);

/* stand-ins for the sender (eta_send.c): the wire rate, and the receiver's format list */
static uint32_t wire = 48000;
static eta_cap_entry caps[32];
static uint32_t ncaps;
static int dsd_choice;
uint32_t eta_send_rate(void) { return wire; }
int eta_send_dsd(void) { return dsd_choice; }
uint32_t eta_send_caps(eta_cap_entry *out, uint32_t max)
{
    uint32_t n = ncaps < max ? ncaps : max;
    memcpy(out, caps, n * sizeof *out);
    return n;
}

/* The format for a stream that has stopped for a moment: one that plays fades out first (tests/test_amp.c). */
static drv_format next_format(void) { usleep(210000); return drv_get_format(); }

int main(void)
{
    bae_shm *shm = calloc(1, sizeof *shm);
    bae_ring_resync(&shm->ring);
    atomic_store(&shm->rate, 48000);
    atomic_store(&shm->running, 1);
    bae_io *io = bae_io_create(1024);
    bae_settings s;
    bae_settings_default(&s);
    bae_io_set_rate(io, 48000);
    bae_io_set_on(io, 0);   /* Tone off: what comes out must be what went in */
    bae_io_set_settings(io, &s);
    bae_build *b = bae_build_new(48000, &s, NULL);
    assert(b && !bae_io_publish(io, b));
    static float still[2 * 4800];   /* 100 ms: past the fade-in every start has */
    AudioBufferList quiet = { 1, { { 2, sizeof still, still } } };
    bae_io_proc(0, NULL, &quiet, NULL, &quiet, NULL, io);
    bae_src_init(shm, io);
    static const uint32_t pcm[] = { 44100, 48000, 88200, 96000, 176400, 192000 };   /* a DAC like the Eitr 2 */
    for (int i = 0; i < 6; i++) caps[ncaps++] = (eta_cap_entry){ ETA_FMT_S32_LE, pcm[i] };

    drv_format f = next_format();
    assert(drv_open() == 0 && f.rate == 48000 && f.known && f.running && f.phys == ETA_PHYS_F32);

    /* 200 ms of a 1 kHz sine at half scale in the ring, read back 30 ms behind as S32 */
    float in[2 * 480];
    for (int k = 0; k < 20; k++) {
        for (int i = 0; i < 480; i++) in[2 * i] = in[2 * i + 1] = 0.5f * sinf(2 * (float)M_PI * 1000 * (float)(k * 480 + i) / 48000);
        bae_ring_write(&shm->ring, in, 480);
    }
    static uint8_t out[480 * 8];
    drv_read(ETA_FMT_S32_LE, out, 480, 0);
    double peak = 0;
    for (int i = 0; i < 480 * 2; i++) { double v = fabs((double)(int32_t)eta_get32(out + 4 * i) / 2147483648.0); if (v > peak) peak = v; }
    assert(peak > 0.49 && peak < 0.51);
    assert(drv_get_stats().silent == 0);
    assert(bae_src_heard());   /* the apps' audio had sound */

    /* a late sender: 600 ms waiting, most of it owed to the next reads, so nothing is skipped and it all
     * comes out in order; the same 600 ms with nothing owed is too far behind and jumps */
    bae_ring_resync(&shm->ring);
    drv_read(ETA_FMT_S32_LE, out, 480, 0);   /* 20 ms left in the ring */
    uint64_t jumps = drv_get_stats().resyncs, silent = drv_get_stats().silent;
    for (int k = 0; k < 58; k++) {
        for (int i = 0; i < 480; i++) in[2 * i] = in[2 * i + 1] = (float)(k + 1) / 64;
        bae_ring_write(&shm->ring, in, 480);
    }
    for (int k = 0; k < 57; k++) drv_read(ETA_FMT_S32_LE, out, 480, (uint32_t)(56 - k) * 480);
    assert(drv_get_stats().resyncs == jumps && drv_get_stats().silent == silent);
    assert((int32_t)eta_get32(out) == 55 << 25);   /* 2 blocks were left, then 57 read: the 55th written */
    for (int k = 0; k < 58; k++) bae_ring_write(&shm->ring, in, 480);
    drv_read(ETA_FMT_S32_LE, out, 480, 0);
    assert(drv_get_stats().resyncs == jumps + 1);
    for (int i = 0; i < 480; i++) in[2 * i] = in[2 * i + 1] = 0.5f * sinf(2 * (float)M_PI * 1000 * (float)i / 48000);

    /* every send cycle gives the same audio: 125 us (6 frames a read) as 4 ms (192) */
    static uint8_t whole[1920 * 8], small[1920 * 8];
    for (int pass = 0; pass < 2; pass++) {
        uint32_t step = pass ? 6 : 192;
        for (int k = 0; k < 8; k++) {   /* the same 40 ms twice: what the first read finds is the same in both passes */
            if (k == 4) { bae_ring_resync(&shm->ring); drv_read(ETA_FMT_S32_LE, out, 480, 0); }
            for (int i = 0; i < 480; i++) in[2 * i] = in[2 * i + 1] = (float)(k % 4 * 480 + i) / 4096;
            bae_ring_write(&shm->ring, in, 480);
        }
        for (uint32_t at = 0; at < 1920; at += step) drv_read(ETA_FMT_S32_LE, (pass ? small : whole) + at * 8, step, 0);
    }
    assert(!memcmp(whole, small, sizeof whole) && eta_get32(whole + 1919 * 8) != 0);
    for (int i = 0; i < 480; i++) in[2 * i] = in[2 * i + 1] = 0.5f * sinf(2 * (float)M_PI * 1000 * (float)i / 48000);

    /* processing rate 4x at the source's rate: the effects at 192 kHz, sent at 48 kHz, the tone kept */
    void bae_src_set_processing(uint32_t factor);
    uint32_t bae_src_out_rate(void), bae_src_stage_rate(void);
    bae_src_set_processing(4);
    for (int k = 0; k < 20; k++) bae_ring_write(&shm->ring, in, 480);
    static uint8_t o48[480 * 8];
    drv_read(ETA_FMT_S32_LE, o48, 480, 0);   /* re-sets up at 192 kHz, from 30 ms behind */
    for (int k = 0; k < 40; k++) bae_ring_write(&shm->ring, in, 480);
    drv_read(ETA_FMT_S32_LE, o48, 480, 0); drv_read(ETA_FMT_S32_LE, o48, 480, 0);
    assert(bae_src_out_rate() == 192000 && bae_src_stage_rate() == 48000);
    peak = 0;
    for (int i = 0; i < 480 * 2; i++) { double v = fabs((double)(int32_t)eta_get32(o48 + 4 * i) / 2147483648.0); if (v > peak) peak = v; }
    assert(peak > 0.48 && peak < 0.52);
    bae_src_set_processing(1);

    /* output rate: at most 100 kHz gives the DAC's 96 kHz; the highest gives 192 kHz, and the stream
     * at 192 kHz carries the same tone at the same level */
    bae_src_set_target(100000);
    assert(next_format().rate == 96000);
    bae_src_set_target(1);
    assert(next_format().rate == 192000);
    wire = 192000;
    static uint8_t o4[480 * 4 * 8];
    for (int k = 0; k < 20; k++) bae_ring_write(&shm->ring, in, 480);
    drv_read(ETA_FMT_S32_LE, o4, 480 * 4, 0);   /* resyncs to 30 ms behind and starts the filter */
    for (int k = 0; k < 20; k++) {
        for (int i = 0; i < 480; i++) in[2 * i] = in[2 * i + 1] = 0.5f * sinf(2 * (float)M_PI * 1000 * (float)((k + 20) * 480 + i) / 48000);
        bae_ring_write(&shm->ring, in, 480);
    }
    drv_read(ETA_FMT_S32_LE, o4, 480 * 4, 0);
    drv_read(ETA_FMT_S32_LE, o4, 480 * 4, 0);
    peak = 0;
    for (int i = 0; i < 480 * 4 * 2; i++) { double v = fabs((double)(int32_t)eta_get32(o4 + 4 * i) / 2147483648.0); if (v > peak) peak = v; }
    assert(peak > 0.49 && peak < 0.51);

    /* DSD: this DAC lists no native DSD and PCM to 192 kHz. Automatic never sends DoP: the DAC's highest PCM.
     * With DoP chosen, DSD256 and DSD128 can't go as DoP
     * (705.6, 352.8 kHz): DSD64 as DoP at 176.4 kHz, from a 44.1 kHz source */
    atomic_store(&shm->rate, 44100);
    bae_src_set_target(256);
    drv_format d = next_format();
    assert(d.rate == 192000 && d.phys == ETA_PHYS_F32);
    dsd_choice = 2;
    d = next_format();
    assert(d.rate == 176400 && d.phys == ETA_PHYS_S24_4);
    wire = 176400;
    static uint8_t dop[64 * 8];
    drv_read(ETA_FMT_S32_LE, dop, 64, 0);
    for (int i = 0; i < 64; i++) {   /* DoP markers: 0x05 and 0xFA by turns, the same on both channels */
        uint8_t mk = dop[8 * i + 3], mk2 = dop[8 * i + 7];
        assert(mk == (i % 2 ? 0xFA : 0x05) && mk2 == mk && dop[8 * i] == 0);
    }
    dsd_choice = 0;
    /* with native DSD256 listed, Automatic sends DSD256 native at its word rate */
    caps[ncaps++] = (eta_cap_entry){ ETA_FMT_DSD_U32_BE, 352800 };
    d = next_format();
    assert(d.rate == 352800 && d.phys == ETA_PHYS_DSD32);
    /* the DSD setting: DoP only leaves native DSD256 alone (DSD64 as DoP again); native never sends DoP; PCM sends no DSD */
    dsd_choice = 2;
    d = next_format();
    assert(d.rate == 176400 && d.phys == ETA_PHYS_S24_4);
    dsd_choice = 1;
    d = next_format();
    assert(d.rate == 352800 && d.phys == ETA_PHYS_DSD32);
    ncaps--;
    assert(next_format().phys == ETA_PHYS_F32);
    ncaps++;
    dsd_choice = 3;
    d = next_format();
    assert(d.rate == 192000 && d.phys == ETA_PHYS_F32);
    dsd_choice = 0;
    next_format();
    wire = 352800;
    static uint8_t dsd[256 * 8];
    for (int k = 0; k < 40; k++) bae_ring_write(&shm->ring, in, 480);
    drv_read(ETA_FMT_DSD_U32_BE, dsd, 256, 0);
    /* silence from the apps reads as silence, though the DSD bytes aren't zero */
    float zero[2 * 480] = { 0 };
    for (int k = 0; k < 40; k++) bae_ring_write(&shm->ring, zero, 480);
    bae_ring_resync(&shm->ring);
    drv_read(ETA_FMT_DSD_U32_BE, dsd, 64, 0);
    assert(!bae_src_heard());
    for (int k = 0; k < 40; k++) bae_ring_write(&shm->ring, in, 480);
    bae_ring_resync(&shm->ring);
    drv_read(ETA_FMT_DSD_U32_BE, dsd, 256, 0);
    /* DSD1024 native (45 Mbit/s a channel, both channels' modulators at once) */
    caps[ncaps++] = (eta_cap_entry){ ETA_FMT_DSD_U32_BE, 1411200 };
    bae_src_set_target(1024);
    d = next_format();
    assert(d.rate == 1411200 && d.phys == ETA_PHYS_DSD32);
    wire = 1411200;
    for (int k = 0; k < 40; k++) bae_ring_write(&shm->ring, in, 480);
    bae_ring_resync(&shm->ring);
    drv_read(ETA_FMT_DSD_U32_BE, dsd, 256, 0);
    int ones1024 = 0;
    for (int i = 0; i < 256 * 8; i++) ones1024 += __builtin_popcount(dsd[i]);
    assert(ones1024 > 256 * 64 * 0.3 && ones1024 < 256 * 64 * 0.7);
    bae_src_set_target(256);
    wire = 352800;
    for (int k = 0; k < 40; k++) bae_ring_write(&shm->ring, in, 480);
    bae_ring_resync(&shm->ring);
    drv_read(ETA_FMT_DSD_U32_BE, dsd, 256, 0);
    int ones = 0;
    for (int i = 0; i < 256 * 8; i++) ones += __builtin_popcount(dsd[i]);
    assert(ones > 256 * 64 * 0.3 && ones < 256 * 64 * 0.7);   /* a live bitstream, near half ones */

    /* the clock offset goes to the driver, capped */
    drv_set_ppb(-21000);
    assert(atomic_load(&shm->ppb) == -21000);
    drv_set_ppb(INT64_MAX);
    assert(atomic_load(&shm->ppb) == BAE_PPB_CAP);
    puts("test_source: ok");
    return 0;
}
