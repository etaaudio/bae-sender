/* See update.h. SPDX-License-Identifier: MPL-2.0 */
#include "../eta-sender/mac/Daemon/update.c"   /* MIT: sender/LICENSE-ETA */
#include "update.h"
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static update_run run;
static bae_rx rx;
static uint8_t target[ETA_DEVID_LEN];   /* the receiver being updated */
static _Atomic bool active;
static _Atomic uint64_t fade_until;

bool bae_updating(void) { return atomic_load(&active); }
bool bae_update_fading(uint64_t now) { return now < atomic_load(&fade_until); }
static uint64_t ticked;   /* when the sender's thread last looked */

/* the sender's clock (main.c mono) */
static uint64_t mono(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static bool ours(const uint8_t *id) { return !memcmp(id, target, sizeof target); }

/* under mu */
static void changed(void)
{
    static const char *const say[] = { "", "asking the receiver", "sending", "the receiver writes its card", "waiting for the new version", "keeping the new version", "done", "failed: " };
    static int was;
    if (run.st != was) fprintf(stderr, "baed: update to %s %s: %s%s\n", run.u.system, run.u.version, say[run.st], run.st == UPD_FAILED ? run.error : "");
    was = run.st;
    atomic_store(&active, update_active(&run));
}

void bae_update_seen(const bae_rx *now)
{
    if (pthread_mutex_trylock(&mu)) return;
    rx = *now;
    pthread_mutex_unlock(&mu);
}

size_t bae_update_next(uint64_t now, uint16_t epoch, const uint8_t id[ETA_DEVID_LEN], uint8_t *b, size_t cap)
{
    if (!bae_updating() || pthread_mutex_trylock(&mu)) return 0;
    ticked = now;
    size_t n = update_next(&run, now, epoch, b, cap);   /* its time runs on, also while the receiver is away */
    changed();
    if (!ours(id)) { n = 0; run.waiting = false; }
    pthread_mutex_unlock(&mu);
    return n;
}

void bae_update_tick(void)
{
    static uint8_t b[ETA_MAX_PACKET];
    static const uint8_t none[ETA_DEVID_LEN];
    uint64_t now = mono();
    pthread_mutex_lock(&mu);
    bool alone = now > ticked && now - ticked > S;
    pthread_mutex_unlock(&mu);
    if (alone) bae_update_next(now, 0, none, b, sizeof b);
}

void bae_update_answer(const uint8_t id[ETA_DEVID_LEN], const eta_tlv_index *t, uint64_t now)
{
    if (!bae_updating() || pthread_mutex_trylock(&mu)) return;   /* it is asked again */
    if (ours(id)) { update_answer(&run, t, now); changed(); }
    pthread_mutex_unlock(&mu);
}

bool bae_update_caps(const bae_rx *now)
{
    if (!bae_updating()) return true;
    if (pthread_mutex_trylock(&mu)) return false;
    if (ours(now->id)) { update_caps(&run, now->system, now->version, now->dac, now->epoch); changed(); }
    pthread_mutex_unlock(&mu);
    return true;
}

const char *bae_update_start(uint8_t *file, size_t size, eta_update *what)
{
    pthread_mutex_lock(&mu);
    const char *e = !rx.ready ? "No receiver is connected." : rx.group ? "Choose one receiver first: a group can't be updated at once." : NULL;
    if (!e && what) e = update_check(file, size, rx.system, rx.version, what);
    if (e || what) free(file);
    else {
        if (!(e = update_start(&run, file, size, rx.system, rx.version, rx.dac, rx.epoch, rx.room, 0))) {
            uint64_t now = mono();   /* after the check: a large file takes a moment */
            memcpy(target, rx.id, sizeof target);
            run.began = run.heard = ticked = now;
            run.rest = now + 200 * 1000000ull + rx.buffer_us * 1000ull;
            atomic_store(&fade_until, run.rest);
            changed();
        }
    }
    pthread_mutex_unlock(&mu);
    return e;
}

void bae_update_json(char *out, size_t cap)
{
    static const char *const name[] = { "", "asking", "sending", "writing", "restarting", "keeping", "done", "failed" };
    pthread_mutex_lock(&mu);   /* system, version and the errors have no quotes: eta_system_parse, eta_update_parse, update.c */
    int n = snprintf(out, cap, "\"rx_system\":\"%s\",\"rx_version\":\"%s\",\"update\":", rx.system, rx.version);
    if (!run.st) snprintf(out + n, cap - (size_t)n, "null");
    else snprintf(out + n, cap - (size_t)n, "{\"state\":\"%s\",\"system\":\"%s\",\"version\":\"%s\",\"percent\":%d,\"error\":%s%s%s}", name[run.st], run.u.system, run.u.version,
                  update_percent(&run), run.st == UPD_FAILED ? "\"" : "", run.st == UPD_FAILED ? run.error : "null", run.st == UPD_FAILED ? "\"" : "");
    pthread_mutex_unlock(&mu);
}
