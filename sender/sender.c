/* BAE's ETA sender: ETA's eta-send (eta_send.c) on a thread in BAE Player. SPDX-License-Identifier: MPL-2.0
 *
 * It sends what apps play to BAE, after the effects, over ETA's IPv6 link-local UDP binding (no
 * privileges), with its own DEVICE_ID, so the receiver pairs it as a sender of its own next to the
 * Mac's ETA. The receiver's "newest music wins" switches between them. The status the sender would
 * give eta-tui comes here instead, for BAE Player's window. */
#include "sender.h"
#include "status.h"
#include <SystemConfiguration/SystemConfiguration.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int eta_send_main(int argc, char **argv);
void eta_send_stop(void);

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static char status_json[4096], iface[64], idfile[1024];
static pthread_t thread;
static _Atomic int running, stopping, unpair_asked;
static _Atomic uint32_t rx_buffer_asked;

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
    (void)peers; (void)interfaces;
    pthread_mutex_lock(&mu);
    snprintf(status_json, sizeof status_json, "%s", status);
    pthread_mutex_unlock(&mu);
}
bool status_take_unpair(void) { return atomic_exchange(&unpair_asked, 0); }
uint32_t status_take_cycle(void) { return 0; }
uint32_t status_take_rx_buffer(void) { return atomic_exchange(&rx_buffer_asked, 0); }

/* ---- the thread: run eta-send; if it returns (the interface went, a fault), start again ---- */
static void *run(void *arg)
{
    (void)arg;
    pthread_setname_np("BAE sender");
    while (!atomic_load(&stopping)) {
        char a0[] = "eta-send", a1[] = "--iface", a3[] = "--udp", a4[] = "--driver", a5[] = "--device-id-file";
        char *argv[] = { a0, a1, iface, a3, a4, a5, idfile, NULL };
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
    status_json[0] = 0;
    pthread_mutex_unlock(&mu);
}

size_t bae_sender_status(char *out, size_t cap)
{
    pthread_mutex_lock(&mu);
    size_t n = (size_t)snprintf(out, cap, "%s", status_json);
    pthread_mutex_unlock(&mu);
    return n;
}

void bae_sender_unpair(void) { atomic_store(&unpair_asked, 1); }
void bae_sender_set_rx_buffer(uint32_t ms) { atomic_store(&rx_buffer_asked, ms); }
