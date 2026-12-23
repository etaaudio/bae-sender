/* Clock following (design: Technical Plan -> Clock following).
 * SPDX-License-Identifier: MIT
 *
 * One PI loop on the buffer level. Feed it every STATUS; it returns the rate
 * offset (ppb, positive = Mac runs faster) for the plug-in's timeline. */
#ifndef ETA_CLOCK_H
#define ETA_CLOCK_H

#include <stdbool.h>
#include <stdint.h>
#include "eta_tuning.h"

typedef struct {
    uint32_t frame_rate;
    double   target_ms;       /* level to hold: the receiver's BUFFER_MS (ETA_TARGET_MS by default) */
    int64_t  ppb;             /* applied offset, slewed and capped */
    double   integral;        /* ms*s; holds the DAC's offset */
    double   levels[ETA_LEVEL_AVG_N];
    uint32_t nlev, ilev;
    uint64_t last_status_ns;
    bool     have_status;
    bool     running;         /* first STATUS with ALSA running seen */
    bool     paused;          /* after an underrun, until back inside the band */
    bool     frozen;          /* no STATUS for 500 ms */
} eta_clock;

void    eta_clock_init(eta_clock *c, uint32_t frame_rate, int64_t saved_ppb, double saved_integral);
int64_t eta_clock_on_status(eta_clock *c, uint64_t sender_pos, uint64_t played_pos, bool alsa_running, uint64_t now_ns);
/* For on_status's sender_pos: the position as if the frames left evenly instead of a cycle at a time, half a cycle behind.
 * Else the level read depends on where in a cycle a STATUS lands. The two slide past each other over minutes, and the loop
 * follows: up to 4 ms of buffer at a 4 ms cycle. last_send_ns: when the frames before sender_pos left, on now_ns's clock. */
uint64_t eta_clock_sent(const eta_clock *c, uint64_t sender_pos, uint64_t last_send_ns, uint64_t now_ns, uint32_t cycle_us);
int64_t eta_clock_tick(eta_clock *c, uint64_t now_ns);
void    eta_clock_underrun(eta_clock *c);
/* The receiver's buffer level (CAPS BUFFER_MS); out-of-range values are clamped to 10..500. */
void    eta_clock_set_target(eta_clock *c, uint32_t ms);
/* Revision 1.12: the level in us, 250..500,000. Below 10 ms the loop is tighter: the buffer has no room to be off. */
void    eta_clock_set_target_us(eta_clock *c, uint32_t us);
void    eta_clock_save(const eta_clock *c, int64_t *ppb, double *integral);

/* Averaged level in ms (diagnostics and tests). */
double  eta_clock_level_ms(const eta_clock *c);

#endif
