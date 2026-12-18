/* HIDWarp device core: protocol dispatcher, profile/pairing state machine, keepalive
 * watchdog, status LED policy. Portable and single-threaded: the platform calls every
 * kbd_core_* function from one task/thread, and the core calls back into the platform
 * through kbd_platform_t. Used unchanged by the ESP32 firmware and the host simulator. */
#pragma once
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kbd/frame.h"
#include "kbd/led.h"
#include "kbd/proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define KBD_CONN_NONE 0xFFFF

typedef struct {
    uint8_t type;    /* 0 = public, 1 = random */
    uint8_t val[6];  /* LSB first, as on air */
} kbd_addr_t;

typedef struct {
    bool bonded;
    kbd_addr_t peer;  /* identity address of the bonded host */
    uint16_t gen;     /* identity generation; bumped on unpair/re-pair */
    char label[KBD_LABEL_MAX + 1];
} kbd_profile_t;

typedef struct {
    char name[KBD_NAME_MAX + 1];
    uint8_t pair_method;
    uint16_t keepalive_ms;
    uint8_t log_level;
    uint8_t led_level;
} kbd_config_t;

#define KBD_PERSIST_MAGIC 0x6B62656Cu /* "lebk" */
#define KBD_PERSIST_VERSION 1

/* Everything the device keeps across reboots (stored as one blob). */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t active;
    uint8_t _pad;
    kbd_profile_t profiles[KBD_PROFILE_COUNT];
    kbd_config_t cfg;
} kbd_persist_t;

typedef enum {
    KBD_BUTTON_SHORT, /* next profile */
    KBD_BUTTON_LONG,  /* pair active profile */
} kbd_button_t;

/* Platform services. All callbacks are invoked from inside kbd_core_* calls. */
typedef struct {
    void *ctx;
    /* host link */
    void (*write)(void *ctx, const uint8_t *data, size_t len);
    uint32_t (*now_ms)(void *ctx);
    /* BLE. adv_start must (re)start connectable advertising using `own` as the device
     * address (static random); discoverable = general-discoverable flag + pairing allowed.
     * Returns false if advertising could not be started. */
    bool (*adv_start)(void *ctx, const kbd_addr_t *own, bool discoverable, const char *name,
                      uint8_t pair_method);
    void (*adv_stop)(void *ctx);
    void (*disconnect)(void *ctx, uint16_t conn);
    int (*send_keyboard)(void *ctx, uint16_t conn, const uint8_t report[8]); /* KBD_ST_* */
    int (*send_consumer)(void *ctx, uint16_t conn, uint16_t usage);         /* KBD_ST_* */
    void (*passkey_reply)(void *ctx, uint16_t conn, bool accept, uint32_t passkey);
    void (*delete_bond)(void *ctx, const kbd_addr_t *peer);
    /* misc */
    bool (*save)(void *ctx, const kbd_persist_t *p);
    void (*led)(void *ctx, const kbd_led_t *led);
    void (*led_flash)(void *ctx, const kbd_led_flash_t *f); /* optional one-shot sequence */
    void (*log)(void *ctx, int level, const char *text);    /* optional console */
    void (*reboot)(void *ctx);
} kbd_platform_t;

typedef struct {
    const kbd_platform_t *p;
    kbd_deframer_t rx;
    kbd_persist_t st;
    uint8_t base_mac[6];
    const char *fw_version;

    kbd_link_t link;
    uint16_t conn;
    kbd_addr_t conn_peer;
    bool secured, subscribed;
    uint8_t proto_mode;
    uint8_t leds;
    uint32_t switch_started_ms;

    bool pairing;
    uint32_t pairing_deadline_ms;
    bool passkey_pending;

    uint8_t report[8];  /* last keyboard state sent */
    bool held;          /* report has keys/mods down */
    uint32_t last_rx_ms;

    uint8_t evt_seq;
    uint8_t errors; /* active KBD_ERR_* as bits (1 << code) */
    kbd_led_t led;
    bool led_valid;
} kbd_core_t;

/* Initialises the core. `stored` may be NULL (or invalid) for factory defaults.
 * Emits BOOT and starts advertising for the active profile. */
void kbd_core_init(kbd_core_t *c, const kbd_platform_t *p, const kbd_persist_t *stored,
                   const uint8_t base_mac[6], const char *fw_version, uint8_t reset_reason);

void kbd_persist_defaults(kbd_persist_t *st);

/* Static random identity address of profile `idx` at generation `gen`. */
void kbd_ident_derive(const uint8_t base_mac[6], uint8_t idx, uint16_t gen, kbd_addr_t *out);

/* Host link input (raw stream bytes). */
void kbd_core_rx(kbd_core_t *c, const uint8_t *data, size_t len);
/* Timers; call every 10-50 ms. */
void kbd_core_tick(kbd_core_t *c);

/* BLE events from the platform. */
void kbd_core_ble_connected(kbd_core_t *c, uint16_t conn, const kbd_addr_t *peer);
void kbd_core_ble_disconnected(kbd_core_t *c, uint16_t conn, uint8_t reason);
/* Advertising ended without a connection (error or failed connect). */
void kbd_core_ble_adv_ended(kbd_core_t *c);
/* Encryption finished. peer_id = host identity address (resolved). */
void kbd_core_ble_encrypted(kbd_core_t *c, uint16_t conn, bool ok, uint8_t err,
                            const kbd_addr_t *peer_id);
void kbd_core_ble_subscribed(kbd_core_t *c, uint16_t conn, bool enabled);
void kbd_core_ble_passkey_request(kbd_core_t *c, uint16_t conn);
void kbd_core_ble_leds(kbd_core_t *c, uint16_t conn, uint8_t leds);
void kbd_core_ble_proto_mode(kbd_core_t *c, uint16_t conn, uint8_t mode);
/* The BLE stack reset itself (it resyncs and then reports adv_ended). */
void kbd_core_ble_reset(kbd_core_t *c, uint8_t reason);
/* Whether (re)pairing may proceed right now (pairing window open on this conn). */
bool kbd_core_pairing_allowed(const kbd_core_t *c, uint16_t conn);

void kbd_core_button(kbd_core_t *c, kbd_button_t b);

/* Logs to the console hook and, if enabled by LOG_LEVEL, as a LOG event. */
void kbd_core_log(kbd_core_t *c, int level, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;
void kbd_core_vlog(kbd_core_t *c, int level, const char *fmt, va_list ap);
/* Emits an already formatted line as a LOG event only (used for forwarded system logs). */
void kbd_core_log_forward(kbd_core_t *c, int level, const char *text);

/* LED colour of a profile at full brightness. */
void kbd_profile_color(uint8_t idx, uint8_t *r, uint8_t *g, uint8_t *b);

#ifdef __cplusplus
}
#endif
