/* Framing: COBS + CRC-16/CCITT-FALSE. Portable C, no platform dependencies. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kbd/proto.h"

#ifdef __cplusplus
extern "C" {
#endif

uint16_t kbd_crc16_update(uint16_t crc, const uint8_t *data, size_t len);
static inline uint16_t kbd_crc16(const uint8_t *data, size_t len)
{
    return kbd_crc16_update(0xFFFF, data, len);
}

/* Max COBS-encoded size of n input bytes (without the 0x00 delimiter). */
#define KBD_COBS_MAX(n) ((n) + (n) / 254 + 1)

/* Encodes len bytes; out must hold KBD_COBS_MAX(len). Returns encoded length. */
size_t kbd_cobs_encode(const uint8_t *in, size_t len, uint8_t *out);
/* Decodes; returns decoded length, or -1 on malformed input / overflow. */
int kbd_cobs_decode(const uint8_t *in, size_t len, uint8_t *out, size_t out_cap);

/* Builds a full wire frame incl. trailing 0x00 into out (>= KBD_MAX_WIRE bytes).
 * Returns wire length, or 0 if payload is too long. */
size_t kbd_frame_encode(uint8_t type, uint8_t seq, const uint8_t *payload, size_t len,
                        uint8_t *out);

typedef void (*kbd_frame_cb)(void *ctx, uint8_t type, uint8_t seq, const uint8_t *payload,
                             size_t len);

typedef struct {
    uint8_t buf[KBD_MAX_WIRE];
    size_t len;
    bool overflow;      /* discarding until next delimiter */
    uint32_t frames;    /* good frames delivered */
    uint32_t errors;    /* dropped: overflow, COBS, short, CRC */
} kbd_deframer_t;

void kbd_deframer_init(kbd_deframer_t *d);
/* Feeds raw stream bytes; calls cb for every valid frame. */
void kbd_deframer_feed(kbd_deframer_t *d, const uint8_t *data, size_t n, kbd_frame_cb cb,
                       void *ctx);

#ifdef __cplusplus
}
#endif
