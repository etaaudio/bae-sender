/* baed's sender around ETA's unchanged main.c (sender/eta_send.c): it starts, stops, restarts from a clean state with
 * its saved settings, and an exit in ETA's code comes back here. On lo0 only: nothing leaves the Mac.
 * SPDX-License-Identifier: MPL-2.0 */
#include "sender.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static bool shows(const char *what)   /* within 4 s */
{
    static char j[16384];
    for (int i = 0; i < 40; i++) {
        bae_sender_status(j, sizeof j);
        if (strstr(j, what)) return true;
        usleep(100000);
    }
    fprintf(stderr, "no %s in %s\n", what, j);
    return false;
}

int main(void)
{
    char dir[] = "/tmp/bae-test-sender.XXXXXX", id[64], f[80];
    assert(mkdtemp(dir));
    snprintf(id, sizeof id, "%s/device_id", dir);
    bae_shm *shm = calloc(1, sizeof *shm);
    bae_ring_resync(&shm->ring);
    atomic_store(&shm->rate, 48000);
    bae_src_init(shm, bae_io_create(1024));
    bae_sender_mode(0);
    assert(!bae_sender_start("lo0", id));
    assert(shows("\"state\":\"DISCOVERING\"") && shows("\"dsd\":\"auto\"") && shows("\"cycle_setting_us\":500") && shows("\"auto_switch\":true") && shows("\"sender_mode\":\"normal\""));
    bae_sender_set_dsd(2); bae_sender_set_cycle(1000); bae_sender_autoswitch(false); bae_sender_mode(2);
    assert(shows("\"dsd\":\"dop\"") && shows("\"cycle_setting_us\":1000") && shows("\"auto_switch\":false") && shows("\"sender_mode\":\"standby\""));
    bae_sender_stop();
    assert(!bae_sender_start("lo0", id));
    assert(shows("\"dsd\":\"dop\"") && shows("\"cycle_setting_us\":1000") && shows("\"auto_switch\":false") && shows("\"sender_mode\":\"standby\""));
    bae_sender_stop();
    bae_sender_mode(0);   /* baed's mode wins over the one ETA's code saved */
    assert(!bae_sender_start("lo0", id));
    assert(shows("\"sender_mode\":\"normal\""));
    bae_sender_stop();
    assert(!bae_sender_start("nosuch0", id));
    assert(shows("RESTARTING"));
    bae_sender_stop();
    const char *files[] = { "auto_switch", "device_id", "dsd", "cycle_us", "sender_mode" };
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) { snprintf(f, sizeof f, "%s/%s", dir, files[i]); assert(!unlink(f)); }   /* saved here, nowhere else */
    assert(!rmdir(dir));
    puts("test_sender: ok");
    return 0;
}
