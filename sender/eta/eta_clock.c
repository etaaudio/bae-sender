/* SPDX-License-Identifier: MIT */
#include "eta_clock.h"
#include <string.h>

void eta_clock_init(eta_clock *c, uint32_t frame_rate, int64_t saved_ppb, double saved_integral)
{
    memset(c, 0, sizeof *c);
    c->frame_rate = frame_rate;
    c->target_ms = ETA_TARGET_MS;
    c->ppb = saved_ppb > ETA_PPB_CAP ? ETA_PPB_CAP : saved_ppb < -ETA_PPB_CAP ? -ETA_PPB_CAP : saved_ppb;
    c->integral = saved_integral;
}

double eta_clock_level_ms(const eta_clock *c)
{
    if (!c->nlev) return 0;
    double s = 0;
    for (uint32_t i = 0; i < c->nlev; i++) s += c->levels[i];
    return s / c->nlev;
}

int64_t eta_clock_on_status(eta_clock *c, uint64_t sender_pos, uint64_t played_pos, bool alsa_running, uint64_t now_ns)
{
    double dt = c->have_status ? (double)(now_ns - c->last_status_ns) * 1e-9 : 0.1;
    if (dt > 0.5) dt = 0.5;          /* after a freeze, don't integrate the gap */
    c->last_status_ns = now_ns;
    c->have_status = true;
    c->frozen = false;

    /* Signed: the receiver may briefly report played ahead of sent. */
    double level = (double)(int64_t)(sender_pos - played_pos) * 1000.0 / c->frame_rate;
    c->levels[c->ilev] = level;
    c->ilev = (c->ilev + 1) % ETA_LEVEL_AVG_N;
    if (c->nlev < ETA_LEVEL_AVG_N) c->nlev++;

    if (alsa_running) c->running = true;
    if (!c->running) return c->ppb;  /* startup: hold the saved offset */

    double err = eta_clock_level_ms(c) - c->target_ms;
    if (c->paused && err > -ETA_RESUME_BAND_MS && err < ETA_RESUME_BAND_MS) c->paused = false;

    /* Integrate unless paused, or unless the output is pinned at the cap and
     * the error would push it further (anti-windup). */
    double p = ETA_KP_PPM_PER_MS * err;
    double want = -(p + ETA_KI_PPM_PER_MS_S * (c->integral + err * dt)) * 1000.0;
    bool pinned = (want > ETA_PPB_CAP && err < 0) || (want < -ETA_PPB_CAP && err > 0);
    if (!c->paused && !pinned) c->integral += err * dt;

    double target = -(p + ETA_KI_PPM_PER_MS_S * c->integral) * 1000.0;
    if (target > ETA_PPB_CAP) target = ETA_PPB_CAP;
    if (target < -ETA_PPB_CAP) target = -ETA_PPB_CAP;

    double step = ETA_SLEW_PPB_PER_S * dt, d = target - (double)c->ppb;
    if (d > step) d = step;
    if (d < -step) d = -step;
    c->ppb += (int64_t)d;
    return c->ppb;
}

int64_t eta_clock_tick(eta_clock *c, uint64_t now_ns)
{
    if (c->have_status && now_ns - c->last_status_ns > ETA_STATUS_TIMEOUT_NS) c->frozen = true;
    return c->ppb;                   /* frozen or not, the offset holds between STATUS */
}

/* Levels from before the underrun would let the average look back in the
 * band at once, so the window restarts. */
void eta_clock_underrun(eta_clock *c)
{
    c->paused = true;
    c->nlev = c->ilev = 0;
}

void eta_clock_save(const eta_clock *c, int64_t *ppb, double *integral)
{
    *ppb = c->ppb;
    *integral = c->integral;
}

void eta_clock_set_target(eta_clock *c, uint32_t ms)
{
    if (ms < ETA_BUFFER_MIN_MS) ms = ETA_BUFFER_MIN_MS;
    if (ms > ETA_BUFFER_MAX_MS) ms = ETA_BUFFER_MAX_MS;
    c->target_ms = ms;
}
