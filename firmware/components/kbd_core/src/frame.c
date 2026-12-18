#include "kbd/frame.h"

#include <string.h>

uint16_t kbd_crc16_update(uint16_t crc, const uint8_t *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
        }
    }
    return crc;
}

size_t kbd_cobs_encode(const uint8_t *in, size_t len, uint8_t *out)
{
    size_t o = 1, code_idx = 0;
    uint8_t code = 1;
    for (size_t i = 0; i < len; i++) {
        if (in[i] == 0) {
            out[code_idx] = code;
            code_idx = o++;
            code = 1;
        } else {
            out[o++] = in[i];
            if (++code == 0xFF) {
                out[code_idx] = code;
                code_idx = o++;
                code = 1;
            }
        }
    }
    out[code_idx] = code;
    return o;
}

int kbd_cobs_decode(const uint8_t *in, size_t len, uint8_t *out, size_t out_cap)
{
    size_t i = 0, o = 0;
    while (i < len) {
        uint8_t code = in[i++];
        if (code == 0) {
            return -1;
        }
        size_t n = (size_t)code - 1;
        if (i + n > len || o + n > out_cap) {
            return -1;
        }
        if (memchr(in + i, 0, n)) {
            return -1;
        }
        memcpy(out + o, in + i, n);
        o += n;
        i += n;
        if (code != 0xFF && i < len) {
            if (o >= out_cap) {
                return -1;
            }
            out[o++] = 0;
        }
    }
    return (int)o;
}

size_t kbd_frame_encode(uint8_t type, uint8_t seq, const uint8_t *payload, size_t len,
                        uint8_t *out)
{
    if (len > KBD_MAX_PAYLOAD) {
        return 0;
    }
    uint8_t body[KBD_MAX_BODY];
    body[0] = type;
    body[1] = seq;
    if (len) {
        memcpy(body + 2, payload, len);
    }
    uint16_t crc = kbd_crc16(body, len + 2);
    body[len + 2] = (uint8_t)(crc & 0xFF);
    body[len + 3] = (uint8_t)(crc >> 8);
    size_t n = kbd_cobs_encode(body, len + 4, out);
    out[n++] = 0;
    return n;
}

void kbd_deframer_init(kbd_deframer_t *d)
{
    memset(d, 0, sizeof(*d));
}

static void deliver(kbd_deframer_t *d, kbd_frame_cb cb, void *ctx)
{
    uint8_t body[KBD_MAX_BODY];
    int n = kbd_cobs_decode(d->buf, d->len, body, sizeof(body));
    if (n < 4) {
        d->errors++;
        return;
    }
    uint16_t want = (uint16_t)(body[n - 2] | (body[n - 1] << 8));
    if (kbd_crc16(body, (size_t)n - 2) != want) {
        d->errors++;
        return;
    }
    d->frames++;
    cb(ctx, body[0], body[1], body + 2, (size_t)n - 4);
}

void kbd_deframer_feed(kbd_deframer_t *d, const uint8_t *data, size_t n, kbd_frame_cb cb,
                       void *ctx)
{
    for (size_t i = 0; i < n; i++) {
        uint8_t b = data[i];
        if (b == 0) {
            if (d->overflow) {
                d->errors++;
            } else if (d->len > 0) {
                deliver(d, cb, ctx);
            }
            d->len = 0;
            d->overflow = false;
        } else if (!d->overflow) {
            if (d->len < sizeof(d->buf)) {
                d->buf[d->len++] = b;
            } else {
                d->overflow = true;
            }
        }
    }
}
