/* WS2812 status LED: renders the core's kbd_led_t (colour + pattern) plus short flashes. */
#include "app.h"
#include "esp_log.h"
#include "led_strip.h"
#include "sdkconfig.h"

static const char *TAG = "led";

static led_strip_handle_t strip;
static kbd_led_t cur;
static uint8_t flash_rgb[3];
static uint32_t flash_until;
static bool flash_pending;
static int last_r = -1, last_g = -1, last_b = -1;

#define FLASH_MS 40

void status_led_init(void)
{
#if CONFIG_BLEKBD_LED_GPIO >= 0
    led_strip_config_t sc = {
        .strip_gpio_num = CONFIG_BLEKBD_LED_GPIO,
        .max_leds = 1,
        .led_model = LED_MODEL_WS2812,
#if CONFIG_BLEKBD_LED_RGB_ORDER
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_RGB,
#else
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
#endif
    };
    led_strip_rmt_config_t rc = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
    };
    esp_err_t err = led_strip_new_rmt_device(&sc, &rc, &strip);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "no LED strip on GPIO%d: %s", CONFIG_BLEKBD_LED_GPIO, esp_err_to_name(err));
        strip = NULL;
        return;
    }
    led_strip_clear(strip);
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
    if (!strip) {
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
    led_strip_set_pixel(strip, 0, (uint32_t)r, (uint32_t)g, (uint32_t)b);
    led_strip_refresh(strip);
}
