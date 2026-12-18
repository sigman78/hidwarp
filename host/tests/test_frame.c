/* Framing tests: CRC, COBS, vectors shared with the Python and Rust implementations,
 * deframer resync behaviour. Usage: test_frame <proto/vectors.txt> */
#include "kbd/frame.h"
#include "t.h"

static size_t unhex(const char *s, uint8_t *out, size_t cap)
{
    size_t n = 0;
    while (s[0] && s[1] && n < cap) {
        unsigned v;
        sscanf(s, "%2x", &v);
        out[n++] = (uint8_t)v;
        s += 2;
    }
    return n;
}

typedef struct {
    int count;
    uint8_t type, seq;
    uint8_t payload[KBD_MAX_PAYLOAD];
    size_t len;
} sink_t;

static void sink_cb(void *ctx, uint8_t type, uint8_t seq, const uint8_t *pl, size_t len)
{
    sink_t *s = ctx;
    s->count++;
    s->type = type;
    s->seq = seq;
    memcpy(s->payload, pl, len);
    s->len = len;
}

static void test_crc(void)
{
    CHECK_EQ(kbd_crc16((const uint8_t *)"123456789", 9), 0x29B1);
    CHECK_EQ(kbd_crc16(NULL, 0), 0xFFFF);
}

static void test_cobs_roundtrip(void)
{
    static const size_t sizes[] = {0, 1, 2, 253, 254, 255, 256, 508, 600};
    static const uint8_t fills[] = {0x00, 0x01, 0xFF};
    for (size_t si = 0; si < sizeof(sizes) / sizeof(sizes[0]); si++) {
        for (size_t fi = 0; fi < sizeof(fills); fi++) {
            uint8_t in[600], enc[KBD_COBS_MAX(600)], dec[600];
            memset(in, fills[fi], sizes[si]);
            size_t en = kbd_cobs_encode(in, sizes[si], enc);
            CHECK(en <= KBD_COBS_MAX(sizes[si]));
            CHECK(memchr(enc, 0, en) == NULL);
            int dn = kbd_cobs_decode(enc, en, dec, sizeof(dec));
            CHECK_EQ(dn, (int)sizes[si]);
            CHECK(dn < 0 || memcmp(in, dec, (size_t)dn) == 0);
        }
    }
}

static void test_cobs_malformed(void)
{
    uint8_t out[16];
    const uint8_t zero_inside[] = {0x03, 0x01, 0x00};
    CHECK_EQ(kbd_cobs_decode(zero_inside, sizeof(zero_inside), out, sizeof(out)), -1);
    const uint8_t truncated[] = {0x05, 0x01, 0x02};
    CHECK_EQ(kbd_cobs_decode(truncated, sizeof(truncated), out, sizeof(out)), -1);
    const uint8_t too_big[] = {0x05, 1, 2, 3, 4};
    CHECK_EQ(kbd_cobs_decode(too_big, sizeof(too_big), out, 2), -1);
}

static int vectors_checked;

static void test_vectors(const char *path)
{
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    if (!f) {
        return;
    }
    char line[2048];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n') {
            continue;
        }
        char name[64], bhex[1024], whex[1024];
        if (sscanf(line, "%63s %1023s %1023s", name, bhex, whex) != 3) {
            continue;
        }
        t_current = name;
        uint8_t body[KBD_MAX_BODY], want[KBD_MAX_WIRE + 8], got[KBD_MAX_WIRE];
        size_t bn = unhex(bhex, body, sizeof(body));
        size_t wn = unhex(whex, want, sizeof(want));
        size_t gn = kbd_frame_encode(body[0], body[1], body + 2, bn - 2, got);
        CHECK_EQ(gn, wn);
        CHECK(gn == wn && memcmp(got, want, wn) == 0);

        kbd_deframer_t d;
        kbd_deframer_init(&d);
        sink_t s = {0};
        kbd_deframer_feed(&d, want, wn, sink_cb, &s);
        CHECK_EQ(s.count, 1);
        CHECK_EQ(s.type, body[0]);
        CHECK_EQ(s.seq, body[1]);
        CHECK_EQ(s.len, bn - 2);
        CHECK(memcmp(s.payload, body + 2, bn - 2) == 0);
        vectors_checked++;
    }
    fclose(f);
    t_current = "vectors";
    CHECK(vectors_checked >= 10);
}

static void test_deframer_resync(void)
{
    uint8_t w1[KBD_MAX_WIRE], w2[KBD_MAX_WIRE];
    const uint8_t pl[] = {1, 2, 0, 3};
    size_t n1 = kbd_frame_encode(0x02, 7, pl, sizeof(pl), w1);
    size_t n2 = kbd_frame_encode(0x03, 8, NULL, 0, w2);

    kbd_deframer_t d;
    kbd_deframer_init(&d);
    sink_t s = {0};
    /* boot garbage without delimiter, then a frame: garbage + frame fail CRC together */
    const char *garbage = "ESP-ROM:esp32c6-20220919\r\nBuild:Sep 19 2022\r\n";
    kbd_deframer_feed(&d, (const uint8_t *)garbage, strlen(garbage), sink_cb, &s);
    kbd_deframer_feed(&d, w1, n1, sink_cb, &s);
    CHECK_EQ(s.count, 0);
    CHECK_EQ(d.errors, 1);
    /* next frame is fine */
    kbd_deframer_feed(&d, w2, n2, sink_cb, &s);
    CHECK_EQ(s.count, 1);
    CHECK_EQ(s.type, 0x03);

    /* a leading 0x00 flush makes the first frame survive the garbage */
    kbd_deframer_feed(&d, (const uint8_t *)garbage, strlen(garbage), sink_cb, &s);
    const uint8_t z = 0;
    kbd_deframer_feed(&d, &z, 1, sink_cb, &s);
    kbd_deframer_feed(&d, w1, n1, sink_cb, &s);
    CHECK_EQ(s.count, 2);
    CHECK_EQ(s.len, sizeof(pl));
    CHECK(memcmp(s.payload, pl, sizeof(pl)) == 0);

    /* byte-at-a-time delivery */
    for (size_t i = 0; i < n2; i++) {
        kbd_deframer_feed(&d, w2 + i, 1, sink_cb, &s);
    }
    CHECK_EQ(s.count, 3);

    /* corrupted CRC */
    uint8_t bad[KBD_MAX_WIRE];
    memcpy(bad, w1, n1);
    bad[2] ^= 0x40;
    uint32_t e = d.errors;
    kbd_deframer_feed(&d, bad, n1, sink_cb, &s);
    CHECK_EQ(s.count, 3);
    CHECK_EQ(d.errors, e + 1);

    /* overlong junk is discarded, then recovery */
    uint8_t junk[600];
    memset(junk, 0x41, sizeof(junk));
    kbd_deframer_feed(&d, junk, sizeof(junk), sink_cb, &s);
    kbd_deframer_feed(&d, &z, 1, sink_cb, &s);
    kbd_deframer_feed(&d, w2, n2, sink_cb, &s);
    CHECK_EQ(s.count, 4);

    /* empty frames ignored silently */
    e = d.errors;
    const uint8_t zz[] = {0, 0, 0};
    kbd_deframer_feed(&d, zz, 3, sink_cb, &s);
    CHECK_EQ(d.errors, e);
}

static void test_too_long(void)
{
    uint8_t pl[KBD_MAX_PAYLOAD + 1] = {0}, out[KBD_MAX_WIRE];
    CHECK_EQ(kbd_frame_encode(1, 1, pl, sizeof(pl), out), 0);
    CHECK(kbd_frame_encode(1, 1, pl, KBD_MAX_PAYLOAD, out) <= KBD_MAX_WIRE);
}

int main(int argc, char **argv)
{
    RUN(test_crc);
    RUN(test_cobs_roundtrip);
    RUN(test_cobs_malformed);
    test_vectors(argc > 1 ? argv[1] : "proto/vectors.txt");
    RUN(test_deframer_resync);
    RUN(test_too_long);
    printf("vectors: %d\n", vectors_checked);
    T_DONE();
}
