#include "kbd/core.h"

#include <stdio.h>
#include <string.h>

#define SWITCH_TIMEOUT_MS 3000

/* ------------------------------------------------------------------ helpers */

static uint32_t now(kbd_core_t *c)
{
    return c->p->now_ms(c->p->ctx);
}

static bool addr_eq(const kbd_addr_t *a, const kbd_addr_t *b)
{
    return a->type == b->type && memcmp(a->val, b->val, 6) == 0;
}

static kbd_profile_t *active(kbd_core_t *c)
{
    return &c->st.profiles[c->st.active];
}

static bool connected(const kbd_core_t *c)
{
    return c->conn != KBD_CONN_NONE;
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static size_t put_str8(uint8_t *p, const char *s, size_t max)
{
    size_t n = strlen(s);
    if (n > max) {
        n = max;
    }
    p[0] = (uint8_t)n;
    memcpy(p + 1, s, n);
    return n + 1;
}

static void send_frame(kbd_core_t *c, uint8_t type, uint8_t seq, const uint8_t *pl, size_t len)
{
    uint8_t wire[KBD_MAX_WIRE];
    size_t n = kbd_frame_encode(type, seq, pl, len, wire);
    if (n) {
        c->p->write(c->p->ctx, wire, n);
    }
}

static void emit(kbd_core_t *c, uint8_t type, const uint8_t *pl, size_t len)
{
    send_frame(c, type, c->evt_seq++, pl, len);
}

static void respond(kbd_core_t *c, uint8_t req, uint8_t seq, uint8_t status, const uint8_t *data,
                    size_t len)
{
    if (seq == 0 && status == KBD_ST_OK) {
        return;
    }
    uint8_t pl[KBD_MAX_PAYLOAD];
    pl[0] = status;
    if (len > KBD_MAX_PAYLOAD - 1) {
        len = KBD_MAX_PAYLOAD - 1;
    }
    if (len) {
        memcpy(pl + 1, data, len);
    }
    send_frame(c, (uint8_t)(req | KBD_RESP_FLAG), seq, pl, len + 1);
}

void kbd_core_vlog(kbd_core_t *c, int level, const char *fmt, va_list ap)
{
    char text[KBD_MAX_PAYLOAD - 1];
    vsnprintf(text, sizeof(text), fmt, ap);
    if (c->p->log) {
        c->p->log(c->p->ctx, level, text);
    }
    kbd_core_log_forward(c, level, text);
}

void kbd_core_log(kbd_core_t *c, int level, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    kbd_core_vlog(c, level, fmt, ap);
    va_end(ap);
}

void kbd_core_log_forward(kbd_core_t *c, int level, const char *text)
{
    if (level <= KBD_LOG_NONE || level > c->st.cfg.log_level) {
        return;
    }
    uint8_t pl[KBD_MAX_PAYLOAD];
    size_t n = strlen(text);
    if (n > KBD_MAX_PAYLOAD - 1) {
        n = KBD_MAX_PAYLOAD - 1;
    }
    pl[0] = (uint8_t)level;
    memcpy(pl + 1, text, n);
    emit(c, KBD_EVT_LOG, pl, n + 1);
}

#define LOGE(...) kbd_core_log(c, KBD_LOG_ERROR, __VA_ARGS__)
#define LOGW(...) kbd_core_log(c, KBD_LOG_WARN, __VA_ARGS__)
#define LOGI(...) kbd_core_log(c, KBD_LOG_INFO, __VA_ARGS__)
#define LOGD(...) kbd_core_log(c, KBD_LOG_DEBUG, __VA_ARGS__)

static const char *link_name(kbd_link_t l)
{
    static const char *const n[] = {"IDLE",    "ADVERTISING", "PAIRING",  "CONNECTED",
                                     "SECURED", "READY",       "SWITCHING"};
    return (unsigned)l < sizeof(n) / sizeof(n[0]) ? n[l] : "?";
}

/* ------------------------------------------------------------------ identity */

void kbd_ident_derive(const uint8_t base_mac[6], uint8_t idx, uint16_t gen, kbd_addr_t *out)
{
    /* FNV-1a 64 over (mac, "bk", idx, gen). Stable across firmware versions: do not change. */
    uint8_t in[11];
    memcpy(in, base_mac, 6);
    in[6] = 'b';
    in[7] = 'k';
    in[8] = idx;
    in[9] = (uint8_t)gen;
    in[10] = (uint8_t)(gen >> 8);
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < sizeof(in); i++) {
        h ^= in[i];
        h *= 0x100000001b3ull;
    }
    for (int i = 0; i < 6; i++) {
        out->val[i] = (uint8_t)(h >> (8 * i));
    }
    out->val[5] |= 0xC0; /* static random: two MSBs set */
    /* Random part must not be all ones or all zeros. */
    bool ones = out->val[5] == 0xFF, zeros = out->val[5] == 0xC0;
    for (int i = 0; i < 5; i++) {
        ones = ones && out->val[i] == 0xFF;
        zeros = zeros && out->val[i] == 0x00;
    }
    if (ones || zeros) {
        out->val[0] ^= 0x01;
    }
    out->type = 1;
}

void kbd_profile_color(uint8_t idx, uint8_t *r, uint8_t *g, uint8_t *b)
{
    static const uint8_t col[KBD_PROFILE_COUNT][3] = {
        /* pure primaries stay distinguishable at very low brightness */
        {0, 0, 255},   /* 1: blue    */
        {0, 255, 0},   /* 2: green   */
        {255, 0, 255}, /* 3: magenta */
    };
    idx %= KBD_PROFILE_COUNT;
    *r = col[idx][0];
    *g = col[idx][1];
    *b = col[idx][2];
}

/* ------------------------------------------------------------------ state */

void kbd_persist_defaults(kbd_persist_t *st)
{
    memset(st, 0, sizeof(*st));
    st->magic = KBD_PERSIST_MAGIC;
    st->version = KBD_PERSIST_VERSION;
    snprintf(st->cfg.name, sizeof(st->cfg.name), "HIDWarp");
    st->cfg.pair_method = KBD_PAIR_METHOD_PASSKEY;
    st->cfg.keepalive_ms = 2000;
    st->cfg.log_level = KBD_LOG_INFO;
    st->cfg.led_level = 24;
}

static bool persist_valid(const kbd_persist_t *st)
{
    return st && st->magic == KBD_PERSIST_MAGIC && st->version == KBD_PERSIST_VERSION &&
           st->active < KBD_PROFILE_COUNT && memchr(st->cfg.name, 0, sizeof(st->cfg.name));
}

static void set_error(kbd_core_t *c, uint8_t code, bool on);

static bool save(kbd_core_t *c)
{
    bool ok = c->p->save(c->p->ctx, &c->st);
    if (!ok) {
        LOGE("persist: save failed");
    }
    set_error(c, KBD_ERR_STORAGE, !ok);
    return ok;
}

static void own_addr(kbd_core_t *c, uint8_t idx, kbd_addr_t *out)
{
    kbd_ident_derive(c->base_mac, idx, c->st.profiles[idx].gen, out);
}

static size_t profile_record(kbd_core_t *c, uint8_t idx, uint8_t *p)
{
    const kbd_profile_t *pr = &c->st.profiles[idx];
    kbd_addr_t own;
    own_addr(c, idx, &own);
    size_t n = 0;
    p[n++] = idx;
    p[n++] = (uint8_t)((pr->bonded ? KBD_PROFILE_F_BONDED : 0) |
                       (idx == c->st.active ? KBD_PROFILE_F_ACTIVE : 0));
    memcpy(p + n, own.val, 6);
    n += 6;
    p[n++] = pr->bonded ? pr->peer.type : 0;
    if (pr->bonded) {
        memcpy(p + n, pr->peer.val, 6);
    } else {
        memset(p + n, 0, 6);
    }
    n += 6;
    n += put_str8(p + n, pr->label, KBD_LABEL_MAX);
    return n;
}

static void emit_profile(kbd_core_t *c, uint8_t idx)
{
    uint8_t pl[64];
    emit(c, KBD_EVT_PROFILE, pl, profile_record(c, idx, pl));
}

static void update_led(kbd_core_t *c)
{
    kbd_led_t l = {0};
    uint8_t r, g, b;
    kbd_profile_color(c->st.active, &r, &g, &b);
    unsigned lvl = c->st.cfg.led_level;
    bool pulse = false; /* pairing: alternate the profile colour between bright and dim */
    switch (c->link) {
    case KBD_LINK_IDLE:
        lvl /= 2;
        l.mode = KBD_LED_BLINK_RARE;
        break;
    case KBD_LINK_ADVERTISING:
        l.mode = KBD_LED_BLINK_SLOW;
        break;
    case KBD_LINK_PAIRING:
        l.mode = KBD_LED_BLINK_FAST;
        pulse = true;
        break;
    case KBD_LINK_CONNECTED:
    case KBD_LINK_SECURED:
        l.mode = c->pairing ? KBD_LED_BLINK_FAST : KBD_LED_SOLID;
        pulse = c->pairing;
        lvl /= 2;
        break;
    case KBD_LINK_READY:
        l.mode = KBD_LED_SOLID;
        break;
    case KBD_LINK_SWITCHING:
        l.mode = KBD_LED_OFF;
        break;
    }
    if (lvl == 0 && c->st.cfg.led_level) {
        lvl = 1;
    }
    if (c->st.cfg.led_level == 0) {
        l.mode = KBD_LED_OFF;
    }
    if (l.mode != KBD_LED_OFF) {
        l.r = (uint8_t)(r * lvl / 255);
        l.g = (uint8_t)(g * lvl / 255);
        l.b = (uint8_t)(b * lvl / 255);
        if (pulse) {
            unsigned dim = lvl / 4; /* same colour at a quarter of the brightness */
            if (dim == 0) {
                dim = 1;
            }
            l.r2 = (uint8_t)(r * dim / 255);
            l.g2 = (uint8_t)(g * dim / 255);
            l.b2 = (uint8_t)(b * dim / 255);
        }
    }
    if (c->errors && c->st.cfg.led_level) {
        l.alert = c->st.cfg.led_level;
    }
    if (!c->led_valid || memcmp(&l, &c->led, sizeof(l)) != 0) {
        c->led = l;
        c->led_valid = true;
        c->p->led(c->p->ctx, &l);
    }
}

static const char *error_name(uint8_t code)
{
    switch (code) {
    case KBD_ERR_BLE: return "BLE";
    case KBD_ERR_STORAGE: return "storage";
    default: return "?";
    }
}

static void emit_error(kbd_core_t *c, uint8_t code, bool on)
{
    uint8_t pl[2] = {code, on};
    emit(c, KBD_EVT_ERROR, pl, sizeof(pl));
}

/* Raises or clears an error. Each error is cleared only by a later success of the same
 * operation, and is shown as the red alert overlay while it is active. */
static void set_error(kbd_core_t *c, uint8_t code, bool on)
{
    uint8_t bit = (uint8_t)(1u << code);
    if (((c->errors & bit) != 0) == on) {
        return;
    }
    c->errors = on ? (uint8_t)(c->errors | bit) : (uint8_t)(c->errors & ~bit);
    if (on) {
        LOGE("error: %s", error_name(code));
    } else {
        LOGI("error cleared: %s", error_name(code));
    }
    emit_error(c, code, on);
    update_led(c);
}

/* One-shot LED sequences, scaled to LED_LEVEL (none when the LED is off). */
static void flash(kbd_core_t *c, bool red, uint8_t count, uint16_t on_ms, uint16_t off_ms)
{
    uint8_t lvl = c->st.cfg.led_level;
    if (!c->p->led_flash || lvl == 0) {
        return;
    }
    kbd_led_flash_t f = {lvl, red ? 0 : lvl, red ? 0 : lvl, count, on_ms, off_ms};
    c->p->led_flash(c->p->ctx, &f);
}
#define FLASH_ACTIVITY(c) flash(c, false, 1, 40, 0)
#define FLASH_WATCHDOG(c) flash(c, true, 1, 300, 0)
#define FLASH_OK(c) flash(c, false, 3, 80, 120)
#define FLASH_FAIL(c) flash(c, true, 3, 150, 150)

static void set_link(kbd_core_t *c, kbd_link_t l, uint8_t reason)
{
    if (c->link == l && reason == 0) {
        update_led(c); /* the active profile (= colour) may have changed */
        return;
    }
    c->link = l;
    LOGI("link: profile %u -> %s", c->st.active + 1, link_name(l));
    uint8_t pl[10];
    pl[0] = c->st.active;
    pl[1] = (uint8_t)l;
    if (connected(c)) {
        pl[2] = c->conn_peer.type;
        memcpy(pl + 3, c->conn_peer.val, 6);
    } else {
        memset(pl + 2, 0, 7);
    }
    pl[9] = reason;
    emit(c, KBD_EVT_LINK, pl, sizeof(pl));
    update_led(c);
}

static void emit_pairing(kbd_core_t *c, uint8_t result, uint8_t reason)
{
    uint8_t pl[3] = {c->st.active, result, reason};
    emit(c, KBD_EVT_PAIRING, pl, sizeof(pl));
    if (result == KBD_PAIR_SUCCESS) {
        FLASH_OK(c);
    } else if (result == KBD_PAIR_FAILED || result == KBD_PAIR_TIMEOUT) {
        FLASH_FAIL(c);
    }
}

/* Starts/stops advertising to match the active profile when no link is up.
 * reason: disconnect reason to report with the resulting LINK event (0 = none). */
static void refresh_adv_r(kbd_core_t *c, uint8_t reason)
{
    if (connected(c)) {
        return;
    }
    kbd_addr_t own;
    own_addr(c, c->st.active, &own);
    bool ok = true;
    kbd_link_t l;
    if (c->pairing) {
        ok = c->p->adv_start(c->p->ctx, &own, true, c->st.cfg.name, c->st.cfg.pair_method);
        l = KBD_LINK_PAIRING;
    } else if (active(c)->bonded) {
        ok = c->p->adv_start(c->p->ctx, &own, false, c->st.cfg.name, c->st.cfg.pair_method);
        l = KBD_LINK_ADVERTISING;
    } else {
        c->p->adv_stop(c->p->ctx);
        l = KBD_LINK_IDLE;
    }
    set_error(c, KBD_ERR_BLE, !ok);
    set_link(c, l, reason);
}

static void refresh_adv(kbd_core_t *c)
{
    refresh_adv_r(c, 0);
}

static void clear_report(kbd_core_t *c)
{
    memset(c->report, 0, sizeof(c->report));
    c->held = false;
}

/* Sends all-released reports to the current host, if it can take them. */
static void release_all(kbd_core_t *c)
{
    if (c->link == KBD_LINK_READY) {
        static const uint8_t zero[8] = {0};
        c->p->send_keyboard(c->p->ctx, c->conn, zero);
        c->p->send_consumer(c->p->ctx, c->conn, 0);
    }
    clear_report(c);
}

/* Drops the current link (if any); advertising restarts from the disconnect event. */
static void drop_link(kbd_core_t *c)
{
    if (!connected(c)) {
        refresh_adv(c);
        return;
    }
    if (c->link == KBD_LINK_SWITCHING) {
        return; /* already waiting for the disconnect */
    }
    release_all(c);
    c->switch_started_ms = now(c);
    c->p->disconnect(c->p->ctx, c->conn);
    set_link(c, KBD_LINK_SWITCHING, 0);
}

static void close_pairing(kbd_core_t *c, uint8_t result, uint8_t reason)
{
    if (!c->pairing) {
        return;
    }
    c->pairing = false;
    c->passkey_pending = false;
    emit_pairing(c, result, reason);
}

/* Forgets the bond of profile idx and rotates its identity. Does not save. */
static void unbond(kbd_core_t *c, uint8_t idx)
{
    kbd_profile_t *pr = &c->st.profiles[idx];
    if (pr->bonded) {
        c->p->delete_bond(c->p->ctx, &pr->peer);
    }
    pr->bonded = false;
    memset(&pr->peer, 0, sizeof(pr->peer));
    pr->gen++;
    emit_profile(c, idx);
}

static void select_profile(kbd_core_t *c, uint8_t idx)
{
    if (idx == c->st.active) {
        return;
    }
    close_pairing(c, KBD_PAIR_CANCELLED, 0);
    uint8_t old = c->st.active;
    c->st.active = idx;
    save(c);
    emit_profile(c, old);
    emit_profile(c, idx);
    LOGI("profile %u selected", idx + 1);
    if (connected(c)) {
        drop_link(c);
    } else {
        c->p->adv_stop(c->p->ctx);
        refresh_adv(c);
    }
}

static void pair_start(kbd_core_t *c, uint8_t idx, uint16_t timeout_s)
{
    select_profile(c, idx);
    close_pairing(c, KBD_PAIR_CANCELLED, 0);
    bool had_bond = active(c)->bonded;
    if (had_bond) {
        unbond(c, idx);
        save(c);
    }
    c->pairing = true;
    c->passkey_pending = false;
    c->pairing_deadline_ms = now(c) + (uint32_t)timeout_s * 1000u;
    LOGI("pairing window open: profile %u, %u s", idx + 1, timeout_s);
    emit_pairing(c, KBD_PAIR_OPENED, 0);
    if (connected(c)) {
        drop_link(c); /* the old host of this profile (or a stray link) */
    } else {
        c->p->adv_stop(c->p->ctx); /* identity may have changed */
        refresh_adv(c);
    }
}

/* ------------------------------------------------------------------ requests */

static void req_status(kbd_core_t *c, uint8_t seq)
{
    uint8_t d[KBD_MAX_PAYLOAD - 1];
    size_t n = 0;
    d[n++] = c->st.active;
    d[n++] = (uint8_t)c->link;
    uint32_t left = 0;
    if (c->pairing) {
        int32_t ms = (int32_t)(c->pairing_deadline_ms - now(c));
        left = ms > 0 ? ((uint32_t)ms + 999) / 1000 : 0;
    }
    put16(d + n, (uint16_t)left);
    n += 2;
    if (connected(c)) {
        d[n++] = c->conn_peer.type;
        memcpy(d + n, c->conn_peer.val, 6);
    } else {
        d[n++] = 0;
        memset(d + n, 0, 6);
    }
    n += 6;
    d[n++] = c->proto_mode;
    d[n++] = c->leds;
    d[n++] = KBD_PROFILE_COUNT;
    for (uint8_t i = 0; i < KBD_PROFILE_COUNT; i++) {
        n += profile_record(c, i, d + n);
    }
    respond(c, KBD_REQ_STATUS, seq, KBD_ST_OK, d, n);
}

static void req_config_get(kbd_core_t *c, uint8_t seq, uint8_t key)
{
    uint8_t d[KBD_NAME_MAX + 3];
    size_t n = 0;
    d[n++] = key;
    const kbd_config_t *cfg = &c->st.cfg;
    switch (key) {
    case KBD_CFG_NAME:
        n += put_str8(d + n, cfg->name, KBD_NAME_MAX);
        break;
    case KBD_CFG_PAIR_METHOD:
        d[n++] = cfg->pair_method;
        break;
    case KBD_CFG_KEEPALIVE_MS:
        put16(d + n, cfg->keepalive_ms);
        n += 2;
        break;
    case KBD_CFG_LOG_LEVEL:
        d[n++] = cfg->log_level;
        break;
    case KBD_CFG_LED_LEVEL:
        d[n++] = cfg->led_level;
        break;
    default:
        respond(c, KBD_REQ_CONFIG_GET, seq, KBD_ST_BAD_ARG, NULL, 0);
        return;
    }
    respond(c, KBD_REQ_CONFIG_GET, seq, KBD_ST_OK, d, n);
}

static uint8_t req_config_set(kbd_core_t *c, const uint8_t *pl, size_t len)
{
    if (len < 2) {
        return KBD_ST_BAD_LEN;
    }
    kbd_config_t *cfg = &c->st.cfg;
    const uint8_t *v = pl + 1;
    size_t vn = len - 1;
    bool readv = false, led = false;
    switch (pl[0]) {
    case KBD_CFG_NAME:
        if (vn < 1 || v[0] + 1u != vn) {
            return KBD_ST_BAD_LEN;
        }
        if (v[0] == 0 || v[0] > KBD_NAME_MAX || memchr(v + 1, 0, v[0])) {
            return KBD_ST_BAD_ARG;
        }
        memcpy(cfg->name, v + 1, v[0]);
        cfg->name[v[0]] = 0;
        readv = true;
        break;
    case KBD_CFG_PAIR_METHOD:
        if (vn != 1) {
            return KBD_ST_BAD_LEN;
        }
        if (v[0] > KBD_PAIR_METHOD_JUST_WORKS) {
            return KBD_ST_BAD_ARG;
        }
        cfg->pair_method = v[0];
        readv = true;
        break;
    case KBD_CFG_KEEPALIVE_MS:
        if (vn != 2) {
            return KBD_ST_BAD_LEN;
        }
        cfg->keepalive_ms = (uint16_t)(v[0] | (v[1] << 8));
        break;
    case KBD_CFG_LOG_LEVEL:
        if (vn != 1) {
            return KBD_ST_BAD_LEN;
        }
        if (v[0] > KBD_LOG_DEBUG) {
            return KBD_ST_BAD_ARG;
        }
        cfg->log_level = v[0];
        break;
    case KBD_CFG_LED_LEVEL:
        if (vn != 1) {
            return KBD_ST_BAD_LEN;
        }
        cfg->led_level = v[0];
        led = true;
        break;
    default:
        return KBD_ST_BAD_ARG;
    }
    if (!save(c)) {
        return KBD_ST_STORAGE;
    }
    if (led) {
        update_led(c);
    }
    if (readv && !connected(c)) {
        refresh_adv(c); /* restart advertising with new name / pairing method */
    }
    return KBD_ST_OK;
}

static void dispatch(kbd_core_t *c, uint8_t type, uint8_t seq, const uint8_t *pl, size_t len)
{
    uint8_t st = KBD_ST_OK;
#define NEED_LEN(n)            \
    if (len != (n)) {          \
        st = KBD_ST_BAD_LEN;   \
        break;                 \
    }

    switch (type) {
    case KBD_REQ_HELLO: {
        uint8_t d[3 + 1 + 32 + 1 + KBD_NAME_MAX];
        size_t n = 0;
        d[n++] = KBD_PROTO_MAJOR;
        d[n++] = KBD_PROTO_MINOR;
        d[n++] = KBD_PROFILE_COUNT;
        n += put_str8(d + n, c->fw_version, 32);
        n += put_str8(d + n, c->st.cfg.name, KBD_NAME_MAX);
        if (len >= 2) {
            LOGD("hello from host proto %u.%u", pl[0], pl[1]);
        }
        respond(c, type, seq, KBD_ST_OK, d, n);
        /* a PC that connects late still learns about errors raised before it */
        for (uint8_t code = 0; code < 8; code++) {
            if (c->errors & (1u << code)) {
                emit_error(c, code, true);
            }
        }
        return;
    }
    case KBD_REQ_PING:
        respond(c, type, seq, KBD_ST_OK, pl, len);
        return;
    case KBD_REQ_STATUS:
        req_status(c, seq);
        return;
    case KBD_REQ_KEYBOARD:
        NEED_LEN(8);
        if (c->link != KBD_LINK_READY) {
            st = KBD_ST_NOT_READY;
            break;
        }
        st = (uint8_t)c->p->send_keyboard(c->p->ctx, c->conn, pl);
        if (st == KBD_ST_OK) {
            memcpy(c->report, pl, 8);
            c->held = false;
            for (int i = 0; i < 8; i++) {
                c->held = c->held || (i != 1 && pl[i] != 0);
            }
            if (c->held) {
                FLASH_ACTIVITY(c);
            }
        }
        break;
    case KBD_REQ_CONSUMER:
        NEED_LEN(2);
        if (c->link != KBD_LINK_READY) {
            st = KBD_ST_NOT_READY;
            break;
        }
        st = (uint8_t)c->p->send_consumer(c->p->ctx, c->conn, (uint16_t)(pl[0] | (pl[1] << 8)));
        break;
    case KBD_REQ_RELEASE_ALL:
        release_all(c);
        break;
    case KBD_REQ_SELECT:
        NEED_LEN(1);
        if (pl[0] >= KBD_PROFILE_COUNT) {
            st = KBD_ST_BAD_ARG;
            break;
        }
        select_profile(c, pl[0]);
        break;
    case KBD_REQ_PAIR_START: {
        NEED_LEN(3);
        uint16_t t = (uint16_t)(pl[1] | (pl[2] << 8));
        if (pl[0] >= KBD_PROFILE_COUNT) {
            st = KBD_ST_BAD_ARG;
            break;
        }
        pair_start(c, pl[0], t ? t : KBD_PAIR_TIMEOUT_DEFAULT_S);
        break;
    }
    case KBD_REQ_PAIR_CANCEL:
        if (!c->pairing) {
            st = KBD_ST_BAD_STATE;
            break;
        }
        close_pairing(c, KBD_PAIR_CANCELLED, 0);
        if (connected(c) && !active(c)->bonded) {
            drop_link(c);
        } else {
            refresh_adv(c);
        }
        break;
    case KBD_REQ_PASSKEY: {
        NEED_LEN(5);
        if (!c->passkey_pending || !connected(c)) {
            st = KBD_ST_BAD_STATE;
            break;
        }
        uint32_t pk = (uint32_t)pl[1] | ((uint32_t)pl[2] << 8) | ((uint32_t)pl[3] << 16) |
                      ((uint32_t)pl[4] << 24);
        if (pk > 999999) {
            st = KBD_ST_BAD_ARG;
            break;
        }
        c->passkey_pending = false;
        c->p->passkey_reply(c->p->ctx, c->conn, pl[0] != 0, pk);
        break;
    }
    case KBD_REQ_UNPAIR: {
        NEED_LEN(1);
        uint8_t idx = pl[0];
        if (idx != 0xFF && idx >= KBD_PROFILE_COUNT) {
            st = KBD_ST_BAD_ARG;
            break;
        }
        bool hit_active = idx == 0xFF || idx == c->st.active;
        if (hit_active) {
            close_pairing(c, KBD_PAIR_CANCELLED, 0);
        }
        for (uint8_t i = 0; i < KBD_PROFILE_COUNT; i++) {
            if (idx == 0xFF || i == idx) {
                unbond(c, i);
            }
        }
        if (!save(c)) {
            st = KBD_ST_STORAGE;
        }
        LOGI("unpaired %s", idx == 0xFF ? "all profiles" : "profile");
        if (hit_active) {
            if (connected(c)) {
                drop_link(c);
            } else {
                c->p->adv_stop(c->p->ctx);
                refresh_adv(c);
            }
        }
        break;
    }
    case KBD_REQ_SET_LABEL:
        if (len < 2 || pl[1] + 2u != len) {
            st = KBD_ST_BAD_LEN;
            break;
        }
        if (pl[0] >= KBD_PROFILE_COUNT || pl[1] > KBD_LABEL_MAX || memchr(pl + 2, 0, pl[1])) {
            st = KBD_ST_BAD_ARG;
            break;
        }
        memcpy(c->st.profiles[pl[0]].label, pl + 2, pl[1]);
        c->st.profiles[pl[0]].label[pl[1]] = 0;
        st = save(c) ? KBD_ST_OK : KBD_ST_STORAGE;
        emit_profile(c, pl[0]);
        break;
    case KBD_REQ_DISCONNECT:
        if (!connected(c)) {
            st = KBD_ST_BAD_STATE;
            break;
        }
        release_all(c);
        c->p->disconnect(c->p->ctx, c->conn);
        break;
    case KBD_REQ_CONFIG_GET:
        if (len != 1) {
            respond(c, type, seq, KBD_ST_BAD_LEN, NULL, 0);
        } else {
            req_config_get(c, seq, pl[0]);
        }
        return;
    case KBD_REQ_CONFIG_SET:
        st = req_config_set(c, pl, len);
        break;
    case KBD_REQ_REBOOT:
        release_all(c);
        respond(c, type, seq, KBD_ST_OK, NULL, 0);
        c->p->reboot(c->p->ctx);
        return;
    default:
        st = KBD_ST_UNKNOWN_CMD;
        break;
    }
#undef NEED_LEN
    respond(c, type, seq, st, NULL, 0);
}

static void on_frame(void *ctx, uint8_t type, uint8_t seq, const uint8_t *pl, size_t len)
{
    kbd_core_t *c = ctx;
    c->last_rx_ms = now(c);
    if (type >= 0x01 && type <= 0x3F) {
        dispatch(c, type, seq, pl, len);
    }
    /* responses/events echoed back to us are ignored */
}

/* ------------------------------------------------------------------ public */

void kbd_core_init(kbd_core_t *c, const kbd_platform_t *p, const kbd_persist_t *stored,
                   const uint8_t base_mac[6], const char *fw_version, uint8_t reset_reason)
{
    memset(c, 0, sizeof(*c));
    c->p = p;
    kbd_deframer_init(&c->rx);
    memcpy(c->base_mac, base_mac, 6);
    c->fw_version = fw_version;
    c->conn = KBD_CONN_NONE;
    c->proto_mode = 1;
    c->link = KBD_LINK_IDLE;
    bool fresh = !persist_valid(stored);
    if (fresh) {
        kbd_persist_defaults(&c->st);
    } else {
        c->st = *stored;
    }
    c->last_rx_ms = now(c);

    uint8_t pl[2 + 32];
    pl[0] = reset_reason;
    size_t n = 1 + put_str8(pl + 1, fw_version, 32);
    emit(c, KBD_EVT_BOOT, pl, n);
    LOGI("HIDWarp %s, profile %u active%s", fw_version, c->st.active + 1,
         fresh ? " (factory defaults)" : "");
    if (fresh) {
        save(c);
    }
    update_led(c);
    refresh_adv(c);
}

void kbd_core_rx(kbd_core_t *c, const uint8_t *data, size_t len)
{
    kbd_deframer_feed(&c->rx, data, len, on_frame, c);
}

void kbd_core_tick(kbd_core_t *c)
{
    uint32_t t = now(c);
    if (c->pairing && (int32_t)(t - c->pairing_deadline_ms) >= 0) {
        LOGI("pairing window timed out");
        close_pairing(c, KBD_PAIR_TIMEOUT, 0);
        if (connected(c) && !active(c)->bonded) {
            drop_link(c);
        } else {
            refresh_adv(c);
        }
    }
    if (c->held && c->st.cfg.keepalive_ms &&
        (uint32_t)(t - c->last_rx_ms) >= c->st.cfg.keepalive_ms) {
        LOGW("keepalive expired: releasing keys");
        release_all(c);
        emit(c, KBD_EVT_WATCHDOG, NULL, 0);
        FLASH_WATCHDOG(c);
    }
    if (c->link == KBD_LINK_SWITCHING && connected(c) &&
        (uint32_t)(t - c->switch_started_ms) >= SWITCH_TIMEOUT_MS) {
        LOGW("disconnect timed out; forgetting link");
        kbd_core_ble_disconnected(c, c->conn, 0);
    }
}

void kbd_core_ble_connected(kbd_core_t *c, uint16_t conn, const kbd_addr_t *peer)
{
    if (connected(c) && conn != c->conn) {
        LOGW("second connection %u rejected", conn);
        c->p->disconnect(c->p->ctx, conn);
        return;
    }
    c->conn = conn;
    c->conn_peer = *peer;
    c->secured = c->subscribed = false;
    c->proto_mode = 1;
    c->leds = 0;
    c->passkey_pending = false;
    clear_report(c);
    set_error(c, KBD_ERR_BLE, false); /* a host connected, so the radio works */
    set_link(c, KBD_LINK_CONNECTED, 0);
}

void kbd_core_ble_disconnected(kbd_core_t *c, uint16_t conn, uint8_t reason)
{
    if (conn != c->conn) {
        return;
    }
    c->conn = KBD_CONN_NONE;
    c->secured = c->subscribed = false;
    c->passkey_pending = false;
    clear_report(c);
    memset(&c->conn_peer, 0, sizeof(c->conn_peer));
    LOGI("disconnected (reason 0x%02x)", reason);
    refresh_adv_r(c, reason);
}

void kbd_core_ble_adv_ended(kbd_core_t *c)
{
    if (!connected(c)) {
        refresh_adv(c);
    }
}

void kbd_core_ble_encrypted(kbd_core_t *c, uint16_t conn, bool ok, uint8_t err,
                            const kbd_addr_t *peer_id)
{
    if (conn != c->conn || c->link == KBD_LINK_SWITCHING) {
        return;
    }
    if (!ok) {
        LOGW("encryption failed (err 0x%02x)", err);
        if (c->pairing) {
            emit_pairing(c, KBD_PAIR_FAILED, err); /* window stays open for a retry */
        }
        c->p->disconnect(c->p->ctx, conn);
        return;
    }
    kbd_profile_t *pr = active(c);
    c->conn_peer = *peer_id;
    if (pr->bonded && addr_eq(&pr->peer, peer_id)) {
        c->secured = true;
    } else if (c->pairing) {
        /* New bond for the active profile. A host bonded on another profile has just had
         * its bond overwritten in the store (keyed by peer address): move it here. */
        for (uint8_t i = 0; i < KBD_PROFILE_COUNT; i++) {
            kbd_profile_t *o = &c->st.profiles[i];
            if (i != c->st.active && o->bonded && addr_eq(&o->peer, peer_id)) {
                LOGW("host was bonded on profile %u; moved to profile %u", i + 1,
                     c->st.active + 1);
                o->bonded = false;
                memset(&o->peer, 0, sizeof(o->peer));
                o->gen++;
                emit_profile(c, i);
            }
        }
        pr->bonded = true;
        pr->peer = *peer_id;
        c->secured = true;
        save(c);
        emit_profile(c, c->st.active);
        LOGI("paired profile %u", c->st.active + 1);
        close_pairing(c, KBD_PAIR_SUCCESS, 0);
    } else {
        bool known = false;
        for (uint8_t i = 0; i < KBD_PROFILE_COUNT; i++) {
            known = known || (c->st.profiles[i].bonded && addr_eq(&c->st.profiles[i].peer, peer_id));
        }
        LOGW("rejecting host not bonded to profile %u", c->st.active + 1);
        if (!known) {
            c->p->delete_bond(c->p->ctx, peer_id);
        }
        c->p->disconnect(c->p->ctx, conn);
        return;
    }
    set_link(c, c->subscribed ? KBD_LINK_READY : KBD_LINK_SECURED, 0);
}

void kbd_core_ble_subscribed(kbd_core_t *c, uint16_t conn, bool enabled)
{
    if (conn != c->conn) {
        return;
    }
    c->subscribed = enabled;
    /* While dropping a link, the stack reports CCCD teardown for the old host; it must
     * not revive the link state (keys would go to the previous profile's host). */
    if (c->secured && c->link != KBD_LINK_SWITCHING) {
        set_link(c, enabled ? KBD_LINK_READY : KBD_LINK_SECURED, 0);
    }
}

void kbd_core_ble_passkey_request(kbd_core_t *c, uint16_t conn)
{
    if (conn != c->conn || !c->pairing) {
        LOGW("passkey request outside pairing window: rejected");
        c->p->passkey_reply(c->p->ctx, conn, false, 0);
        return;
    }
    c->passkey_pending = true;
    uint8_t pl[1] = {c->st.active};
    emit(c, KBD_EVT_PASSKEY_REQUEST, pl, 1);
    LOGI("host requests passkey: enter the code shown on the host");
}

void kbd_core_ble_leds(kbd_core_t *c, uint16_t conn, uint8_t leds)
{
    if (conn != c->conn) {
        return;
    }
    c->leds = leds;
    uint8_t pl[2] = {c->st.active, leds};
    emit(c, KBD_EVT_LEDS, pl, 2);
}

void kbd_core_ble_proto_mode(kbd_core_t *c, uint16_t conn, uint8_t mode)
{
    if (conn == c->conn) {
        c->proto_mode = mode;
        LOGD("host set %s protocol", mode ? "report" : "boot");
    }
}

void kbd_core_ble_reset(kbd_core_t *c, uint8_t reason)
{
    LOGW("BLE stack reset (reason %u)", reason);
    FLASH_FAIL(c);
    /* cleared once advertising is restored after the resync, or a host connects */
    set_error(c, KBD_ERR_BLE, true);
}

bool kbd_core_pairing_allowed(const kbd_core_t *c, uint16_t conn)
{
    return c->pairing && conn == c->conn;
}

void kbd_core_button(kbd_core_t *c, kbd_button_t b)
{
    switch (b) {
    case KBD_BUTTON_SHORT:
        select_profile(c, (uint8_t)((c->st.active + 1) % KBD_PROFILE_COUNT));
        break;
    case KBD_BUTTON_LONG:
        pair_start(c, c->st.active, KBD_PAIR_TIMEOUT_DEFAULT_S);
        break;
    }
}
