/* BAE's ETA sender: ETA's eta-send (eta_send.c) on a thread in BAE Player. SPDX-License-Identifier: MPL-2.0
 *
 * It sends what apps play to BAE, after the effects, over ETA's IPv6 link-local UDP binding (no
 * privileges), with its own DEVICE_ID, so the receiver pairs it as a sender of its own next to the
 * Mac's ETA. The receiver's "newest music wins" switches between them. The status the sender would
 * give eta-tui comes here instead, for BAE Player's window. */
#include "sender.h"
#include "status.h"
#include "update.h"
#include <SystemConfiguration/SystemConfiguration.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int eta_send_main(int argc, char **argv);
void eta_send_stop(void);

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static char status_json[16384], peers_json[8192], iface[64], idfile[1024];   /* ETA's own sizes */
static pthread_t thread;
static _Atomic int running, stopping, unpair_asked, mode_asked;   /* mode_asked: 0 none, else the mode + 1 */
static _Atomic int mode_now;   /* kept across the sender's restarts (a new interface, a fault) */
static _Atomic int dsd_asked;    /* 0 none, else the choice + 1 */
static _Atomic int autoswitch_asked;   /* 0 none, 1 off, 2 on */
static _Atomic uint32_t cycle_asked;       /* us */
static _Atomic uint32_t rx_buffer_asked;   /* us, as ETA's status_take_rx_buffer gives it */
static _Atomic uint32_t rx_block_asked;    /* 0 none, else us + 1 (1: automatic) */
/* Text requests from baed (validated there), taken once by the sender's loop; "" = none. */
static char pair_asked[2 * ETA_DEVID_LEN + 1], output_asked[4 * 66], group_asked[8 * 66];
static bool group_set;   /* "" is a request too: one receiver */

/* The name the receiver lists this sender by (HELLO's NAME): "BAE on <Computer Name>", the Mac's own
 * name from System Settings > General > Sharing, so its pairing list tells BAE from the Mac's ETA
 * ("ETA on ..."). Cut at a character boundary to the 63 bytes the receiver keeps. */
void bae_sender_name(char *out, size_t cap)
{
    char host[256] = "";
    CFStringRef cn = SCDynamicStoreCopyComputerName(NULL, NULL);
    if (!cn || !CFStringGetCString(cn, host, sizeof host, kCFStringEncodingUTF8)) gethostname(host, sizeof host - 1);
    if (cn) CFRelease(cn);
    size_t n = (size_t)snprintf(out, cap, "BAE on %s", host[0] ? host : "this Mac");
    if (n >= cap) n = cap - 1;
    while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80) n--;   /* not inside a UTF-8 character */
    out[n] = 0;
}

/* ---- status.h, for eta_send.c ---- */
const char *status_default_path(void) { return ""; }
int status_start(const char *path) { (void)path; return 0; }
void status_publish(const char *status, const char *peers, const char *interfaces)
{
    (void)interfaces;
    pthread_mutex_lock(&mu);
    snprintf(status_json, sizeof status_json, "%s", status);
    snprintf(peers_json, sizeof peers_json, "%s", peers);
    pthread_mutex_unlock(&mu);
}
bool status_take_unpair(void) { return atomic_exchange(&unpair_asked, 0); }
uint32_t status_take_cycle(void) { return atomic_exchange(&cycle_asked, 0); }
uint32_t status_take_rx_buffer(void) { return atomic_exchange(&rx_buffer_asked, 0); }
int status_take_rx_block(void) { return (int)atomic_exchange(&rx_block_asked, 0) - 1; }
int status_take_dsd(void) { return atomic_exchange(&dsd_asked, 0) - 1; }
int status_take_autoswitch(void) { return atomic_exchange(&autoswitch_asked, 0) - 1; }
int status_take_mode(void) { return atomic_exchange(&mode_asked, 0) - 1; }
int status_take_ahead(void) { return -1; }   /* BAE stores no songs, and chooses its network when it starts */
bool status_take_interface(char *out, size_t cap) { (void)out; (void)cap; return false; }
void status_interface(const char *mode, const char *name) { (void)mode; (void)name; }
static bool take(char *box, bool *set, char *out, size_t cap)
{
    pthread_mutex_lock(&mu);
    bool got = set ? *set : box[0] != 0;
    if (got) { snprintf(out, cap, "%s", box); box[0] = 0; if (set) *set = false; }
    pthread_mutex_unlock(&mu);
    return got;
}
bool status_take_rx_pair(char out[2 * ETA_DEVID_LEN + 1]) { return take(pair_asked, NULL, out, 2 * ETA_DEVID_LEN + 1); }
bool status_take_rx_output(char *out, size_t cap) { return take(output_asked, NULL, out, cap); }
bool status_take_group(char *out, size_t cap) { return take(group_asked, &group_set, out, cap); }

/* ---- the thread: run eta-send; if it returns (the interface went, a fault), start again ---- */
static void *run(void *arg)
{
    (void)arg;
    pthread_setname_np("BAE sender");
    while (!atomic_load(&stopping)) {
        char a0[] = "eta-send", a1[] = "--iface", a3[] = "--udp", a4[] = "--driver", a5[] = "--device-id-file";
        char *argv[] = { a0, a1, iface, a3, a4, a5, idfile, NULL };
        atomic_store(&mode_asked, atomic_load(&mode_now) + 1);
        int code = eta_send_main(7, argv);
        if (atomic_load(&stopping)) break;
        pthread_mutex_lock(&mu);
        snprintf(status_json, sizeof status_json, "{\"state\":\"RESTARTING\",\"exit\":%d}", code);
        pthread_mutex_unlock(&mu);
        for (int i = 0; i < 20 && !atomic_load(&stopping); i++) usleep(100000);   /* 2 s, then try again */
    }
    return NULL;
}

int bae_sender_start(const char *ifname, const char *device_id_file)
{
    if (atomic_load(&running)) return 0;
    snprintf(iface, sizeof iface, "%s", ifname);
    snprintf(idfile, sizeof idfile, "%s", device_id_file);
    atomic_store(&stopping, 0);
    if (pthread_create(&thread, NULL, run, NULL)) return -1;
    atomic_store(&running, 1);
    return 0;
}

void bae_sender_stop(void)
{
    if (!atomic_load(&running)) return;
    atomic_store(&stopping, 1);
    eta_send_stop();   /* closes the stream (CLOSE to the receiver) and returns */
    pthread_join(thread, NULL);
    atomic_store(&running, 0);
    pthread_mutex_lock(&mu);
    status_json[0] = peers_json[0] = 0;
    pthread_mutex_unlock(&mu);
}

size_t bae_sender_status(char *out, size_t cap)
{
    pthread_mutex_lock(&mu);
    size_t n = (size_t)snprintf(out, cap, "%s", status_json);
    if (n && n < cap && out[n - 1] == '}') {   /* and what ETA's code doesn't know: the update of the receiver */
        char u[512];
        bae_update_json(u, sizeof u);
        n = n - 1 + (size_t)snprintf(out + n - 1, cap - n + 1, ",%s}", u);
    }
    pthread_mutex_unlock(&mu);
    return n;
}

size_t bae_sender_peers(char *out, size_t cap)
{
    pthread_mutex_lock(&mu);
    size_t n = (size_t)snprintf(out, cap, "%s", peers_json);
    pthread_mutex_unlock(&mu);
    return n;
}

void bae_sender_unpair(void) { atomic_store(&unpair_asked, 1); }
void bae_sender_mode(int m) { atomic_store(&mode_now, m); atomic_store(&mode_asked, m + 1); }
void bae_sender_set_rx_buffer(uint32_t us) { atomic_store(&rx_buffer_asked, us); }
void bae_sender_set_rx_block(uint32_t us) { atomic_store(&rx_block_asked, us + 1); }
void bae_sender_set_cycle(uint32_t us) { atomic_store(&cycle_asked, us); }
void bae_sender_autoswitch(bool on) { atomic_store(&autoswitch_asked, on + 1); }
void bae_sender_set_dsd(int how) { atomic_store(&dsd_asked, how + 1); }
static void put(char *box, size_t cap, bool *set, const char *v)
{
    pthread_mutex_lock(&mu);
    snprintf(box, cap, "%s", v);
    if (set) *set = true;
    pthread_mutex_unlock(&mu);
}
void bae_sender_rx_pair(const char *hex) { put(pair_asked, sizeof pair_asked, NULL, hex); }
void bae_sender_rx_output(const char *ids) { put(output_asked, sizeof output_asked, NULL, ids); }
void bae_sender_group(const char *list) { put(group_asked, sizeof group_asked, &group_set, list); }
