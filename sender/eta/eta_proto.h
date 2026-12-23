/* ETA wire format, version 1. Normative source: docs/SPEC.md.
 * SPDX-License-Identifier: MIT
 *
 * Encodes and checks packets. Nothing here allocates, blocks or keeps state,
 * so every function is safe on a real-time thread. */
#ifndef ETA_PROTO_H
#define ETA_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define ETA_ETHERTYPE    0x88B5
#define ETA_MAGIC0       0x57          /* 'W' */
#define ETA_MAGIC1       0x46          /* 'F' */
#define ETA_VERSION      1
#define ETA_AUDIO_HDR    24
#define ETA_CTRL_HDR     8
#define ETA_MAX_PACKET   8960
#define ETA_MIN_PACKET   1232   /* IPv6's smallest link (1,280) less 48: a smaller MAX_PACKET is a broken peer */
#define ETA_CTRL_MAX     1500          /* SPEC 2.4; PROBE is the exception */
#define ETA_CYCLE_US     500           /* default cycle; revision 1.6: 250..4000 in steps of 250; revision 1.12: 125 too */
#define ETA_CYCLE_MIN_US 125
#define ETA_CYCLE_MAX_US 4000
#define ETA_CYCLE_STEP_US 250
static inline int eta_cycle_ok(unsigned us) { return us == ETA_CYCLE_MIN_US || (us && us <= ETA_CYCLE_MAX_US && us % ETA_CYCLE_STEP_US == 0); }

/* Message types (SPEC 7.1). */
enum {
    ETA_T_AUDIO    = 0x01,
    ETA_T_HELLO    = 0x10,
    ETA_T_CAPS     = 0x11,
    ETA_T_OPEN     = 0x12,
    ETA_T_OPEN_OK  = 0x13,
    ETA_T_CLOSE    = 0x14,
    ETA_T_PROBE    = 0x15,
    ETA_T_PROBE_OK = 0x16,
    ETA_T_SET      = 0x17,         /* revision 1.5: a paired sender changes the receiver's settings (SPEC 7.4) */
    ETA_T_SYNC     = 0x18,         /* revision 1.9: sender -> group follower, the leader's lag (SPEC 10.3) */
    ETA_T_STATUS   = 0x20,
    ETA_T_NACK     = 0x21,         /* reserved: never sent in v1 */
    ETA_T_ERROR    = 0x7F,
};

/* Audio flags (SPEC 4.1). */
#define ETA_F_CYCLE_START 0x1u

/* TLV tags (SPEC 6.3). */
enum {
    ETA_TAG_VERSIONS          = 0x01,
    ETA_TAG_NAME              = 0x02,
    ETA_TAG_DAC_NAME          = 0x03,
    ETA_TAG_FORMATS           = 0x04,
    ETA_TAG_MAX_PACKET        = 0x05,
    ETA_TAG_STATE             = 0x06,
    ETA_TAG_GENERATION        = 0x07,
    ETA_TAG_FORMAT            = 0x08,
    ETA_TAG_RATE              = 0x09,
    ETA_TAG_PACKETS_PER_CYCLE = 0x0A,
    ETA_TAG_CYCLE_US          = 0x0B,
    ETA_TAG_ALSA_BUFFER       = 0x0C,
    ETA_TAG_ALSA_PERIOD       = 0x0D,
    ETA_TAG_PLAYED_POS        = 0x10,
    ETA_TAG_OUTPUT_DELAY      = 0x11,
    ETA_TAG_RING_LEVEL        = 0x12,
    ETA_TAG_COUNTERS          = 0x13,
    ETA_TAG_ARRIVAL_SUMMARY   = 0x14,
    ETA_TAG_WRITE_SUMMARY     = 0x15,
    ETA_TAG_OUTPUT_RUNNING    = 0x16,
    ETA_TAG_PROBE_SIZE        = 0x17,
    ETA_TAG_PAD               = 0x18,
    ETA_TAG_DEVICE_ID         = 0x19,   /* revision 1.3: permanent device identifier (SPEC 11.1) */
    ETA_TAG_BUFFER_MS         = 0x1A,   /* revision 1.4: the receiver's buffer level, ms (SPEC 8.1, 10.2) */
    ETA_TAG_OUTPUTS           = 0x1B,   /* revision 1.5: the receiver's playback devices (list) */
    ETA_TAG_OUTPUT_ID         = 0x1C,   /* revision 1.5: a device id, in SET */
    ETA_TAG_TAKEOVER          = 0x1D,   /* revision 1.7: empty; this OPEN may end another sender's stream (SPEC 11) */
    ETA_TAG_HOST_ID           = 0x1E,   /* revision 1.8: 16 bytes, the same for every sender on one computer (SPEC 11.3) */
    ETA_TAG_PAIR_ID           = 0x1F,   /* revision 1.8: in SET, the DEVICE_ID of a waiting sender to pair */
    ETA_TAG_ERROR_CODE        = 0x20,
    ETA_TAG_ERROR_TEXT        = 0x21,
    ETA_TAG_WAITING           = 0x22,   /* revision 1.8: in CAPS, a sender waiting to pair: DEVICE_ID (16), name length (1), name */
    ETA_TAG_SYNC_LAG          = 0x23,   /* revision 1.9: in STATUS, lag ns (signed 4) then slips (4) (SPEC 10.3) */
    ETA_TAG_BUFFER_US         = 0x25,   /* revision 1.12: the buffer level, us (4); in CAPS then the smallest it can do (4) */
    ETA_TAG_TARGET_LAG        = 0x24,   /* revision 1.9: in SYNC, the lag to hold, ns (signed 4) */
};

/* Receiver states carried in STATE (SPEC 6.3). */
enum { ETA_ST_UNPAIRED = 0, ETA_ST_IDLE = 1, ETA_ST_STREAMING = 2, ETA_ST_NO_DAC = 3 };

/* Format codes (SPEC 5.1). */
typedef enum {
    ETA_FMT_S16_LE     = 0x01,
    ETA_FMT_S24_3LE    = 0x02,
    ETA_FMT_S24_LE     = 0x03,
    ETA_FMT_S32_LE     = 0x04,
    ETA_FMT_DSD_U32_BE = 0x10,
    ETA_FMT_DSD_U32_LE = 0x11,
} eta_format;

/* Error codes carried on the wire in ERROR_CODE (SPEC 9.1). */
enum {
    ETA_ERR_UNSUPPORTED_VERSION = 0x0001,
    ETA_ERR_UNSUPPORTED_FORMAT  = 0x0002,
    ETA_ERR_NOT_PAIRED          = 0x0003,
    ETA_ERR_NO_DAC              = 0x0004,
    ETA_ERR_BAD_PACKET_SIZE     = 0x0005,
    ETA_ERR_INTERNAL            = 0x0006,
    ETA_ERR_BUSY                = 0x0007,   /* another paired sender is streaming: retry later (SPEC 9.1) */
    ETA_ERR_BAD_SETTING         = 0x0008,   /* SET out of range or an unknown device (SPEC 7.4) */
    ETA_ERR_TAKEN_OVER          = 0x0009,   /* revision 1.7: another sender's OPEN with TAKEOVER ended our stream */
};

/* Local return codes. Functions return 0 (or a length) on success, or one of
 * these negated. They are never sent on the wire. */
enum {
    ETA_EMAGIC = 1,   /* not a ETA packet: drop silently */
    ETA_EVERSION,     /* version other than ETA_VERSION: caller applies SPEC 3 */
    ETA_ETYPE,        /* unknown or reserved type: drop and count */
    ETA_ESHORT,       /* header claims more bytes than arrived: drop and count */
    ETA_ETLV,         /* a TLV runs past the payload: drop and count */
    ETA_ESPACE,       /* caller's buffer too small (encoding side) */
    ETA_EFORMAT,      /* unknown format code */
};

typedef struct {
    uint16_t generation;
    uint16_t frames;
    uint32_t seq;
    uint32_t flags;
    uint64_t pos;
} eta_audio_hdr;

typedef struct {
    uint8_t  version;
    uint8_t  type;
    uint16_t epoch;
    uint16_t length;   /* payload bytes after the 8-byte header */
} eta_ctrl_hdr;

/* Little-endian field access (SPEC 1.4). */
static inline void eta_put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static inline void eta_put32(uint8_t *p, uint32_t v) { eta_put16(p, (uint16_t)v); eta_put16(p + 2, (uint16_t)(v >> 16)); }
static inline void eta_put64(uint8_t *p, uint64_t v) { eta_put32(p, (uint32_t)v); eta_put32(p + 4, (uint32_t)(v >> 32)); }
static inline uint16_t eta_get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t eta_get32(const uint8_t *p) { return eta_get16(p) | ((uint32_t)eta_get16(p + 2) << 16); }

/* The length of the valid UTF-8 character at s (1 to 4 bytes), or 0 if there isn't one there: a stray
 * or truncated sequence, an overlong form, a surrogate or past U+10FFFF. Names that arrive over the
 * network (NAME, DAC_NAME) are UTF-8 (SPEC 5): status JSON keeps the valid characters, so "Tommy’s"
 * or "Café" read as written, and replaces only the rest. s must be NUL-terminated. */
static inline int eta_utf8_len(const unsigned char *s)
{
    unsigned char c = s[0];
    if (c < 0x80) return 1;
    int n = c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
    if (!n) return 0;
    unsigned char lo = c == 0xE0 ? 0xA0 : c == 0xF0 ? 0x90 : 0x80, hi = c == 0xED ? 0x9F : c == 0xF4 ? 0x8F : 0xBF;
    if (s[1] < lo || s[1] > hi) return 0;
    for (int i = 2; i < n; i++) if ((s[i] & 0xC0) != 0x80) return 0;
    return n;
}
static inline uint64_t eta_get64(const uint8_t *p) { return eta_get32(p) | ((uint64_t)eta_get32(p + 4) << 32); }

/* Audio header: write returns ETA_AUDIO_HDR; read checks magic, version,
 * type and that the header fits, but not the sample length (see eta_validate). */
int eta_audio_hdr_write(uint8_t *buf, const eta_audio_hdr *h);
int eta_audio_hdr_read(const uint8_t *buf, size_t len, eta_audio_hdr *h);

/* Control packets: begin, add TLVs, finish (returns the total packet length).
 * add_tlv appends at the end recorded in the header's length field. */
int eta_ctrl_begin(uint8_t *buf, size_t cap, uint8_t type, uint16_t epoch);
int eta_ctrl_add_tlv(uint8_t *buf, size_t cap, uint8_t tag, const void *val, uint8_t len);
int eta_ctrl_finish(uint8_t *buf);
int eta_ctrl_hdr_read(const uint8_t *buf, size_t len, eta_ctrl_hdr *h);

/* TLV iterator. Start with *off = ETA_CTRL_HDR. Returns 1 and fills tag/val/vlen
 * for each TLV, 0 at the end of the payload, or -ETA_ETLV if one overruns. */
int eta_ctrl_next_tlv(const uint8_t *buf, size_t len, size_t *off,
                      uint8_t *tag, const uint8_t **val, uint8_t *vlen);

/* Index of a control packet's TLVs: the last value of each tag (SPEC 6.2:
 * a repeated single-value tag takes its last value). Returns 0 or -ETA_ETLV. */
typedef struct { const uint8_t *v[256]; uint8_t n[256]; } eta_tlv_index;

/* Buffer levels in us (revision 1.12). "1.5", "20": ms as people write it, whole from 10 up as BUFFER_MS carries it;
 * 0 if it isn't one. */
uint32_t eta_buffer_parse(const char *ms);
/* The level CAPS asks for, and the smallest the receiver can do (10 ms if it doesn't say). */
uint32_t eta_buffer_caps(const uint8_t *ms, uint8_t ms_len, const uint8_t *us, uint8_t us_len, uint32_t *smallest);
/* One SET entry for a level: BUFFER_MS from 10 ms up, which every receiver with SET knows, else BUFFER_US. */
size_t eta_buffer_set(uint32_t us, uint8_t val[4], uint8_t *tag);
int eta_tlv_index_build(const uint8_t *buf, size_t len, eta_tlv_index *t);

/* A list tag (VERSIONS, FORMATS) joined across repeats into out. Returns the
 * joined length, or -ETA_ESPACE if it doesn't fit, or -ETA_ETLV. */
int eta_tlv_join(const uint8_t *buf, size_t len, uint8_t tag, uint8_t *out, size_t cap);

#define ETA_DEVID_LEN 16
/* DEVICE_ID as 32 lowercase hex digits plus NUL (the DNS-SD TXT `id`, SPEC 2.6). */
void eta_devid_hex(const uint8_t id[ETA_DEVID_LEN], char out[2 * ETA_DEVID_LEN + 1]);
/* Revision 1.8 HOST_ID: 16 bytes derived from this computer's own id (macOS hardware UUID, Linux
 * /etc/machine-id), the same for every sender on it. 0, or -1 when there is none (then send no HOST_ID). */
int  eta_host_id(uint8_t out[ETA_DEVID_LEN]);

/* Whole-packet check for the receive path. len is the bytes received, which
 * may include Ethernet padding (SPEC 2.3). bytes_per_frame is the current
 * stream's, or 0 to skip the audio sample-length check. Returns the packet's
 * real length, or a negative ETA_E* code. */
int eta_validate(const uint8_t *buf, size_t len, uint16_t bytes_per_frame);

/* Stereo bytes per frame for a format; 0 for an unknown code. */
uint16_t eta_bytes_per_frame(eta_format f);

/* Format-correct silence (SPEC 5.3): 0x00 for PCM, 0x69 for DSD. */
void eta_silence(eta_format f, uint8_t *buf, uint32_t frames);

#endif
