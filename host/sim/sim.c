/* HIDWarp device simulator: runs the real firmware core on Linux behind a pseudo-terminal,
 * so the CLI can talk to it exactly like to the ESP32's USB serial port.
 *
 *   hidwarp_sim [--state FILE] [--auto-host] [--quiet]
 *
 * Prints "PTY /dev/pts/N" first; every platform action is printed as one line on stdout
 * (ADV_START, KBD, CONSUMER, DISCONNECT, PASSKEY, DELBOND, SAVE, LED, FLASH, LOG...).
 * Fake BLE host events are read from stdin, one command per line:
 *   connect <conn> <addr>        e.g. connect 1 11:22:33:44:55:66   (public address)
 *   encrypt <conn> <addr> [fail <err>]
 *   subscribe <conn> <0|1>
 *   passkey <conn>               host asks for a passkey
 *   leds <conn> <bits>
 *   disconnect <conn> <reason>
 *   button short|long
 *   reboot
 *   advfail <0|1>                make advertising starts fail (error injection)
 *   bt-reset [reason]            BLE stack reset; the stack "resyncs" right away
 * --auto-host adds a scripted host (11:22:33:44:55:66) that pairs whenever the device is
 * discoverable (using the passkey the CLI sends) and reconnects to the identity it bonded.
 * With --state, the fake host's bond is kept in FILE.host so it also survives restarts.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "kbd/core.h"

static kbd_core_t core;
static int pty_master = -1;
static const char *state_path;
static bool quiet;

static void out(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

static const char *fmt_addr(const kbd_addr_t *a)
{
    static char buf[4][24];
    static int i;
    char *b = buf[i++ % 4];
    snprintf(b, 24, "%02X:%02X:%02X:%02X:%02X:%02X", a->val[5], a->val[4], a->val[3], a->val[2],
             a->val[1], a->val[0]);
    return b;
}

static bool parse_addr(const char *s, uint8_t type, kbd_addr_t *a)
{
    unsigned v[6];
    if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[5], &v[4], &v[3], &v[2], &v[1], &v[0]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        a->val[i] = (uint8_t)v[i];
    }
    a->type = type;
    return true;
}

static uint32_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

/* ------------------------------------------------------------------ deferred events */

typedef enum {
    EV_CONNECT,
    EV_ENCRYPT,
    EV_ENCRYPT_FAIL,
    EV_SUBSCRIBE,
    EV_PASSKEY_REQ,
    EV_DISCONNECTED,
} ev_kind_t;

typedef struct {
    bool used;
    uint32_t at;
    ev_kind_t kind;
    uint16_t conn;
    kbd_addr_t addr;
    uint8_t arg;
} ev_t;

static ev_t evq[32];

static void defer(uint32_t delay, ev_kind_t k, uint16_t conn, const kbd_addr_t *a, uint8_t arg)
{
    for (size_t i = 0; i < sizeof(evq) / sizeof(evq[0]); i++) {
        if (!evq[i].used) {
            evq[i] = (ev_t){true, now_ms() + delay, k, conn, {0}, arg};
            if (a) {
                evq[i].addr = *a;
            }
            return;
        }
    }
}

/* ------------------------------------------------------------------ auto host */

static bool auto_host;
static const kbd_addr_t HOST = {0, {0x66, 0x55, 0x44, 0x33, 0x22, 0x11}};
static bool host_bonded;
static kbd_addr_t host_bonded_to; /* device identity the host remembers */
static kbd_addr_t adv_addr;
static bool adv_on;
static uint16_t next_conn = 1;
static uint16_t cur_conn = KBD_CONN_NONE;

/* The fake host's own bond memory survives simulator restarts (like a real PC would). */
static void host_mem_path(char *out, size_t n)
{
    snprintf(out, n, "%s.host", state_path);
}

static void host_save(void)
{
    if (!state_path) {
        return;
    }
    char path[512];
    host_mem_path(path, sizeof(path));
    FILE *f = fopen(path, "wb");
    if (f) {
        fwrite(&host_bonded_to, sizeof(host_bonded_to), 1, f);
        fclose(f);
    }
}

static void host_load(void)
{
    if (!state_path) {
        return;
    }
    char path[512];
    host_mem_path(path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (f) {
        host_bonded = fread(&host_bonded_to, sizeof(host_bonded_to), 1, f) == 1;
        fclose(f);
    }
}

static void auto_on_adv(bool disc, uint8_t method)
{
    if (!auto_host || cur_conn != KBD_CONN_NONE) {
        return;
    }
    if (disc) {
        uint16_t c = next_conn++;
        defer(50, EV_CONNECT, c, &HOST, 0);
        if (method == KBD_PAIR_METHOD_PASSKEY) {
            defer(100, EV_PASSKEY_REQ, c, NULL, 0);
        } else {
            defer(100, EV_ENCRYPT, c, &HOST, 1 /* new bond */);
            defer(150, EV_SUBSCRIBE, c, NULL, 1);
        }
    } else if (host_bonded && memcmp(&host_bonded_to, &adv_addr, sizeof(adv_addr)) == 0) {
        uint16_t c = next_conn++;
        defer(50, EV_CONNECT, c, &HOST, 0);
        defer(100, EV_ENCRYPT, c, &HOST, 0);
        defer(150, EV_SUBSCRIBE, c, NULL, 1);
    }
}

/* ------------------------------------------------------------------ platform */

static void p_write(void *ctx, const uint8_t *d, size_t n)
{
    while (n) {
        ssize_t w = write(pty_master, d, n);
        if (w < 0) {
            if (errno == EAGAIN || errno == EINTR) {
                usleep(1000);
                continue;
            }
            return;
        }
        d += w;
        n -= (size_t)w;
    }
}
static uint32_t p_now(void *ctx) { return now_ms(); }
static bool adv_fail;

static bool p_adv_start(void *ctx, const kbd_addr_t *own, bool disc, const char *name, uint8_t m)
{
    if (adv_fail) {
        adv_on = false;
        out("ADV_START failed");
        return false;
    }
    adv_on = true;
    adv_addr = *own;
    out("ADV_START addr=%s disc=%d name=%s method=%u", fmt_addr(own), disc, name, m);
    auto_on_adv(disc, m);
    return true;
}
static void p_adv_stop(void *ctx)
{
    if (adv_on) {
        out("ADV_STOP");
    }
    adv_on = false;
}
static void p_disconnect(void *ctx, uint16_t conn)
{
    out("DISCONNECT conn=%u", conn);
    defer(20, EV_DISCONNECTED, conn, NULL, 0x16); /* local host terminated */
}
static int p_send_kbd(void *ctx, uint16_t conn, const uint8_t r[8])
{
    out("KBD conn=%u %02x%02x%02x%02x%02x%02x%02x%02x", conn, r[0], r[1], r[2], r[3], r[4], r[5],
        r[6], r[7]);
    return KBD_ST_OK;
}
static int p_send_consumer(void *ctx, uint16_t conn, uint16_t u)
{
    out("CONSUMER conn=%u usage=%04x", conn, u);
    return KBD_ST_OK;
}
static void p_pk(void *ctx, uint16_t conn, bool accept, uint32_t pk)
{
    out("PASSKEY conn=%u accept=%d pk=%06u", conn, accept, pk);
    if (auto_host && conn == cur_conn) {
        if (accept) {
            defer(50, EV_ENCRYPT, conn, &HOST, 1);
            defer(100, EV_SUBSCRIBE, conn, NULL, 1);
        } else {
            defer(50, EV_ENCRYPT_FAIL, conn, &HOST, 0x01 /* passkey entry failed */);
        }
    }
}
static void p_del(void *ctx, const kbd_addr_t *a)
{
    out("DELBOND %s", fmt_addr(a));
    if (memcmp(a, &HOST, sizeof(HOST)) == 0) {
        /* device forgot us; a real host would keep a stale bond, we just stop reconnecting
         * to an identity that no longer exists (identity rotates on unpair) */
    }
}
static bool p_save(void *ctx, const kbd_persist_t *p)
{
    out("SAVE");
    if (state_path) {
        FILE *f = fopen(state_path, "wb");
        if (!f) {
            return false;
        }
        bool ok = fwrite(p, sizeof(*p), 1, f) == 1;
        fclose(f);
        return ok;
    }
    return true;
}
static void p_led(void *ctx, const kbd_led_t *l)
{
    static const char *const m[] = {"off", "solid", "blink_slow", "blink_fast", "blink_rare"};
    const char *mode = (unsigned)l->mode < sizeof(m) / sizeof(m[0]) ? m[l->mode] : "?";
    out("LED %u %u %u %s alt=%u,%u,%u alert=%u", l->r, l->g, l->b, mode, l->r2, l->g2, l->b2,
        l->alert);
}
static void p_flash(void *ctx, const kbd_led_flash_t *f)
{
    if (!quiet) {
        out("FLASH %u %u %u x%u %u/%u ms", f->r, f->g, f->b, f->count, f->on_ms, f->off_ms);
    }
}
static void p_log(void *ctx, int level, const char *text)
{
    if (!quiet) {
        out("LOG %d %s", level, text);
    }
}
static void boot(uint8_t reason);
static bool reboot_pending;
static void p_reboot(void *ctx)
{
    out("REBOOT");
    reboot_pending = true;
}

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
    .log = p_log,
    .reboot = p_reboot,
};

static void boot(uint8_t reason)
{
    static const uint8_t mac[6] = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06};
    kbd_persist_t st, *stp = NULL;
    if (state_path) {
        FILE *f = fopen(state_path, "rb");
        if (f) {
            if (fread(&st, sizeof(st), 1, f) == 1) {
                stp = &st;
            }
            fclose(f);
        }
    }
    memset(evq, 0, sizeof(evq));
    cur_conn = KBD_CONN_NONE;
    adv_on = false;
    kbd_core_init(&core, &PLAT, stp, mac, "sim-" HIDWARP_SIM_VERSION, reason);
}

/* ------------------------------------------------------------------ event delivery */

static void run_event(const ev_t *e)
{
    switch (e->kind) {
    case EV_CONNECT:
        if (cur_conn != KBD_CONN_NONE || !adv_on) {
            return; /* advertising stopped meanwhile */
        }
        cur_conn = e->conn;
        adv_on = false; /* legacy advertising stops on connection */
        kbd_core_ble_connected(&core, e->conn, &e->addr);
        break;
    case EV_ENCRYPT:
        if (e->conn != cur_conn) {
            return;
        }
        kbd_core_ble_encrypted(&core, e->conn, true, 0, &e->addr);
        if (e->arg && core.link >= KBD_LINK_SECURED && core.conn == e->conn) {
            host_bonded = true;
            host_bonded_to = adv_addr;
            host_save();
        }
        break;
    case EV_ENCRYPT_FAIL:
        if (e->conn == cur_conn) {
            kbd_core_ble_encrypted(&core, e->conn, false, e->arg, &e->addr);
        }
        break;
    case EV_SUBSCRIBE:
        if (e->conn == cur_conn) {
            kbd_core_ble_subscribed(&core, e->conn, e->arg != 0);
        }
        break;
    case EV_PASSKEY_REQ:
        if (e->conn == cur_conn) {
            out("HOST_SHOWS_PASSKEY 123456");
            kbd_core_ble_passkey_request(&core, e->conn);
        }
        break;
    case EV_DISCONNECTED:
        if (e->conn == cur_conn) {
            cur_conn = KBD_CONN_NONE;
            kbd_core_ble_disconnected(&core, e->conn, e->arg);
        }
        break;
    }
}

static void run_due_events(void)
{
    uint32_t t = now_ms();
    for (size_t i = 0; i < sizeof(evq) / sizeof(evq[0]); i++) {
        if (evq[i].used && (int32_t)(t - evq[i].at) >= 0) {
            ev_t e = evq[i];
            evq[i].used = false;
            run_event(&e);
        }
    }
}

static void stdin_command(char *line)
{
    char cmd[32] = {0}, a1[32] = {0}, a2[32] = {0}, a3[32] = {0}, a4[32] = {0};
    int n = sscanf(line, "%31s %31s %31s %31s %31s", cmd, a1, a2, a3, a4);
    if (n < 1) {
        return;
    }
    ev_t e = {0};
    e.conn = (uint16_t)atoi(a1);
    if (!strcmp(cmd, "connect") && n >= 3 && parse_addr(a2, 0, &e.addr)) {
        adv_on = true; /* manual mode: allow regardless */
        e.kind = EV_CONNECT;
        run_event(&e);
    } else if (!strcmp(cmd, "encrypt") && n >= 3 && parse_addr(a2, 0, &e.addr)) {
        if (n >= 5 && !strcmp(a3, "fail")) {
            e.kind = EV_ENCRYPT_FAIL;
            e.arg = (uint8_t)strtoul(a4, NULL, 0);
        } else {
            e.kind = EV_ENCRYPT;
        }
        run_event(&e);
    } else if (!strcmp(cmd, "subscribe") && n >= 3) {
        e.kind = EV_SUBSCRIBE;
        e.arg = (uint8_t)atoi(a2);
        run_event(&e);
    } else if (!strcmp(cmd, "passkey") && n >= 2) {
        e.kind = EV_PASSKEY_REQ;
        run_event(&e);
    } else if (!strcmp(cmd, "leds") && n >= 3) {
        kbd_core_ble_leds(&core, e.conn, (uint8_t)strtoul(a2, NULL, 0));
    } else if (!strcmp(cmd, "disconnect") && n >= 3) {
        e.kind = EV_DISCONNECTED;
        e.arg = (uint8_t)strtoul(a2, NULL, 0);
        run_event(&e);
    } else if (!strcmp(cmd, "button") && n >= 2) {
        kbd_core_button(&core, !strcmp(a1, "long") ? KBD_BUTTON_LONG : KBD_BUTTON_SHORT);
    } else if (!strcmp(cmd, "reboot")) {
        p_reboot(NULL);
    } else if (!strcmp(cmd, "advfail") && n >= 2) {
        adv_fail = atoi(a1) != 0;
    } else if (!strcmp(cmd, "bt-reset")) {
        kbd_core_ble_reset(&core, (uint8_t)(n >= 2 ? atoi(a1) : 0));
        kbd_core_ble_adv_ended(&core); /* resync: the firmware reports this from on_sync */
    } else {
        out("ERR bad command: %s", line);
    }
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--state") && i + 1 < argc) {
            state_path = argv[++i];
        } else if (!strcmp(argv[i], "--auto-host")) {
            auto_host = true;
        } else if (!strcmp(argv[i], "--quiet")) {
            quiet = true;
        } else {
            fprintf(stderr, "usage: %s [--state FILE] [--auto-host] [--quiet]\n", argv[0]);
            return 2;
        }
    }

    pty_master = posix_openpt(O_RDWR | O_NOCTTY);
    if (pty_master < 0 || grantpt(pty_master) || unlockpt(pty_master)) {
        perror("pty");
        return 1;
    }
    const char *slave = ptsname(pty_master);
    /* Keep a slave fd open ourselves so reads don't fail with EIO between client
     * sessions, and put the line discipline in raw mode. */
    int keep = open(slave, O_RDWR | O_NOCTTY);
    struct termios tio;
    if (keep < 0 || tcgetattr(keep, &tio)) {
        perror("slave");
        return 1;
    }
    cfmakeraw(&tio);
    tcsetattr(keep, TCSANOW, &tio);
    fcntl(pty_master, F_SETFL, fcntl(pty_master, F_GETFL) | O_NONBLOCK);
    out("PTY %s", slave);

    host_load();
    boot(1 /* power-on */);

    char line[256];
    size_t llen = 0;
    bool stdin_open = true;
    for (;;) {
        struct pollfd fds[2] = {{pty_master, POLLIN, 0}, {0, POLLIN, 0}};
        int nfds = stdin_open ? 2 : 1;
        poll(fds, (nfds_t)nfds, 10);
        if (fds[0].revents & POLLIN) {
            uint8_t buf[512];
            ssize_t r = read(pty_master, buf, sizeof(buf));
            if (r > 0) {
                kbd_core_rx(&core, buf, (size_t)r);
            }
        }
        if (stdin_open && (fds[1].revents & (POLLIN | POLLHUP))) {
            char c;
            ssize_t r = read(0, &c, 1);
            if (r <= 0) {
                stdin_open = false;
            } else if (c == '\n') {
                line[llen] = 0;
                stdin_command(line);
                llen = 0;
            } else if (llen < sizeof(line) - 1) {
                line[llen++] = c;
            }
        }
        run_due_events();
        kbd_core_tick(&core);
        if (reboot_pending) {
            reboot_pending = false;
            boot(3 /* software reset */);
        }
    }
}
