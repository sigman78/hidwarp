/* WS2812 status LED. The patterns come from the portable renderer (kbd/led.h); this file
 * only samples it every loop and writes the pixel when the colour changes.
 * Drives the single LED directly with the RMT peripheral: the 24 colour bits (MSB first) are
 * encoded into RMT symbols here, followed by a 280 us low reset symbol so the LED latches.
 * Timings match espressif/led_strip's WS2812 model, which this board's LED is known to accept. */
#include "app.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"

static const char *TAG = "led";

#define RMT_HZ (10 * 1000 * 1000) /* 0.1 us per tick */

/* In ticks: 0 = 0.3 us high + 0.9 us low, 1 = 0.9 us high + 0.6 us low, reset = 280 us low. */
static const rmt_symbol_word_t SYM_0 = {.level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9};
static const rmt_symbol_word_t SYM_1 = {.level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 6};
static const rmt_symbol_word_t SYM_RESET = {.level0 = 0, .duration0 = 1400, .level1 = 0, .duration1 = 1400};

static rmt_channel_handle_t chan;
static rmt_encoder_handle_t enc;
static rmt_symbol_word_t frame[24 + 1]; /* must stay valid until the transfer is done */
static kbd_led_render_t R;
static int last_r = -1, last_g = -1, last_b = -1;

static void ws2812_write(uint8_t r, uint8_t g, uint8_t b)
{
#if CONFIG_HIDWARP_LED_RGB_ORDER
    const uint32_t bits = (uint32_t)r << 16 | (uint32_t)g << 8 | b;
#else
    const uint32_t bits = (uint32_t)g << 16 | (uint32_t)r << 8 | b;
#endif
    for (int i = 0; i < 24; i++) {
        frame[i] = (bits & (1u << (23 - i))) ? SYM_1 : SYM_0;
    }
    frame[24] = SYM_RESET;
    static const rmt_transmit_config_t tc = {.loop_count = 0};
    if (rmt_transmit(chan, enc, frame, sizeof frame, &tc) == ESP_OK) {
        rmt_tx_wait_all_done(chan, 10); /* ~0.3 ms on the wire */
    }
}

void status_led_init(void)
{
    kbd_led_render_init(&R);
#if CONFIG_HIDWARP_LED_GPIO >= 0
    const rmt_tx_channel_config_t cc = {
        .gpio_num = CONFIG_HIDWARP_LED_GPIO,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_HZ,
        .mem_block_symbols = 48,
        .trans_queue_depth = 1,
    };
    const rmt_copy_encoder_config_t ec = {};
    esp_err_t err = rmt_new_tx_channel(&cc, &chan);
    if (err == ESP_OK) {
        err = rmt_new_copy_encoder(&ec, &enc);
    }
    if (err == ESP_OK) {
        err = rmt_enable(chan);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no LED on GPIO%d: %s", CONFIG_HIDWARP_LED_GPIO, esp_err_to_name(err));
        chan = NULL;
        return;
    }
    ws2812_write(0, 0, 0);
#endif
}

void status_led_set(const kbd_led_t *led)
{
    kbd_led_render_set(&R, led);
}

void status_led_flash(const kbd_led_flash_t *f)
{
    /* same clock as the main loop's p_now() */
    kbd_led_render_flash(&R, f, (uint32_t)(esp_timer_get_time() / 1000));
}

void status_led_render(uint32_t now)
{
    if (!chan) {
        return;
    }
    uint8_t rgb[3];
    kbd_led_render_sample(&R, now, rgb);
    if (rgb[0] == last_r && rgb[1] == last_g && rgb[2] == last_b) {
        return;
    }
    last_r = rgb[0];
    last_g = rgb[1];
    last_b = rgb[2];
    ws2812_write(rgb[0], rgb[1], rgb[2]);
}
