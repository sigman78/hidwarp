/* Internal glue between the ESP32 modules and the portable core. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "kbd/core.h"

/* Messages posted to the core task (the only task that touches kbd_core_t). */
typedef enum {
    MSG_RX,          /* bytes from the USB Serial/JTAG port */
    MSG_CONNECTED,
    MSG_DISCONNECTED,
    MSG_ADV_ENDED,
    MSG_ENCRYPTED,
    MSG_SUBSCRIBED,
    MSG_PASSKEY_REQ,
    MSG_LEDS,
    MSG_PROTO_MODE,
    MSG_BLE_RESET, /* a = reason */
} msg_kind_t;

#define MSG_RX_MAX 64

typedef struct {
    uint8_t kind;
    uint8_t a;          /* ok / enabled / leds / mode / reason */
    uint8_t b;          /* error code */
    uint8_t len;
    uint16_t conn;
    kbd_addr_t addr;
    uint8_t data[MSG_RX_MAX];
} app_msg_t;

/* Posts a message to the core task; never blocks (drops and counts on overflow). */
void app_post(const app_msg_t *m);

/* --- ble_hid.c: GAP, advertising, security; platform BLE operations */
void ble_hid_init(void (*on_synced)(void));
/* Returns false if advertising could not be started. */
bool ble_hid_adv_start(const kbd_addr_t *own, bool discoverable, const char *name,
                       uint8_t pair_method);
void ble_hid_adv_stop(void);
void ble_hid_disconnect(uint16_t conn);
int ble_hid_send_keyboard(uint16_t conn, const uint8_t report[8]);
int ble_hid_send_consumer(uint16_t conn, uint16_t usage);
void ble_hid_passkey_reply(uint16_t conn, bool accept, uint32_t passkey);
void ble_hid_delete_bond(const kbd_addr_t *peer);
void ble_hid_set_pairing_window(bool open);

/* --- hid_gatt.c: HID-over-GATT, Device Information and Battery services */
int hid_gatt_init(void);
/* Subscription bookkeeping; returns true if the event concerned a keyboard input report. */
bool hid_gatt_on_subscribe(uint16_t conn, uint16_t attr, bool notify);
bool hid_gatt_kbd_notify_enabled(void);
void hid_gatt_reset_conn(void);
uint8_t hid_gatt_proto_mode(void);
int hid_gatt_notify_keyboard(uint16_t conn, const uint8_t report[8]);
int hid_gatt_notify_consumer(uint16_t conn, uint16_t usage);

/* --- status_led.c */
void status_led_init(void);
void status_led_set(const kbd_led_t *led);
void status_led_flash(const kbd_led_flash_t *f);
void status_led_render(uint32_t now_ms);

/* --- button.c */
void button_init(void);
/* Polls the button; returns true and sets *ev when a gesture completes. */
bool button_poll(uint32_t now_ms, kbd_button_t *ev);

/* --- store.c */
bool store_load(kbd_persist_t *st);
bool store_save(const kbd_persist_t *st);
