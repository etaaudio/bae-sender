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
    assert(sender_setting("rx_buffer", "0.1") && sender_setting("rx_buffer", "501") && sender_setting("rx_buffer", "10.5") && sender_setting("rx_buffer", "x") && sender_setting("dsd", "pcm"));
    assert(status_take_cycle() == 0 && status_take_rx_buffer() == 0 && status_take_dsd() == -1);
    assert(!sender_setting("cycle", "125") && status_take_cycle() == 125 && status_take_cycle() == 0);
    assert(!sender_setting("rx_buffer", "0.35") && status_take_rx_buffer() == 350);
    assert(!sender_setting("rx_buffer", "50") && status_take_rx_buffer() == 50000);
    assert(!sender_setting("dsd", "dop") && status_take_dsd() == 2 && status_take_dsd() == -1);
    assert(!sender_setting("dsd", "auto") && status_take_dsd() == 0);
    mkdir(STATE_DIR, 0700);
    /* an older file, with values set by hand */
    state_v1 o;
    memset(&o, 0, sizeof o);
    bae_settings old;
    bae_settings_default(&old);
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
    assert(!strcmp(name, "Mine"));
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
    assert(st.s.harm_kind == 0 && st.s.sat_on == 1 && st.s.band_shape[0] == 0 && st.s.band_shape[1] == 3 && st.s.band_drive[2] == 12 && st.s.band_mix[1] == 0.5f);
    assert(st.s.xo[0] == 200 && st.s.xo[1] == 2500 && st.s.order[6] == 6 && st.s.gain_db == -4 && st.s.bell == 1 && st.s.bell_q == 4);
    assert(st.tone == 1 && !strcmp(st.iface, "en3") && st.out_hz == 256 && st.filter == 4 && st.modulator == 1 && bae_dsp_new(48000, &st.s));
    struct stat kept;
    assert(!stat(OLD_FILE, &kept) && kept.st_size == sizeof o2);
    remove(OLD_FILE);
    /* this version's file: written, read back */
    st.s.bell = 1; st.s.bell_hz = 3150; st.s.bell_q = 4.2f; st.proc = 8;
    save();
    memset(&st, 0, sizeof st);
    load();
    assert(st.s.bell == 1 && st.s.bell_hz == 3150 && st.s.bell_q == 4.2f && st.proc == 8 && !strcmp(st.iface, "en3"));
    /* a file from a newer version (longer): not read at the wrong places, defaults instead */
    f = fopen(STATE_FILE, "ab"); fwrite("12345678", 8, 1, f); fclose(f);
    memset(&st, 0, sizeof st);
    load();
    assert(st.s.bell == 0 && st.s.bmode_hz == 20 && st.iface[0] == 0 && st.tone == 1);   /* defaults */
    remove(STATE_FILE);
    puts("test_state: ok");
    return 0;
}
