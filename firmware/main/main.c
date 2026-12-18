/* HIDWarp firmware entry: wires the portable core to USB Serial/JTAG, NimBLE, LED, button
 * and NVS. All core calls happen in core_task; other tasks only post messages. */
#include <stdio.h>
#include <string.h>

#include "app.h"
#include "driver/usb_serial_jtag.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static const char *TAG = "main";

static kbd_core_t core;
static QueueHandle_t msg_q;
static QueueHandle_t log_q;
static SemaphoreHandle_t synced;
static volatile uint32_t dropped_msgs, dropped_logs;

/* ------------------------------------------------------------------ messaging */

void app_post(const app_msg_t *m)
{
    if (xQueueSend(msg_q, m, 0) != pdTRUE) {
        dropped_msgs++;
    }
}

/* ------------------------------------------------------------------ log forwarding */

#define LOG_LINE_MAX 160
typedef struct {
    uint8_t level;
    char text[LOG_LINE_MAX];
} log_line_t;

static vprintf_like_t orig_vprintf;
static TaskHandle_t core_task_handle;

/* ESP_LOG output goes to the UART console as usual and, line by line, into log_q so the
 * core task can forward it as LOG events. */
static int log_hook(const char *fmt, va_list ap)
{
    va_list ap2;
    va_copy(ap2, ap);
    int r = orig_vprintf ? orig_vprintf(fmt, ap) : 0;
    if (log_q && !xPortInIsrContext()) {
        log_line_t l;
        vsnprintf(l.text, sizeof(l.text), fmt, ap2);
        /* "I (1234) tag: msg\n" -> level from the first letter */
        switch (l.text[0]) {
        case 'E': l.level = KBD_LOG_ERROR; break;
        case 'W': l.level = KBD_LOG_WARN; break;
        case 'I': l.level = KBD_LOG_INFO; break;
        default: l.level = KBD_LOG_DEBUG; break;
        }
        size_t n = strlen(l.text);
        while (n && (l.text[n - 1] == '\n' || l.text[n - 1] == '\r')) {
            l.text[--n] = 0;
        }
        if (n && xQueueSend(log_q, &l, 0) != pdTRUE) {
            dropped_logs++;
        }
    }
    va_end(ap2);
    return r;
}

/* ------------------------------------------------------------------ platform ops */

static void p_write(void *ctx, const uint8_t *d, size_t n)
{
    if (!usb_serial_jtag_is_connected()) {
        return; /* nobody listening: don't block on a full TX buffer */
    }
    usb_serial_jtag_write_bytes(d, n, pdMS_TO_TICKS(20));
}

static uint32_t p_now(void *ctx)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static bool p_adv_start(void *ctx, const kbd_addr_t *own, bool disc, const char *name, uint8_t m)
{
    return ble_hid_adv_start(own, disc, name, m);
}
static void p_adv_stop(void *ctx) { ble_hid_adv_stop(); }
static void p_disconnect(void *ctx, uint16_t conn) { ble_hid_disconnect(conn); }
static int p_send_kbd(void *ctx, uint16_t conn, const uint8_t r[8])
{
    return ble_hid_send_keyboard(conn, r);
}
static int p_send_consumer(void *ctx, uint16_t conn, uint16_t u)
{
    return ble_hid_send_consumer(conn, u);
}
static void p_pk(void *ctx, uint16_t conn, bool accept, uint32_t pk)
{
    ble_hid_passkey_reply(conn, accept, pk);
}
static void p_del(void *ctx, const kbd_addr_t *a) { ble_hid_delete_bond(a); }
static bool p_save(void *ctx, const kbd_persist_t *p) { return store_save(p); }
static void p_led(void *ctx, const kbd_led_t *l) { status_led_set(l); }
static void p_flash(void *ctx, const kbd_led_flash_t *f) { status_led_flash(f); }
static void p_log(void *ctx, int level, const char *text)
{
    /* core's own logs: console only (the core already emits the LOG event) */
    if (orig_vprintf) {
        static const char lv[] = "-EWID";
        char c = (level >= 0 && level <= KBD_LOG_DEBUG) ? lv[level] : '?';
        printf("%c (%lu) core: %s\n", c, (unsigned long)p_now(NULL), text);
    }
}
static void p_reboot(void *ctx)
{
    usb_serial_jtag_wait_tx_done(pdMS_TO_TICKS(50));
    esp_restart();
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

/* ------------------------------------------------------------------ tasks */

static void handle_msg(const app_msg_t *m)
{
    switch ((msg_kind_t)m->kind) {
    case MSG_RX:
        kbd_core_rx(&core, m->data, m->len);
        break;
    case MSG_CONNECTED:
        kbd_core_ble_connected(&core, m->conn, &m->addr);
        break;
    case MSG_DISCONNECTED:
        kbd_core_ble_disconnected(&core, m->conn, m->a);
        break;
    case MSG_ADV_ENDED:
        kbd_core_ble_adv_ended(&core);
        break;
    case MSG_ENCRYPTED:
        kbd_core_ble_encrypted(&core, m->conn, m->a != 0, m->b, &m->addr);
        break;
    case MSG_SUBSCRIBED:
        kbd_core_ble_subscribed(&core, m->conn, m->a != 0);
        break;
    case MSG_PASSKEY_REQ:
        kbd_core_ble_passkey_request(&core, m->conn);
        break;
    case MSG_LEDS:
        kbd_core_ble_leds(&core, m->conn, m->a);
        break;
    case MSG_PROTO_MODE:
        kbd_core_ble_proto_mode(&core, m->conn, m->a);
        break;
    case MSG_BLE_RESET:
        kbd_core_ble_reset(&core, m->a);
        break;
    }
}

static void rx_task(void *arg)
{
    app_msg_t m = {.kind = MSG_RX};
    for (;;) {
        int n = usb_serial_jtag_read_bytes(m.data, sizeof(m.data), portMAX_DELAY);
        if (n > 0) {
            m.len = (uint8_t)n;
            /* RX must not be lost: block briefly instead of dropping */
            xQueueSend(msg_q, &m, pdMS_TO_TICKS(100));
        }
    }
}

static void core_task(void *arg)
{
    xSemaphoreTake(synced, portMAX_DELAY);

    kbd_persist_t st;
    bool have = store_load(&st);
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_BT);
    const esp_app_desc_t *app = esp_app_get_description();
    kbd_core_init(&core, &PLAT, have ? &st : NULL, mac, app->version,
                  (uint8_t)esp_reset_reason());
    kbd_core_log(&core, KBD_LOG_INFO, "built %s %s, IDF %s", app->date, app->time,
                 app->idf_ver);

    uint32_t last_dropped = 0;
    for (;;) {
        app_msg_t m;
        if (xQueueReceive(msg_q, &m, pdMS_TO_TICKS(10)) == pdTRUE) {
            do {
                handle_msg(&m);
            } while (xQueueReceive(msg_q, &m, 0) == pdTRUE);
        }
        log_line_t l;
        while (xQueueReceive(log_q, &l, 0) == pdTRUE) {
            kbd_core_log_forward(&core, l.level, l.text);
        }
        uint32_t now = p_now(NULL);
        kbd_button_t b;
        if (button_poll(now, &b)) {
            kbd_core_button(&core, b);
        }
        kbd_core_tick(&core);
        ble_hid_set_pairing_window(core.pairing);
        status_led_render(now);
        uint32_t d = dropped_msgs + dropped_logs;
        if (d != last_dropped) {
            kbd_core_log(&core, KBD_LOG_WARN, "dropped %lu msgs, %lu log lines",
                         (unsigned long)dropped_msgs, (unsigned long)dropped_logs);
            last_dropped = d;
        }
    }
}

static void on_ble_synced(void)
{
    xSemaphoreGive(synced);
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    msg_q = xQueueCreate(32, sizeof(app_msg_t));
    log_q = xQueueCreate(16, sizeof(log_line_t));
    synced = xSemaphoreCreateBinary();
    orig_vprintf = esp_log_set_vprintf(log_hook);

    status_led_init();
    button_init();

    usb_serial_jtag_driver_config_t usj = {.tx_buffer_size = 2048, .rx_buffer_size = 1024};
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usj));

    xTaskCreate(core_task, "core", 6144, NULL, 5, &core_task_handle);
    xTaskCreate(rx_task, "usj_rx", 3072, NULL, 6, NULL);

    ble_hid_init(on_ble_synced);
    ESP_LOGI(TAG, "started");
}
