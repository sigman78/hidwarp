/* Core state-machine tests against a recording fake platform. */
#include "kbd/core.h"
#include "t.h"

/* ------------------------------------------------------------------ fake platform */

typedef struct {
    uint8_t type, seq;
    uint8_t pl[KBD_MAX_PAYLOAD];
    size_t len;
} frame_t;

typedef struct {
    uint32_t now;
    kbd_deframer_t out; /* parses what the core writes */
    frame_t frames[512];
    int nframes;
    /* BLE */
    bool adv_on, adv_disc;
    kbd_addr_t adv_addr;
    char adv_name[32];
    uint8_t adv_method;
    int adv_starts;
    uint16_t disconnects[16];
    int ndisconnects;
    uint8_t kbd[64][8];
    int nkbd;
    uint16_t consumer[64];
    int nconsumer;
    int send_status;
    bool pk_accept;
    uint32_t pk;
    int npk;
    kbd_addr_t deleted[16];
    int ndeleted;
    /* misc */
    kbd_persist_t saved;
    int saves;
    bool save_fail;
    bool adv_fail;
    kbd_led_t led;
    int flashes;
    kbd_led_flash_t flash; /* last one */
    int reboots;
} fake_t;

static fake_t F;
static kbd_core_t C;
static const uint8_t MAC[6] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60};
static const kbd_addr_t HOST_A = {0, {0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6}};
static const kbd_addr_t HOST_B = {1, {0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xF6}};

static void on_out(void *ctx, uint8_t type, uint8_t seq, const uint8_t *pl, size_t len)
{
    if (F.nframes < (int)(sizeof(F.frames) / sizeof(F.frames[0]))) {
        frame_t *f = &F.frames[F.nframes++];
        f->type = type;
        f->seq = seq;
        memcpy(f->pl, pl, len);
        f->len = len;
    }
}
static void p_write(void *ctx, const uint8_t *d, size_t n)
{
    kbd_deframer_feed(&F.out, d, n, on_out, NULL);
}
static uint32_t p_now(void *ctx) { return F.now; }
static bool p_adv_start(void *ctx, const kbd_addr_t *own, bool disc, const char *name, uint8_t m)
{
    if (F.adv_fail) {
        F.adv_on = false;
        return false;
    }
    F.adv_on = true;
    F.adv_disc = disc;
    F.adv_addr = *own;
    snprintf(F.adv_name, sizeof(F.adv_name), "%s", name);
    F.adv_method = m;
    F.adv_starts++;
    return true;
}
static void p_adv_stop(void *ctx) { F.adv_on = false; }
static void p_disconnect(void *ctx, uint16_t conn) { F.disconnects[F.ndisconnects++ % 16] = conn; }
static int p_send_kbd(void *ctx, uint16_t conn, const uint8_t r[8])
{
    if (F.send_status == KBD_ST_OK) {
        memcpy(F.kbd[F.nkbd++ % 64], r, 8);
    }
    return F.send_status;
}
static int p_send_consumer(void *ctx, uint16_t conn, uint16_t u)
{
    if (F.send_status == KBD_ST_OK) {
        F.consumer[F.nconsumer++ % 64] = u;
    }
    return F.send_status;
}
static void p_pk(void *ctx, uint16_t conn, bool accept, uint32_t pk)
{
    F.pk_accept = accept;
    F.pk = pk;
    F.npk++;
}
static void p_del(void *ctx, const kbd_addr_t *a) { F.deleted[F.ndeleted++ % 16] = *a; }
static bool p_save(void *ctx, const kbd_persist_t *p)
{
    if (F.save_fail) {
        return false;
    }
    F.saved = *p;
    F.saves++;
    return true;
}
static void p_led(void *ctx, const kbd_led_t *l) { F.led = *l; }
static void p_flash(void *ctx, const kbd_led_flash_t *f)
{
    F.flashes++;
    F.flash = *f;
}
static void p_reboot(void *ctx) { F.reboots++; }

static const kbd_platform_t PLAT = {
    .write = p_write,
    .now_ms = p_now,
    .adv_start = p_adv_start,
    .adv_stop = p_adv_stop,
    .disconnect = p_disconnect,
    .send_keyboard = p_send_kbd,
    .send_consumer = p_send_consumer,
    .passkey_reply = p_pk,
    .delete_bond = p_del,
    .save = p_save,
    .led = p_led,
    .led_flash = p_flash,
    .reboot = p_reboot,
};

/* ------------------------------------------------------------------ helpers */

static void boot(const kbd_persist_t *stored)
{
    memset(&F, 0, sizeof(F));
    kbd_deframer_init(&F.out);
    F.now = 1000;
    kbd_core_init(&C, &PLAT, stored, MAC, "test-1.0", 1);
}

static uint8_t g_seq = 1;

/* Sends a request; returns its seq. */
static uint8_t req(uint8_t type, const uint8_t *pl, size_t len)
{
    uint8_t wire[KBD_MAX_WIRE];
    uint8_t seq = g_seq++;
    if (g_seq == 0) {
        g_seq = 1;
    }
    size_t n = kbd_frame_encode(type, seq, pl, len, wire);
    kbd_core_rx(&C, wire, n);
    return seq;
}

static const frame_t *find_resp(uint8_t type, uint8_t seq)
{
    for (int i = F.nframes - 1; i >= 0; i--) {
        if (F.frames[i].type == (type | KBD_RESP_FLAG) && F.frames[i].seq == seq) {
            return &F.frames[i];
        }
    }
    return NULL;
}

/* Request -> status byte of the response (or -1 if none). */
static int call(uint8_t type, const uint8_t *pl, size_t len)
{
    uint8_t seq = req(type, pl, len);
    const frame_t *f = find_resp(type, seq);
    return f && f->len >= 1 ? f->pl[0] : -1;
}

static const frame_t *last_evt(uint8_t type)
{
    for (int i = F.nframes - 1; i >= 0; i--) {
        if (F.frames[i].type == type) {
            return &F.frames[i];
        }
    }
    return NULL;
}

static int count_evt(uint8_t type)
{
    int n = 0;
    for (int i = 0; i < F.nframes; i++) {
        n += F.frames[i].type == type;
    }
    return n;
}

static int pairing_result(void)
{
    const frame_t *f = last_evt(KBD_EVT_PAIRING);
    return f ? f->pl[1] : -1;
}

static uint8_t kb_report[8];
static const uint8_t *report(uint8_t mods, uint8_t key)
{
    memset(kb_report, 0, 8);
    kb_report[0] = mods;
    kb_report[2] = key;
    return kb_report;
}

static bool is_zero_report(const uint8_t *r)
{
    static const uint8_t z[8] = {0};
    return memcmp(r, z, 8) == 0;
}

/* Full pairing of profile `idx` with host `h` on connection `conn`, ending READY. */
static void pair(uint8_t idx, const kbd_addr_t *h, uint16_t conn)
{
    uint8_t pl[3] = {idx, 60, 0};
    CHECK_EQ(call(KBD_REQ_PAIR_START, pl, 3), KBD_ST_OK);
    if (C.link == KBD_LINK_SWITCHING) {
        kbd_core_ble_disconnected(&C, C.conn, 0x16);
    }
    CHECK_EQ(C.link, KBD_LINK_PAIRING);
    kbd_core_ble_connected(&C, conn, h);
    kbd_core_ble_passkey_request(&C, conn);
    uint8_t pk[5] = {1, 0x40, 0xE2, 0x01, 0x00}; /* 123456 */
    CHECK_EQ(call(KBD_REQ_PASSKEY, pk, 5), KBD_ST_OK);
    kbd_core_ble_encrypted(&C, conn, true, 0, h);
    kbd_core_ble_subscribed(&C, conn, true);
    CHECK_EQ(C.link, KBD_LINK_READY);
}

/* ------------------------------------------------------------------ tests */

static void test_boot_fresh(void)
{
    boot(NULL);
    CHECK(F.nframes >= 1);
    CHECK_EQ(F.frames[0].type, KBD_EVT_BOOT);
    CHECK_EQ(F.frames[0].pl[0], 1);
    CHECK_EQ(F.frames[0].pl[1], 8);
    CHECK(memcmp(F.frames[0].pl + 2, "test-1.0", 8) == 0);
    CHECK_EQ(C.link, KBD_LINK_IDLE);
    CHECK(!F.adv_on);
    CHECK_EQ(F.saves, 1);
    CHECK_EQ(F.saved.magic, KBD_PERSIST_MAGIC);
    CHECK_EQ(F.led.mode, KBD_LED_BLINK_RARE);
    CHECK_EQ(F.led.alert, 0);
    CHECK_EQ(C.errors, 0);
}

static void test_basic_requests(void)
{
    boot(NULL);
    uint8_t hello[2] = {1, 0};
    uint8_t seq = req(KBD_REQ_HELLO, hello, 2);
    const frame_t *f = find_resp(KBD_REQ_HELLO, seq);
    CHECK(f != NULL);
    if (f) {
        CHECK_EQ(f->pl[0], KBD_ST_OK);
        CHECK_EQ(f->pl[1], KBD_PROTO_MAJOR);
        CHECK_EQ(f->pl[3], KBD_PROFILE_COUNT);
        CHECK_EQ(f->pl[4], 8);
        CHECK_EQ(f->pl[4 + 1 + 8], 7); /* name "HIDWarp" */
    }
    uint8_t ping[3] = {9, 0, 7};
    seq = req(KBD_REQ_PING, ping, 3);
    f = find_resp(KBD_REQ_PING, seq);
    CHECK(f && f->len == 4 && f->pl[0] == 0 && memcmp(f->pl + 1, ping, 3) == 0);

    CHECK_EQ(call(0x3E, NULL, 0), KBD_ST_UNKNOWN_CMD);
    CHECK_EQ(call(KBD_REQ_SELECT, NULL, 0), KBD_ST_BAD_LEN);
    uint8_t bad = 7;
    CHECK_EQ(call(KBD_REQ_SELECT, &bad, 1), KBD_ST_BAD_ARG);
    CHECK_EQ(call(KBD_REQ_PAIR_CANCEL, NULL, 0), KBD_ST_BAD_STATE);
    uint8_t pk[5] = {1, 0, 0, 0, 0};
    CHECK_EQ(call(KBD_REQ_PASSKEY, pk, 5), KBD_ST_BAD_STATE);
    CHECK_EQ(call(KBD_REQ_DISCONNECT, NULL, 0), KBD_ST_BAD_STATE);

    /* STATUS layout */
    seq = req(KBD_REQ_STATUS, NULL, 0);
    f = find_resp(KBD_REQ_STATUS, seq);
    CHECK(f != NULL);
    if (f) {
        CHECK_EQ(f->pl[0], KBD_ST_OK);
        CHECK_EQ(f->pl[1], 0);             /* active */
        CHECK_EQ(f->pl[2], KBD_LINK_IDLE); /* link */
        CHECK_EQ(f->pl[14], KBD_PROFILE_COUNT);
        /* 3 records of 1+1+6+1+6+1 (empty label) */
        CHECK_EQ(f->len, 15 + 3 * 16);
        kbd_addr_t own;
        kbd_ident_derive(MAC, 1, 0, &own);
        CHECK(memcmp(f->pl + 15 + 16 + 2, own.val, 6) == 0);
    }
}

static void test_seq0_suppresses_ok_only(void)
{
    boot(NULL);
    uint8_t wire[KBD_MAX_WIRE];
    int before = F.nframes;
    size_t n = kbd_frame_encode(KBD_REQ_PING, 0, NULL, 0, wire);
    kbd_core_rx(&C, wire, n);
    CHECK_EQ(F.nframes, before); /* OK suppressed */
    n = kbd_frame_encode(KBD_REQ_KEYBOARD, 0, report(0, 4), 8, wire);
    kbd_core_rx(&C, wire, n);
    CHECK_EQ(F.nframes, before + 1); /* NOT_READY still reported */
    CHECK_EQ(F.frames[before].type, KBD_REQ_KEYBOARD | KBD_RESP_FLAG);
    CHECK_EQ(F.frames[before].pl[0], KBD_ST_NOT_READY);
}

static void test_pairing_flow(void)
{
    boot(NULL);
    uint8_t pl[3] = {0, 30, 0};
    CHECK_EQ(call(KBD_REQ_PAIR_START, pl, 3), KBD_ST_OK);
    CHECK_EQ(pairing_result(), KBD_PAIR_OPENED);
    CHECK_EQ(C.link, KBD_LINK_PAIRING);
    CHECK(F.adv_on && F.adv_disc);
    kbd_addr_t own0;
    kbd_ident_derive(MAC, 0, 0, &own0);
    CHECK(memcmp(&F.adv_addr, &own0, sizeof(own0)) == 0);
    CHECK_EQ(F.adv_addr.val[5] & 0xC0, 0xC0);
    CHECK_EQ(F.led.mode, KBD_LED_BLINK_FAST);
    /* profile 1 (blue) alternating between full and a quarter of the brightness */
    CHECK(F.led.r2 == 0 && F.led.g2 == 0 && F.led.b2 == C.st.cfg.led_level / 4);
    CHECK(F.led.b == C.st.cfg.led_level && F.led.b2 < F.led.b);

    kbd_core_ble_connected(&C, 5, &HOST_B); /* RPA-looking address before resolution */
    CHECK_EQ(C.link, KBD_LINK_CONNECTED);
    CHECK(kbd_core_pairing_allowed(&C, 5));
    kbd_core_ble_passkey_request(&C, 5);
    const frame_t *e = last_evt(KBD_EVT_PASSKEY_REQUEST);
    CHECK(e && e->pl[0] == 0);
    uint8_t pk[5] = {1, 0x40, 0xE2, 0x01, 0x00};
    CHECK_EQ(call(KBD_REQ_PASSKEY, pk, 5), KBD_ST_OK);
    CHECK(F.npk == 1 && F.pk_accept && F.pk == 123456);
    CHECK_EQ(call(KBD_REQ_PASSKEY, pk, 5), KBD_ST_BAD_STATE); /* only once */

    int saves = F.saves;
    kbd_core_ble_encrypted(&C, 5, true, 0, &HOST_A);
    CHECK_EQ(C.link, KBD_LINK_SECURED);
    CHECK_EQ(pairing_result(), KBD_PAIR_SUCCESS);
    CHECK(!C.pairing);
    CHECK(F.flash.count == 3 && F.flash.r == F.flash.g && F.flash.g == F.flash.b); /* white x3 */
    CHECK_EQ(F.led.r2 | F.led.g2 | F.led.b2, 0); /* no more dim phase */
    CHECK(F.saves > saves);
    CHECK(F.saved.profiles[0].bonded);
    CHECK(memcmp(&F.saved.profiles[0].peer, &HOST_A, sizeof(HOST_A)) == 0);
    e = last_evt(KBD_EVT_PROFILE);
    CHECK(e && e->pl[0] == 0 && (e->pl[1] & KBD_PROFILE_F_BONDED));

    CHECK_EQ(call(KBD_REQ_KEYBOARD, report(2, 0x0B), 8), KBD_ST_NOT_READY);
    kbd_core_ble_subscribed(&C, 5, true);
    CHECK_EQ(C.link, KBD_LINK_READY);
    CHECK_EQ(F.led.mode, KBD_LED_SOLID);
    CHECK_EQ(call(KBD_REQ_KEYBOARD, report(2, 0x0B), 8), KBD_ST_OK);
    CHECK_EQ(F.nkbd, 1);
    CHECK_EQ(F.kbd[0][0], 2);
    CHECK_EQ(F.kbd[0][2], 0x0B);
    CHECK(F.flash.count == 1 && F.flash.on_ms == 40 && F.flash.g > 0); /* white activity */
    uint8_t vol[2] = {0xE9, 0};
    CHECK_EQ(call(KBD_REQ_CONSUMER, vol, 2), KBD_ST_OK);
    CHECK_EQ(F.consumer[0], 0xE9);

    F.send_status = KBD_ST_BUSY;
    CHECK_EQ(call(KBD_REQ_KEYBOARD, report(0, 0), 8), KBD_ST_BUSY);
    F.send_status = KBD_ST_OK;

    kbd_core_ble_leds(&C, 5, 0x02);
    e = last_evt(KBD_EVT_LEDS);
    CHECK(e && e->pl[1] == 0x02);

    /* LINK event carries the identity address after encryption */
    kbd_core_ble_disconnected(&C, 5, 0x13);
    e = last_evt(KBD_EVT_LINK);
    CHECK(e && e->pl[1] == KBD_LINK_ADVERTISING && e->pl[9] == 0x13);
    CHECK(F.adv_on && !F.adv_disc);
    CHECK_EQ(F.led.mode, KBD_LED_BLINK_SLOW);
}

static void test_pairing_failure_and_timeout(void)
{
    boot(NULL);
    uint8_t pl[3] = {1, 10, 0};
    CHECK_EQ(call(KBD_REQ_PAIR_START, pl, 3), KBD_ST_OK);
    CHECK_EQ(C.st.active, 1);
    kbd_core_ble_connected(&C, 3, &HOST_A);
    kbd_core_ble_encrypted(&C, 3, false, 0x04, &HOST_A);
    const frame_t *e = last_evt(KBD_EVT_PAIRING);
    CHECK(e && e->pl[1] == KBD_PAIR_FAILED && e->pl[2] == 0x04);
    CHECK(F.flash.count == 3 && F.flash.r > 0 && F.flash.g == 0 && F.flash.b == 0); /* red x3 */
    CHECK(C.pairing); /* still open */
    CHECK_EQ(F.ndisconnects, 1);
    kbd_core_ble_disconnected(&C, 3, 0x05);
    CHECK_EQ(C.link, KBD_LINK_PAIRING);

    F.now += 9000;
    kbd_core_tick(&C);
    CHECK(C.pairing);
    F.now += 1000;
    kbd_core_tick(&C);
    CHECK(!C.pairing);
    CHECK_EQ(pairing_result(), KBD_PAIR_TIMEOUT);
    CHECK(F.flashes == 2 && F.flash.count == 3 && F.flash.g == 0); /* red again */
    CHECK_EQ(C.link, KBD_LINK_IDLE);
    CHECK(!F.adv_on);
}

static void test_cancel_while_connected(void)
{
    boot(NULL);
    uint8_t pl[3] = {0, 0, 0}; /* default timeout */
    CHECK_EQ(call(KBD_REQ_PAIR_START, pl, 3), KBD_ST_OK);
    CHECK_EQ(C.pairing_deadline_ms - F.now, KBD_PAIR_TIMEOUT_DEFAULT_S * 1000);
    kbd_core_ble_connected(&C, 2, &HOST_A);
    CHECK_EQ(call(KBD_REQ_PAIR_CANCEL, NULL, 0), KBD_ST_OK);
    CHECK_EQ(pairing_result(), KBD_PAIR_CANCELLED);
    CHECK_EQ(F.ndisconnects, 1);
    CHECK_EQ(C.link, KBD_LINK_SWITCHING);
    kbd_core_ble_disconnected(&C, 2, 0x16);
    CHECK_EQ(C.link, KBD_LINK_IDLE);
}

static void test_reject_outside_window(void)
{
    boot(NULL);
    pair(0, &HOST_A, 1);
    kbd_core_ble_disconnected(&C, 1, 0x13);
    CHECK_EQ(C.link, KBD_LINK_ADVERTISING);
    /* passkey request with no window */
    kbd_core_ble_connected(&C, 2, &HOST_B);
    CHECK(!kbd_core_pairing_allowed(&C, 2));
    kbd_core_ble_passkey_request(&C, 2);
    CHECK(F.npk == 2 && !F.pk_accept);
    /* Just Works bond from a stranger completes anyway -> deleted + dropped */
    int nd = F.ndisconnects;
    kbd_core_ble_encrypted(&C, 2, true, 0, &HOST_B);
    CHECK_EQ(F.ndisconnects, nd + 1);
    CHECK_EQ(F.ndeleted, 1);
    CHECK(memcmp(&F.deleted[0], &HOST_B, sizeof(HOST_B)) == 0);
    CHECK(C.st.profiles[0].bonded);
    CHECK(memcmp(&C.st.profiles[0].peer, &HOST_A, sizeof(HOST_A)) == 0);
    kbd_core_ble_disconnected(&C, 2, 0x16);
    /* bonded host reconnects fine */
    kbd_core_ble_connected(&C, 3, &HOST_A);
    kbd_core_ble_subscribed(&C, 3, true); /* CCCD restored before ENC event: fine */
    CHECK_EQ(C.link, KBD_LINK_CONNECTED);
    kbd_core_ble_encrypted(&C, 3, true, 0, &HOST_A);
    CHECK_EQ(C.link, KBD_LINK_READY);
}

static void test_select_switching(void)
{
    boot(NULL);
    pair(0, &HOST_A, 1);
    CHECK_EQ(call(KBD_REQ_KEYBOARD, report(0, 4), 8), KBD_ST_OK);
    int nk = F.nkbd;
    uint8_t p1 = 1;
    CHECK_EQ(call(KBD_REQ_SELECT, &p1, 1), KBD_ST_OK);
    CHECK_EQ(F.nkbd, nk + 1);
    CHECK(is_zero_report(F.kbd[nk])); /* released on old host before switching */
    CHECK_EQ(C.link, KBD_LINK_SWITCHING);
    CHECK_EQ(F.disconnects[F.ndisconnects - 1], 1);
    CHECK_EQ(F.saved.active, 1);
    CHECK_EQ(F.led.mode, KBD_LED_OFF);
    CHECK_EQ(call(KBD_REQ_KEYBOARD, report(0, 4), 8), KBD_ST_NOT_READY);
    /* regression (seen on hardware): CCCD teardown / late security events for the old link
     * must not revive it while switching */
    kbd_core_ble_subscribed(&C, 1, true);
    CHECK_EQ(C.link, KBD_LINK_SWITCHING);
    kbd_core_ble_subscribed(&C, 1, false);
    CHECK_EQ(C.link, KBD_LINK_SWITCHING);
    kbd_core_ble_encrypted(&C, 1, true, 0, &HOST_A);
    CHECK_EQ(C.link, KBD_LINK_SWITCHING);
    CHECK_EQ(call(KBD_REQ_KEYBOARD, report(0, 4), 8), KBD_ST_NOT_READY);
    kbd_core_ble_disconnected(&C, 1, 0x16);
    CHECK_EQ(C.link, KBD_LINK_IDLE); /* profile 2 has no bond */
    CHECK(!F.adv_on);

    /* selecting back to the bonded profile advertises its identity */
    uint8_t p0 = 0;
    CHECK_EQ(call(KBD_REQ_SELECT, &p0, 1), KBD_ST_OK);
    CHECK_EQ(C.link, KBD_LINK_ADVERTISING);
    kbd_addr_t own0;
    kbd_ident_derive(MAC, 0, C.st.profiles[0].gen, &own0);
    CHECK(memcmp(&F.adv_addr, &own0, sizeof(own0)) == 0);
    /* same profile again: no-op */
    int starts = F.adv_starts;
    CHECK_EQ(call(KBD_REQ_SELECT, &p0, 1), KBD_ST_OK);
    CHECK_EQ(F.adv_starts, starts);
}

static void test_switch_timeout(void)
{
    boot(NULL);
    pair(0, &HOST_A, 4);
    uint8_t p1 = 1;
    CHECK_EQ(call(KBD_REQ_SELECT, &p1, 1), KBD_ST_OK);
    CHECK_EQ(C.link, KBD_LINK_SWITCHING);
    F.now += 3000;
    kbd_core_tick(&C);
    CHECK_EQ(C.conn, KBD_CONN_NONE);
    CHECK_EQ(C.link, KBD_LINK_IDLE);
    /* late disconnect event for the old conn is ignored */
    kbd_core_ble_disconnected(&C, 4, 0x16);
    CHECK_EQ(C.link, KBD_LINK_IDLE);
}

static void test_repair_rotates_identity(void)
{
    boot(NULL);
    pair(0, &HOST_A, 1);
    kbd_addr_t before = F.adv_addr;
    uint16_t gen = C.st.profiles[0].gen;
    uint8_t pl[3] = {0, 60, 0};
    CHECK_EQ(call(KBD_REQ_PAIR_START, pl, 3), KBD_ST_OK);
    CHECK_EQ(C.st.profiles[0].gen, gen + 1);
    CHECK(!C.st.profiles[0].bonded);
    CHECK(F.ndeleted >= 1 && memcmp(&F.deleted[F.ndeleted - 1], &HOST_A, sizeof(HOST_A)) == 0);
    CHECK_EQ(C.link, KBD_LINK_SWITCHING); /* old host dropped */
    kbd_core_ble_disconnected(&C, 1, 0x16);
    CHECK_EQ(C.link, KBD_LINK_PAIRING);
    CHECK(F.adv_disc);
    CHECK(memcmp(&F.adv_addr, &before, sizeof(before)) != 0);
}

static void test_host_moves_between_profiles(void)
{
    boot(NULL);
    pair(0, &HOST_A, 1);
    pair(1, &HOST_A, 2);
    CHECK(!C.st.profiles[0].bonded);
    CHECK_EQ(C.st.profiles[0].gen, 1);
    CHECK(C.st.profiles[1].bonded);
    CHECK_EQ(C.st.active, 1);
}

static void test_keepalive_watchdog(void)
{
    boot(NULL);
    pair(0, &HOST_A, 1);
    CHECK_EQ(call(KBD_REQ_KEYBOARD, report(1, 0), 8), KBD_ST_OK); /* LCtrl held */
    int nk = F.nkbd;
    F.now += 1999;
    kbd_core_tick(&C);
    CHECK_EQ(F.nkbd, nk);
    CHECK_EQ(call(KBD_REQ_PING, NULL, 0), KBD_ST_OK); /* keepalive */
    F.now += 1999;
    kbd_core_tick(&C);
    CHECK_EQ(F.nkbd, nk);
    F.now += 1;
    kbd_core_tick(&C);
    CHECK_EQ(F.nkbd, nk + 1);
    CHECK(is_zero_report(F.kbd[nk]));
    CHECK_EQ(count_evt(KBD_EVT_WATCHDOG), 1);
    CHECK(F.flash.count == 1 && F.flash.on_ms == 300 && F.flash.r == C.st.cfg.led_level &&
          F.flash.g == 0); /* red, scaled to LED_LEVEL */
    F.now += 5000;
    kbd_core_tick(&C);
    CHECK_EQ(count_evt(KBD_EVT_WATCHDOG), 1); /* only once */

    /* released state: no watchdog */
    CHECK_EQ(call(KBD_REQ_KEYBOARD, report(0, 0), 8), KBD_ST_OK);
    F.now += 10000;
    kbd_core_tick(&C);
    CHECK_EQ(count_evt(KBD_EVT_WATCHDOG), 1);

    /* disabled */
    uint8_t cfg[3] = {KBD_CFG_KEEPALIVE_MS, 0, 0};
    CHECK_EQ(call(KBD_REQ_CONFIG_SET, cfg, 3), KBD_ST_OK);
    CHECK_EQ(call(KBD_REQ_KEYBOARD, report(0, 4), 8), KBD_ST_OK);
    F.now += 60000;
    kbd_core_tick(&C);
    CHECK_EQ(count_evt(KBD_EVT_WATCHDOG), 1);
}

static void test_unpair(void)
{
    boot(NULL);
    pair(1, &HOST_B, 1);
    uint8_t p0 = 0;
    CHECK_EQ(call(KBD_REQ_SELECT, &p0, 1), KBD_ST_OK);
    kbd_core_ble_disconnected(&C, 1, 0x16);
    /* unpair inactive profile: no link change */
    uint8_t p1 = 1;
    CHECK_EQ(call(KBD_REQ_UNPAIR, &p1, 1), KBD_ST_OK);
    CHECK(!C.st.profiles[1].bonded);
    CHECK_EQ(C.st.profiles[1].gen, 1);
    CHECK(memcmp(&F.deleted[F.ndeleted - 1], &HOST_B, sizeof(HOST_B)) == 0);
    uint8_t bad = 5;
    CHECK_EQ(call(KBD_REQ_UNPAIR, &bad, 1), KBD_ST_BAD_ARG);

    pair(0, &HOST_A, 2);
    uint8_t all = 0xFF;
    CHECK_EQ(call(KBD_REQ_UNPAIR, &all, 1), KBD_ST_OK);
    for (int i = 0; i < KBD_PROFILE_COUNT; i++) {
        CHECK(!F.saved.profiles[i].bonded);
    }
    CHECK_EQ(C.link, KBD_LINK_SWITCHING);
    kbd_core_ble_disconnected(&C, 2, 0x16);
    CHECK_EQ(C.link, KBD_LINK_IDLE);
}

static void test_config(void)
{
    boot(NULL);
    uint8_t name[] = {KBD_CFG_NAME, 5, 'k', 'b', 'd', '-', '2'};
    CHECK_EQ(call(KBD_REQ_CONFIG_SET, name, sizeof(name)), KBD_ST_OK);
    CHECK(strcmp(F.saved.cfg.name, "kbd-2") == 0);
    uint8_t key = KBD_CFG_NAME;
    uint8_t seq = req(KBD_REQ_CONFIG_GET, &key, 1);
    const frame_t *f = find_resp(KBD_REQ_CONFIG_GET, seq);
    CHECK(f && f->pl[0] == 0 && f->pl[1] == KBD_CFG_NAME && f->pl[2] == 5 &&
          memcmp(f->pl + 3, "kbd-2", 5) == 0);

    uint8_t badlen[] = {KBD_CFG_NAME, 9, 'x'};
    CHECK_EQ(call(KBD_REQ_CONFIG_SET, badlen, sizeof(badlen)), KBD_ST_BAD_LEN);
    uint8_t empty[] = {KBD_CFG_NAME, 0};
    CHECK_EQ(call(KBD_REQ_CONFIG_SET, empty, sizeof(empty)), KBD_ST_BAD_ARG);
    uint8_t meth[] = {KBD_CFG_PAIR_METHOD, 2};
    CHECK_EQ(call(KBD_REQ_CONFIG_SET, meth, 2), KBD_ST_BAD_ARG);
    meth[1] = 1;
    CHECK_EQ(call(KBD_REQ_CONFIG_SET, meth, 2), KBD_ST_OK);
    uint8_t lvl[] = {KBD_CFG_LOG_LEVEL, 9};
    CHECK_EQ(call(KBD_REQ_CONFIG_SET, lvl, 2), KBD_ST_BAD_ARG);
    uint8_t unk[] = {99, 1};
    CHECK_EQ(call(KBD_REQ_CONFIG_SET, unk, 2), KBD_ST_BAD_ARG);
    key = 99;
    CHECK_EQ(call(KBD_REQ_CONFIG_GET, &key, 1), KBD_ST_BAD_ARG);

    /* name and method used by the next advertising start */
    uint8_t pl[3] = {2, 60, 0};
    CHECK_EQ(call(KBD_REQ_PAIR_START, pl, 3), KBD_ST_OK);
    CHECK(strcmp(F.adv_name, "kbd-2") == 0);
    CHECK_EQ(F.adv_method, KBD_PAIR_METHOD_JUST_WORKS);

    uint8_t led[] = {KBD_CFG_LED_LEVEL, 0};
    CHECK_EQ(call(KBD_REQ_CONFIG_SET, led, 2), KBD_ST_OK);
    CHECK_EQ(F.led.mode, KBD_LED_OFF);

    F.save_fail = true;
    led[1] = 10;
    CHECK_EQ(call(KBD_REQ_CONFIG_SET, led, 2), KBD_ST_STORAGE);
    CHECK(C.errors & (1u << KBD_ERR_STORAGE));
    const frame_t *e = last_evt(KBD_EVT_ERROR);
    CHECK(e && e->len == 2 && e->pl[0] == KBD_ERR_STORAGE && e->pl[1] == 1);
}

static void test_errors(void)
{
    /* advertising failure: raised, shown, re-sent after HELLO, cleared by the next success */
    boot(NULL);
    pair(0, &HOST_A, 1);
    F.adv_fail = true;
    kbd_core_ble_disconnected(&C, 1, 0x08);
    CHECK_EQ(C.link, KBD_LINK_ADVERTISING);
    CHECK(C.errors & (1u << KBD_ERR_BLE));
    const frame_t *e = last_evt(KBD_EVT_ERROR);
    CHECK(e && e->pl[0] == KBD_ERR_BLE && e->pl[1] == 1);
    CHECK_EQ(F.led.alert, C.st.cfg.led_level);
    CHECK_EQ(F.led.mode, KBD_LED_BLINK_SLOW); /* the normal pattern stays underneath */

    int n = count_evt(KBD_EVT_ERROR);
    uint8_t hello[2] = {1, 1};
    req(KBD_REQ_HELLO, hello, 2);
    CHECK_EQ(count_evt(KBD_EVT_ERROR), n + 1);
    e = last_evt(KBD_EVT_ERROR);
    CHECK(e && e->pl[0] == KBD_ERR_BLE && e->pl[1] == 1);

    F.adv_fail = false;
    kbd_core_ble_adv_ended(&C); /* retry */
    CHECK_EQ(C.errors, 0);
    e = last_evt(KBD_EVT_ERROR);
    CHECK(e && e->pl[0] == KBD_ERR_BLE && e->pl[1] == 0);
    CHECK_EQ(F.led.alert, 0);
    n = count_evt(KBD_EVT_ERROR);
    req(KBD_REQ_HELLO, hello, 2);
    CHECK_EQ(count_evt(KBD_EVT_ERROR), n); /* nothing to repeat */

    /* BLE stack reset: red sequence, error until advertising is restored */
    int fl = F.flashes;
    kbd_core_ble_reset(&C, 2);
    CHECK_EQ(F.flashes, fl + 1);
    CHECK(F.flash.count == 3 && F.flash.g == 0);
    CHECK(C.errors & (1u << KBD_ERR_BLE));
    kbd_core_ble_adv_ended(&C); /* the platform reports this after the resync */
    CHECK_EQ(C.errors, 0);

    /* a connection also proves the radio works */
    kbd_core_ble_reset(&C, 2);
    kbd_core_ble_connected(&C, 2, &HOST_A);
    CHECK_EQ(C.errors, 0);

    /* storage: cleared by the next successful save */
    boot(NULL);
    F.save_fail = true;
    uint8_t lvl[] = {KBD_CFG_LED_LEVEL, 40};
    CHECK_EQ(call(KBD_REQ_CONFIG_SET, lvl, 2), KBD_ST_STORAGE);
    CHECK_EQ(F.led.alert, 40);
    F.save_fail = false;
    lvl[1] = 0;
    CHECK_EQ(call(KBD_REQ_CONFIG_SET, lvl, 2), KBD_ST_OK);
    CHECK_EQ(C.errors, 0);

    /* LED_LEVEL 0 means off: no overlay and no flashes, but the event still goes out */
    F.adv_fail = true;
    fl = F.flashes;
    kbd_core_ble_reset(&C, 1);
    CHECK(C.errors & (1u << KBD_ERR_BLE));
    CHECK_EQ(F.led.alert, 0);
    CHECK_EQ(F.led.mode, KBD_LED_OFF);
    CHECK_EQ(F.flashes, fl);
}

static void sample(kbd_led_render_t *r, uint32_t t, uint8_t r0, uint8_t g0, uint8_t b0)
{
    uint8_t rgb[3];
    kbd_led_render_sample(r, t, rgb);
    CHECK(rgb[0] == r0 && rgb[1] == g0 && rgb[2] == b0);
}

static void test_led_render(void)
{
    kbd_led_render_t R;
    kbd_led_render_init(&R);
    sample(&R, 0, 0, 0, 0);

    kbd_led_t l = {.r = 0, .g = 0, .b = 20, .mode = KBD_LED_SOLID};
    kbd_led_render_set(&R, &l);
    sample(&R, 777, 0, 0, 20);

    l.mode = KBD_LED_BLINK_SLOW; /* 120 ms blip every second */
    kbd_led_render_set(&R, &l);
    sample(&R, 5000, 0, 0, 20);
    sample(&R, 5119, 0, 0, 20);
    sample(&R, 5120, 0, 0, 0);
    sample(&R, 5999, 0, 0, 0);

    l.mode = KBD_LED_BLINK_RARE; /* 120 ms blip every 3 s */
    kbd_led_render_set(&R, &l);
    sample(&R, 6000, 0, 0, 20);
    sample(&R, 7000, 0, 0, 0);
    sample(&R, 8000, 0, 0, 0);
    sample(&R, 9000, 0, 0, 20);

    l.mode = KBD_LED_BLINK_FAST; /* 2 Hz, alternating with colour 2 */
    l.b2 = 5;
    kbd_led_render_set(&R, &l);
    sample(&R, 1000, 0, 0, 20);
    sample(&R, 1249, 0, 0, 20);
    sample(&R, 1250, 0, 0, 5);
    sample(&R, 1500, 0, 0, 20);

    /* error overlay: two red blinks with gaps at the start of every 2 s, then the pattern */
    l.mode = KBD_LED_SOLID;
    l.alert = 30;
    kbd_led_render_set(&R, &l);
    sample(&R, 4000, 30, 0, 0);
    sample(&R, 4150, 0, 0, 0);
    sample(&R, 4300, 30, 0, 0);
    sample(&R, 4450, 0, 0, 0);
    sample(&R, 4600, 0, 0, 20);
    sample(&R, 5999, 0, 0, 20);

    /* one-shot sequences win over the overlay; a short flash never cuts a longer one */
    l.alert = 0;
    kbd_led_render_set(&R, &l);
    kbd_led_flash_t fail = {30, 0, 0, 3, 150, 150}; /* 750 ms */
    kbd_led_flash_t key = {20, 20, 20, 1, 40, 0};
    kbd_led_render_flash(&R, &fail, 10000);
    sample(&R, 10000, 30, 0, 0);
    kbd_led_render_flash(&R, &key, 10100);
    sample(&R, 10149, 30, 0, 0);
    sample(&R, 10150, 0, 0, 0);
    sample(&R, 10300, 30, 0, 0);
    sample(&R, 10749, 30, 0, 0);
    sample(&R, 10750, 0, 0, 20); /* back to the steady pattern */
    kbd_led_render_flash(&R, &key, 11000);
    sample(&R, 11039, 20, 20, 20);
    kbd_led_render_flash(&R, &fail, 11020); /* longer: replaces the key flash */
    sample(&R, 11039, 30, 0, 0);
    sample(&R, 11770, 0, 0, 20);
}

static void test_log_levels(void)
{
    boot(NULL);
    int n = count_evt(KBD_EVT_LOG);
    kbd_core_log(&C, KBD_LOG_DEBUG, "hidden %d", 1);
    CHECK_EQ(count_evt(KBD_EVT_LOG), n);
    kbd_core_log(&C, KBD_LOG_WARN, "shown %d", 2);
    CHECK_EQ(count_evt(KBD_EVT_LOG), n + 1);
    const frame_t *e = last_evt(KBD_EVT_LOG);
    CHECK(e && e->pl[0] == KBD_LOG_WARN && e->len == 8 && memcmp(e->pl + 1, "shown 2", 7) == 0);
    /* event seq numbers are consecutive */
    uint8_t prev = 0;
    bool first = true, consecutive = true;
    for (int i = 0; i < F.nframes; i++) {
        if (F.frames[i].type >= 0xC0) {
            if (!first && F.frames[i].seq != (uint8_t)(prev + 1)) {
                consecutive = false;
            }
            prev = F.frames[i].seq;
            first = false;
        }
    }
    CHECK(consecutive);
}

static void test_label_and_persistence(void)
{
    boot(NULL);
    uint8_t lab[] = {2, 4, 'w', 'o', 'r', 'k'};
    CHECK_EQ(call(KBD_REQ_SET_LABEL, lab, sizeof(lab)), KBD_ST_OK);
    const frame_t *e = last_evt(KBD_EVT_PROFILE);
    CHECK(e && e->pl[0] == 2 && e->pl[15] == 4 && memcmp(e->pl + 16, "work", 4) == 0);
    uint8_t toolong[19] = {0, 17};
    memset(toolong + 2, 'x', 17);
    CHECK_EQ(call(KBD_REQ_SET_LABEL, toolong, sizeof(toolong)), KBD_ST_BAD_ARG);
    pair(2, &HOST_B, 9);

    kbd_persist_t saved = F.saved;
    boot(&saved); /* reboot with stored state */
    CHECK_EQ(C.st.active, 2);
    CHECK(strcmp(C.st.profiles[2].label, "work") == 0);
    CHECK_EQ(C.link, KBD_LINK_ADVERTISING);
    CHECK(F.adv_on && !F.adv_disc);
    CHECK_EQ(F.saves, 0); /* valid state is not rewritten on boot */

    saved.magic = 0;
    boot(&saved);
    CHECK_EQ(C.link, KBD_LINK_IDLE);
    CHECK_EQ(F.saves, 1);
}

static void check_led_is_profile(uint8_t idx)
{
    uint8_t r, g, b;
    kbd_profile_color(idx, &r, &g, &b);
    /* scaled colour: zero channels stay zero, non-zero channels are lit */
    CHECK_EQ(F.led.r != 0, r != 0);
    CHECK_EQ(F.led.g != 0, g != 0);
    CHECK_EQ(F.led.b != 0, b != 0);
}

static void test_buttons_and_reboot(void)
{
    boot(NULL);
    check_led_is_profile(0);
    kbd_core_button(&C, KBD_BUTTON_SHORT);
    CHECK_EQ(C.st.active, 1);
    /* regression: IDLE -> IDLE switch must still repaint the LED in the new colour */
    CHECK_EQ(C.link, KBD_LINK_IDLE);
    check_led_is_profile(1);
    kbd_core_button(&C, KBD_BUTTON_SHORT);
    check_led_is_profile(2);
    kbd_core_button(&C, KBD_BUTTON_SHORT);
    CHECK_EQ(C.st.active, 0);
    check_led_is_profile(0);
    kbd_core_button(&C, KBD_BUTTON_LONG);
    CHECK(C.pairing);
    CHECK_EQ(C.link, KBD_LINK_PAIRING);
    CHECK_EQ(call(KBD_REQ_REBOOT, NULL, 0), KBD_ST_OK);
    CHECK_EQ(F.reboots, 1);
}

static void test_identity(void)
{
    kbd_addr_t a, b, c;
    kbd_ident_derive(MAC, 0, 0, &a);
    kbd_ident_derive(MAC, 1, 0, &b);
    kbd_ident_derive(MAC, 0, 1, &c);
    CHECK_EQ(a.type, 1);
    CHECK_EQ(a.val[5] & 0xC0, 0xC0);
    CHECK(memcmp(a.val, b.val, 6) != 0);
    CHECK(memcmp(a.val, c.val, 6) != 0);
    kbd_addr_t a2;
    kbd_ident_derive(MAC, 0, 0, &a2);
    CHECK(memcmp(a.val, a2.val, 6) == 0);
    /* golden value: identities must never change between firmware versions, or every
     * bonded host loses the keyboard after an update */
    static const uint8_t golden[6] = {0x96, 0x0C, 0xA7, 0x46, 0xB3, 0xCD}; /* CD:B3:46:A7:0C:96 */
    CHECK(memcmp(a.val, golden, 6) == 0);
}

int main(void)
{
    RUN(test_identity);
    RUN(test_boot_fresh);
    RUN(test_basic_requests);
    RUN(test_seq0_suppresses_ok_only);
    RUN(test_pairing_flow);
    RUN(test_pairing_failure_and_timeout);
    RUN(test_cancel_while_connected);
    RUN(test_reject_outside_window);
    RUN(test_select_switching);
    RUN(test_switch_timeout);
    RUN(test_repair_rotates_identity);
    RUN(test_host_moves_between_profiles);
    RUN(test_keepalive_watchdog);
    RUN(test_unpair);
    RUN(test_config);
    RUN(test_log_levels);
    RUN(test_label_and_persistence);
    RUN(test_buttons_and_reboot);
    RUN(test_errors);
    RUN(test_led_render);
    T_DONE();
}
