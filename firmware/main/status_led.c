/* WS2812 status LED: renders the core's kbd_led_t (colour + pattern) plus short flashes.
 * Drives the single LED directly with the RMT peripheral: 24 bits, MSB first, 10 MHz ticks.
 * Updates only happen on a colour change (milliseconds apart), so the idle-low line between
 * them is always longer than the 50 us latch/reset time. */
#include "app.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "led";

#define RMT_HZ (10 * 1000 * 1000) /* 0.1 us per tick */

static rmt_channel_handle_t chan;
static rmt_encoder_handle_t enc;
static uint8_t px[3]; /* wire order; must stay valid until the transfer is done */
static kbd_led_t cur;
static uint8_t flash_rgb[3];
static uint32_t flash_until;
static bool flash_pending;
static int last_r = -1, last_g = -1, last_b = -1;

#define FLASH_MS 40

static void ws2812_write(uint8_t r, uint8_t g, uint8_t b)
{
#if CONFIG_BLEKBD_LED_RGB_ORDER
    px[0] = r;
    px[1] = g;
#else
    px[0] = g;
    px[1] = r;
#endif
    px[2] = b;
    static const rmt_transmit_config_t tc = {.loop_count = 0};
    if (rmt_transmit(chan, enc, px, sizeof px, &tc) == ESP_OK) {
        rmt_tx_wait_all_done(chan, 10); /* ~30 us on the wire */
    }
}

void status_led_init(void)
{
#if CONFIG_BLEKBD_LED_GPIO >= 0
    const rmt_tx_channel_config_t cc = {
        .gpio_num = CONFIG_BLEKBD_LED_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_HZ,
        .mem_block_symbols = 48,
        .trans_queue_depth = 1,
    };
    /* WS2812 bit timing: 0 = 0.3 us high + 0.9 us low, 1 = 0.9 us high + 0.3 us low. */
    const rmt_bytes_encoder_config_t ec = {
        .bit0 = {.level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9},
        .bit1 = {.level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3},
        .flags.msb_first = 1,
    };
    esp_err_t err = rmt_new_tx_channel(&cc, &chan);
    if (err == ESP_OK) {
        err = rmt_new_bytes_encoder(&ec, &enc);
    }
    if (err == ESP_OK) {
        err = rmt_enable(chan);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no LED on GPIO%d: %s", CONFIG_BLEKBD_LED_GPIO, esp_err_to_name(err));
        chan = NULL;
        return;
    }
    ws2812_write(0, 0, 0);
#endif
}

void status_led_set(const kbd_led_t *led)
{
    cur = *led;
}

void status_led_flash(uint8_t r, uint8_t g, uint8_t b)
{
    flash_rgb[0] = r;
    flash_rgb[1] = g;
    flash_rgb[2] = b;
    flash_pending = true;
}

void status_led_render(uint32_t now)
{
    if (!chan) {
        return;
    }
    if (flash_pending) {
        flash_pending = false;
        flash_until = now + FLASH_MS;
    }
    int r = 0, g = 0, b = 0;
    if ((int32_t)(flash_until - now) > 0) {
        r = flash_rgb[0];
        g = flash_rgb[1];
        b = flash_rgb[2];
    } else {
        bool on;
        switch (cur.mode) {
        case KBD_LED_SOLID: on = true; break;
        case KBD_LED_BLINK_SLOW: on = (now % 1000) < 120; break; /* short blip each second */
        case KBD_LED_BLINK_FAST: on = (now % 250) < 125; break;  /* 4 Hz */
        default: on = false; break;
        }
        if (on) {
            r = cur.r;
            g = cur.g;
            b = cur.b;
        }
    }
    if (r == last_r && g == last_g && b == last_b) {
        return;
    }
    last_r = r;
    last_g = g;
    last_b = b;
    ws2812_write((uint8_t)r, (uint8_t)g, (uint8_t)b);
}
