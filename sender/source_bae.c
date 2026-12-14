/* The BAE device as the sender's source (ETA's source_drv.h interface). SPDX-License-Identifier: MPL-2.0
 *
 * Apps play to BAE; BAE Player's tap runs the effects and writes the result to the ring (app/ring.c);
 * the sender reads it here. drv_set_ppb sets the rate the BAE device's clock runs at, so apps play
 * at the DAC's pace and the ring's level holds: nothing dropped, repeated or resampled, as ETA's
 * Windows driver source does (ETA windows/source_drv.c). BAE Player tells this file the device's
 * rate and whether anything is playing, and carries the offset to the driver ('bppb'). */
#include "source_drv.h"
#include "eta_format.h"
#include "ring.h"
#include <stdatomic.h>
#include <string.h>

#define LAG_MS 30.0   /* how far behind the tap we read: its callbacks come a buffer at a time */

static _Atomic uint32_t rate;
static _Atomic int running;
static _Atomic int64_t ppb;
static _Atomic int ppb_new;

/* BAE Player: the BAE device's rate (0 = no device) and whether apps play to it. */
void bae_src_set_device(uint32_t r, int playing)
{
    if (r != atomic_exchange(&rate, r)) bae_ring_resync();
    atomic_store(&running, playing != 0);
}

/* BAE Player: the offset the sender wants on the BAE device, if it changed since the last call. */
int bae_src_take_ppb(int64_t *out)
{
    if (!atomic_exchange(&ppb_new, 0)) return 0;
    *out = atomic_load(&ppb);
    return 1;
}

int drv_open(void) { return atomic_load(&rate) ? 0 : -1; }

drv_format drv_get_format(void)
{
    uint32_t r = atomic_load(&rate);
    return (drv_format){ r, ETA_PHYS_F32, r != 0, atomic_load(&running) != 0 };
}

void drv_read(eta_format w, uint8_t *out, uint32_t frames)
{
    static float tmp[2 * 4096];
    uint32_t r = atomic_load(&rate), bpf = eta_bytes_per_frame(w);
    while (frames) {
        uint32_t k = frames < 4096 ? frames : 4096;
        bae_ring_read(tmp, k, r ? r : 48000, LAG_MS);
        if (eta_convert(ETA_PHYS_F32, w, (const uint8_t *)tmp, out, k)) memset(out, 0, (size_t)k * bpf);
        out += (size_t)k * bpf;
        frames -= k;
    }
}

void drv_set_ppb(int64_t p)
{
    if (p != atomic_exchange(&ppb, p)) atomic_store(&ppb_new, 1);
}

drv_stats drv_get_stats(void)
{
    bae_ring_stats s = bae_ring_get_stats(atomic_load(&rate));
    return (drv_stats){ s.silent, s.resyncs, s.level_ms };
}
