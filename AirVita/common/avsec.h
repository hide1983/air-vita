/*
 * AirVita - pairing and controller-packet security, shared by every part:
 * AirVita (Vita), the Moonlight remote-pad plugin, the ESP32-S3 adapter,
 * airvita-agent and airvita-vpad (Mac). Self-contained (no libc, no OpenSSL):
 * SHA-256 and HMAC-SHA256 written out here.
 *
 * The secret of a Vita is its 16-byte key: agent_token=<32 hex> in its
 * config.txt, kept by the Mac in tokens.txt and by the adapter in its NVS.
 * It goes over the network only once, while pairing (shown code checked by
 * the user on both screens). Afterwards:
 *   - the agent asks a random challenge, the Vita answers with an HMAC (HELLO 2)
 *   - every controller packet (AVP2) carries the Vita id and an HMAC
 *
 *   id     = SHA-256("AirVita-id" | key)[0..8]
 *   code   = SHA-256("AirVita-code" | key)[0..4] (big endian) mod 1000000
 *   auth   = HMAC-SHA256(key, "AirVita-auth" | nonce[16])[0..16]
 *   packet = HMAC-SHA256(key, packet[0..32])[0..8]
 *
 * Copyright (c) 2026 AirVita contributors. GPL-3.0-or-later.
 */
#ifndef AIRVITA_AVSEC_H
#define AIRVITA_AVSEC_H

#include <stddef.h>
#include <stdint.h>

#define AVSEC_KEY_LEN   16
#define AVSEC_ID_LEN    8
#define AVSEC_NONCE_LEN 16
#define AVSEC_AUTH_LEN  16
#define AVSEC_MAC_LEN   8

typedef struct {
    uint32_t h[8];
    uint64_t len;
    uint8_t buf[64];
    uint32_t used;
} avsec_sha256_t;

void avsec_sha256_init(avsec_sha256_t *c);
void avsec_sha256_update(avsec_sha256_t *c, const void *data, size_t n);
void avsec_sha256_final(avsec_sha256_t *c, uint8_t out[32]);

/* HMAC-SHA256 over the concatenation of two parts (b may be NULL) */
void avsec_hmac2(const uint8_t *key, size_t key_len, const void *a, size_t an, const void *b, size_t bn,
                 uint8_t out[32]);

void avsec_id(const uint8_t key[AVSEC_KEY_LEN], uint8_t id[AVSEC_ID_LEN]);
uint32_t avsec_code(const uint8_t key[AVSEC_KEY_LEN]);
void avsec_auth(const uint8_t key[AVSEC_KEY_LEN], const uint8_t nonce[AVSEC_NONCE_LEN],
                uint8_t out[AVSEC_AUTH_LEN]);

/*
 * Controller protocol, version 2 (Vita -> AirVita Pad adapter or the Mac):
 *   discovery  Vita -> broadcast:47821  "AVPAD? 2\n"
 *              pad  -> Vita             "AVPAD! 2 <data port> <paired 0|1> <name>\n"
 *   pairing    Vita -> pad:<data port>  "AVKEY 2 <key, 32 hex>\n"  (only to an adapter that
 *              says paired=0, only on the local network: the adapter keeps the first key)
 *   input      Vita -> pad:<data port>  avsec_pad_packet_t, ~100 per second
 *   status     pad  -> Vita (1 per s)   "AVPAD+ 2 usb=<0|1> paired=<0|1>\n"
 *              or                       "AVPAD- 2 other-vita\n"
 * Receivers keep the session (random per Vita launch) and the last sequence:
 * a packet is taken if it has a newer sequence in the current session, or a
 * session not seen recently (the Vita started again); replays are dropped.
 */
#define AVSEC_PACKET_LEN 40
typedef struct __attribute__((packed)) {
    char magic[4];        /* "AVP2" */
    uint32_t seq;
    uint8_t id[AVSEC_ID_LEN];
    uint32_t session;
    uint32_t buttons;     /* SceCtrl */
    uint8_t lx, ly, rx, ry;
    uint8_t touch;        /* rear pad zones, HOME/CAPTURE, swap options */
    uint8_t flags;        /* bit 0: the Vita sends its buttons (AirVita / Moonlight in front) */
    uint16_t reserved;
    uint8_t mac[AVSEC_MAC_LEN];
} avsec_pad_packet_t;
_Static_assert(sizeof(avsec_pad_packet_t) == AVSEC_PACKET_LEN, "AVP2 packet layout");

/* replay filter kept by a receiver */
typedef struct {
    int have;
    uint32_t session, seq;
    uint32_t recent[8];
    uint32_t recent_next;
} avsec_replay_t;
/* 1 if the packet is new (and records it) */
int avsec_replay_accept(avsec_replay_t *r, uint32_t session, uint32_t seq);

/* sign / check an AVP2 packet (40 bytes: 32 signed bytes, then the 8-byte HMAC) */
void avsec_packet_sign(const uint8_t key[AVSEC_KEY_LEN], uint8_t packet[AVSEC_PACKET_LEN]);
int avsec_packet_check(const uint8_t key[AVSEC_KEY_LEN], const uint8_t packet[AVSEC_PACKET_LEN]);

/* constant time: 1 if equal */
int avsec_equal(const uint8_t *a, const uint8_t *b, size_t n);

/* hex helpers (lowercase out); avsec_unhex: 0 on success */
void avsec_hex(const uint8_t *in, size_t n, char *out /* 2n + 1 */);
int avsec_unhex(const char *in, uint8_t *out, size_t n);

#endif
