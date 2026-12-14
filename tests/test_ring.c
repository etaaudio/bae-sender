/* The ring between the tap and the sender (app/ring.c). SPDX-License-Identifier: MPL-2.0 */
#include "ring.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

int main(void)
{
    float in[2 * 480], out[2 * 480];
    bae_ring *r = calloc(1, sizeof *r);
    bae_ring_resync(r);   /* as baed does when it makes the ring */
    /* 100 ms written (frame i holds i), read 30 ms behind: the first frame read is 70 ms in */
    for (int b = 0; b < 10; b++) {
        for (int i = 0; i < 480; i++) in[2 * i] = in[2 * i + 1] = (float)(b * 480 + i);
        bae_ring_write(r, in, 480);
    }
    assert(bae_ring_read(r, out, 480, 48000, 30.0) == 480);
    assert(out[0] == 3360.0f && out[2 * 479] == 3839.0f);
    /* continues where it left off, no gap */
    assert(bae_ring_read(r, out, 480, 48000, 30.0) == 480 && out[0] == 3840.0f);
    /* reading past the writer: the rest is silence, counted */
    assert(bae_ring_read(r, out, 480, 48000, 30.0) == 480 && bae_ring_read(r, out, 480, 48000, 30.0) == 0 && out[0] == 0.0f);
    assert(bae_ring_get_stats(r, 48000).silent == 480);
    /* a resync starts again at the lag */
    for (int i = 0; i < 480; i++) in[2 * i] = in[2 * i + 1] = 7.0f;
    for (int b = 0; b < 4; b++) bae_ring_write(r, in, 480);
    bae_ring_resync(r);
    assert(bae_ring_read(r, out, 480, 48000, 10.0) == 480 && out[0] == 7.0f);
    puts("test_ring: ok");
    return 0;
}
