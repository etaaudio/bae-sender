/* baed's saved state (daemon/baed.c load): a file from before B-Mode's notch (settings 260 bytes)
 * carries every setting over, the notch at its defaults; this version's file reads back as written.
 * SPDX-License-Identifier: MPL-2.0 */
#define STATE_DIR "/tmp/bae-test-state"
#define main baed_main
#include "../daemon/baed.c"
#undef main
#include "status.h"
#include <assert.h>
#include <sys/stat.h>

/* One "ir" message through on_app, as BAE Player sends it, over a connection of this test's own. The answer's error, or "". */
static const char *send_ir(xpc_connection_t c, const uint8_t *wav, size_t n)
{
    static char err[200];
    xpc_object_t m = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(m, "type", "ir");
    if (n) { xpc_dictionary_set_string(m, "name", "Room.wav"); xpc_dictionary_set_data(m, "wav", wav, n); }
    xpc_object_t r = xpc_connection_send_message_with_reply_sync(c, m);
    assert(xpc_get_type(r) == XPC_TYPE_DICTIONARY);
    const char *e = xpc_dictionary_get_string(r, "error");
    snprintf(err, sizeof err, "%s", e ? e : "");
    xpc_release(r); xpc_release(m);
    return err;
}

int main(void)
{
    /* the sender's commands from BAE Player (rx_output, group, rx_pair): what goes through */
    assert(clean_list("hw:CARD=Max,DEV=0", ' ', 1, 4) && clean_list("a b c d", ' ', 1, 4) && !clean_list("a b c d e", ' ', 1, 4));
    assert(!clean_list("", ' ', 1, 4) && !clean_list("a  b", ' ', 1, 4) && !clean_list("a\"b", ' ', 1, 4) && !clean_list("a\x01", ' ', 1, 4));
    assert(clean_list("", ',', 0, 8) && clean_list("Living room,0123456789abcdef0123456789ABCDEF", ',', 0, 8));
    assert(clean_list("BAE on Tommy\xe2\x80\x99s", ',', 0, 8) && !clean_list("a\tb", ',', 0, 8));
    assert(!clean_list("a,", ',', 0, 8) && !clean_list(",a", ',', 0, 8) && !clean_list("a,b,c,d,e,f,g,h,i", ',', 0, 8));
    char big[80]; memset(big, 'x', 65); big[65] = 0;
    assert(!clean_list(big, ',', 0, 8) && clean_list(big + 1, ',', 0, 8));
    assert(is_hex32("0123456789abcdef0123456789ABCDEF") && !is_hex32("0123456789abcdef0123456789ABCDE") && !is_hex32("0123456789abcdef0123456789ABCDEg") && !is_hex32(NULL));
    /* the settings ETA Player's panel sends: only what ETA takes reaches the sender, once each */
    assert(sender_setting("cycle", "100") && sender_setting("cycle", "") && sender_setting("cycle", "-250") && sender_setting("cycle", "250x") && sender_setting("cycle", "4294967546"));
    assert(sender_setting("rx_buffer", "0.1") && sender_setting("rx_buffer", "501") && sender_setting("rx_buffer", "10.5") && sender_setting("rx_buffer", "x") && sender_setting("dsd", "dsd"));
    assert(status_take_cycle() == 0 && status_take_rx_buffer() == 0 && status_take_dsd() == -1);
    assert(!sender_setting("cycle", "125") && status_take_cycle() == 125 && status_take_cycle() == 0);
    assert(!sender_setting("rx_buffer", "0.35") && status_take_rx_buffer() == 350);
    assert(!sender_setting("rx_buffer", "50") && status_take_rx_buffer() == 50000);
    assert(sender_setting("rx_usb", "3") && sender_setting("rx_usb", "") && status_take_rx_block() == -1);
    assert(!sender_setting("rx_usb", "0.5") && status_take_rx_block() == 500 && status_take_rx_block() == -1);
    assert(!sender_setting("rx_usb", "auto") && status_take_rx_block() == 0);
    assert(!sender_setting("dsd", "dop") && status_take_dsd() == 2 && status_take_dsd() == -1);
    assert(!sender_setting("dsd", "pcm") && status_take_dsd() == 3);
    assert(sender_setting("autoswitch", "maybe") && sender_setting("autoswitch", "") && status_take_autoswitch() == -1);
    assert(!sender_setting("autoswitch", "off") && status_take_autoswitch() == 0 && !sender_setting("autoswitch", "on") && status_take_autoswitch() == 1 && status_take_autoswitch() == -1);
    assert(!sender_setting("dsd", "auto") && status_take_dsd() == 0);
    mkdir(STATE_DIR, 0700);
    /* an older file, with values set by hand */
    state_v1 o;
    memset(&o, 0, sizeof o);
    bae_settings old;
    bae_settings_default(&old);
    old.os = 0;   /* 1x, chosen by hand: Auto from 0.5.0, in every version's file */
    old.gain_db = -4; old.bmode = 1; old.bmode_hz = 32; old.bmode_db = 9; old.feed = 4;
    bae_settings_set_name(&old, "Mine");
    memcpy(o.s, &old, 260);
    o.s[259] = 0;   /* padding then: the shelf now */
    o.tone = 1; snprintf(o.iface, sizeof o.iface, "en3"); o.out_hz = 256; o.filter = 4; o.modulator = 1; o.proc = 0;
    FILE *f = fopen(STATE_FILE, "wb"); fwrite(&o, sizeof o, 1, f); fclose(f);
    load();
    char name[64];
    bae_settings_get_name(&st.s, name, sizeof name);
    assert(st.s.gain_db == -4 && st.s.bmode == 1 && st.s.bmode_hz == 32 && st.s.bmode_db == 9 && st.s.feed == 4);
    assert(!strcmp(name, "Mine") && st.s.os == BAE_OS_AUTO);
    assert(st.s.bell == 0 && st.s.bell_hz == 1000 && st.s.bell_db == -6 && st.s.bell_q == 2);   /* the notch's defaults */
    assert(st.tone == 1 && !strcmp(st.iface, "en3") && st.out_hz == 256 && st.filter == 4 && st.modulator == 1);
    /* 0.3.5's file with a saturator past +12 dB: into the Saturator, the rest as it was, the file kept */
    state_v2 o2;
    remove(OLD_FILE);
    old.harm_kind = 3; old.old_sat = 2; old.drive_db = 24; old.mix = 0.5f; old.old_hp_hz = 200; old.bell = 1; old.bell_q = 4;
    memcpy(o2.s, &old, 272);
    memcpy(o2.rest, &st.tone, sizeof o2.rest);
    f = fopen(STATE_FILE, "wb"); fwrite(&o2, sizeof o2, 1, f); fclose(f);
    memset(&st, 0, sizeof st);
    load();
    assert(st.s.os == BAE_OS_AUTO && st.s.harm_kind == 0 && st.s.sat_on == 1 && st.s.band_shape[0] == 0 && st.s.band_shape[1] == 3 && st.s.band_drive[2] == 12 && st.s.band_mix[1] == 0.5f);
    assert(st.s.xo[0] == 200 && st.s.xo[1] == 2500 && st.s.order[6] == 6 && st.s.gain_db == -4 && st.s.bell == 1 && st.s.bell_q == 4);
    assert(st.tone == 1 && !strcmp(st.iface, "en3") && st.out_hz == 256 && st.filter == 4 && st.modulator == 1 && bae_dsp_new(48000, &st.s));
    struct stat kept;
    assert(!stat(OLD_FILE, &kept) && kept.st_size == sizeof o2);
    remove(OLD_FILE);
    /* this version's file: written, read back */
    st.s.bell = 1; st.s.bell_hz = 3150; st.s.bell_q = 4.2f; st.proc = 8; st.s.os = 4;
    save();
    memset(&st, 0, sizeof st);
    load();
    assert(st.s.os == BAE_OS_AUTO && st.s.bell == 1 && st.s.bell_hz == 3150 && st.s.bell_q == 4.2f && st.proc == 8 && !strcmp(st.iface, "en3"));
    /* 0.4.0's file: everything carried over, Convolution at its defaults */
    state_v3 o3;
    st.s.os = 0;
    memcpy(o3.s, &st.s, 316);
    st.s.os = BAE_OS_AUTO;
    memcpy(o3.rest, &st.tone, sizeof o3.rest);
    f = fopen(STATE_FILE, "wb"); fwrite(&o3, sizeof o3, 1, f); fclose(f);
    state had = st;
    memset(&st, 0, sizeof st);
    load();
    assert(!memcmp(&had, &st, sizeof st) && st.s.conv_on == 0 && st.s.conv_norm == 1 && st.s.conv_mix == 1 && st.s.conv_length == 1);
    save();
    /* Convolution's response: kept over a restart, name and all; a broken file changes nothing; none again */
    uint8_t wav[244] = "RIFF....WAVEfmt \x10\0\0\0\x01\0\x01\0\x80\xbb\0\0\0\0\0\0\x02\0\x10\0data\xc8\0\0\0";
    for (int i = 44; i < 244; i++) wav[i] = (uint8_t)(i * 7);
    char why[200] = "";
    assert(take_ir("My \"room\"\n.wav", wav, sizeof wav, why, sizeof why));
    save_ir(wav, sizeof wav);
    assert(!strcmp(ir_name, "My _room__.wav") && !strcmp(ir_info, "mono \xc2\xb7 48 kHz \xc2\xb7 100 samples (0.00 s)"));
    const bae_ir *was = ir;
    assert(!take_ir("bad.wav", wav, 40, why, sizeof why) && strstr(why, "broken") && ir == was && !strcmp(ir_name, "My _room__.wav"));
    bae_ir_free(ir); ir = NULL; ir_name[0] = 0;
    load_ir();
    assert(ir && !strcmp(ir_name, "My _room__.wav"));
    char longname[400]; for (int i = 0; i < 133; i++) memcpy(longname + 3 * i, "\xe2\x82\xac", 4);   /* cut between characters */
    set_ir_name(longname); assert(strlen(ir_name) == 255);
    set_ir_name("x\xff"); assert(!strcmp(ir_name, "response.wav"));
    set_ir_name(NULL); assert(!strcmp(ir_name, "response.wav"));
    f = fopen(IR_FILE, "wb"); fwrite(wav, 200, 1, f); fclose(f);   /* a damaged file: started without */
    bae_ir_free(ir); ir = NULL;
    load_ir();
    assert(!ir);
    assert(take_ir(NULL, NULL, 0, why, sizeof why) && !ir && !ir_name[0]);
    save_ir(NULL, 0);
    assert(access(IR_FILE, F_OK));
    xpc_connection_t l = xpc_connection_create(NULL, NULL);
    xpc_connection_set_event_handler(l, ^(xpc_object_t p) {
        if (xpc_get_type(p) != XPC_TYPE_CONNECTION) return;
        xpc_connection_set_event_handler(p, ^(xpc_object_t m) { if (xpc_get_type(m) == XPC_TYPE_DICTIONARY) on_app(p, m); });
        xpc_connection_resume(p);
    });
    xpc_connection_resume(l);
    xpc_endpoint_t e = xpc_endpoint_create(l);
    xpc_connection_t c = xpc_connection_create_from_endpoint(e);
    xpc_connection_set_event_handler(c, ^(xpc_object_t m) { (void)m; });
    xpc_connection_resume(c);
    assert(!*send_ir(c, wav, sizeof wav) && ir && !strcmp(ir_name, "Room.wav") && !access(IR_FILE, F_OK));
    assert(strstr(send_ir(c, wav, 40), "broken") && ir && !access(IR_FILE, F_OK));
    size_t most = BAE_IR_MAX_BYTES;   /* the largest there is goes through; one byte more is refused, and the one in use stays */
    uint8_t *large = calloc(1, most + 1);
    uint32_t rate = 768000, bytes = (uint32_t)most - 44;
    memcpy(large, wav, 44); memcpy(large + 24, &rate, 4); memcpy(large + 40, &bytes, 4); large[1045] = 9;
    assert(strstr(send_ir(c, large, most + 1), "16 MB") && !strcmp(ir_info, "mono \xc2\xb7 48 kHz \xc2\xb7 100 samples (0.00 s)"));
    large[22] = 2; assert(!*send_ir(c, large, most) && strstr(ir_info, "768 kHz"));
    free(large);
    assert(!*send_ir(c, NULL, 0) && !ir && access(IR_FILE, F_OK));
    /* a BAE Player from before sends its choice: Auto all the same */
    io = bae_io_create(512);
    bae_settings sent = st.s;
    sent.os = 0; sent.gain_db = -3; sent.conv_on = 1;   /* on: the timer would build, not the message */
    xpc_object_t set = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(set, "type", "settings");
    xpc_dictionary_set_data(set, "settings", &sent, sizeof sent);
    xpc_release(xpc_connection_send_message_with_reply_sync(c, set));
    assert(st.s.gain_db == -3 && st.s.os == BAE_OS_AUTO);
    xpc_release(set);
    /* refused, and no answer asked for (a BAE Player of another version sends its settings so): baed goes on */
    static const char *const refused[] = { "settings", "iface", "ir", "sender_mode", "rx_pair", "rx_output", "group", "cycle", "autoswitch", "status", "nonsense", "" };
    for (size_t i = 0; i < sizeof refused / sizeof *refused; i++) {
        xpc_object_t m = xpc_dictionary_create(NULL, NULL, 0);
        if (refused[i][0]) xpc_dictionary_set_string(m, "type", refused[i]);
        xpc_dictionary_set_string(m, "value", "a,,b");
        xpc_dictionary_set_data(m, "settings", "short", 5);
        xpc_dictionary_set_data(m, "wav", "not a WAV", 9);
        xpc_connection_send_message(c, m);
        xpc_release(m);
        assert(*send_ir(c, (const uint8_t *)"not a WAV", 9));   /* still there, and still says why when asked */
    }
    assert(st.s.gain_db == -3);
    bae_io_destroy(io); io = NULL;
    xpc_connection_cancel(c); xpc_connection_cancel(l);
    /* the driver's door: only Core Audio (or root) gets the sound's memory, not this test's user */
    shm_size = 16384;
    shm = mmap(NULL, shm_size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
    l = xpc_connection_create(NULL, NULL);
    xpc_connection_set_event_handler(l, ^(xpc_object_t p) {
        if (xpc_get_type(p) != XPC_TYPE_CONNECTION) return;
        xpc_connection_set_event_handler((xpc_connection_t)p, ^(xpc_object_t m) { if (xpc_get_type(m) == XPC_TYPE_DICTIONARY) on_driver((xpc_connection_t)p, m); });
        xpc_connection_resume((xpc_connection_t)p);
    });
    xpc_connection_resume(l);
    c = xpc_connection_create_from_endpoint(xpc_endpoint_create(l));
    xpc_connection_set_event_handler(c, ^(xpc_object_t m) { (void)m; });
    xpc_connection_resume(c);
    xpc_object_t at = xpc_dictionary_create(NULL, NULL, 0);
    xpc_dictionary_set_string(at, "type", "attach");
    xpc_object_t ans = xpc_connection_send_message_with_reply_sync(c, at);
    assert(xpc_get_type(ans) == XPC_TYPE_DICTIONARY && !xpc_dictionary_get_value(ans, "shmem") && xpc_dictionary_get_string(ans, "error") && !attaches);
    assert(is_coreaudio(0) && is_coreaudio(202) && !is_coreaudio(501) && !is_coreaudio((uid_t)-2));
    xpc_connection_cancel(c); xpc_connection_cancel(l);
    /* a file from a newer version (longer): not read at the wrong places, defaults instead */
    f = fopen(STATE_FILE, "ab"); fwrite("12345678", 8, 1, f); fclose(f);
    memset(&st, 0, sizeof st);
    load();
    assert(st.s.bell == 0 && st.s.bmode_hz == 20 && st.iface[0] == 0 && st.tone == 1);   /* defaults */
    remove(STATE_FILE);
    puts("test_state: ok");
    return 0;
}
