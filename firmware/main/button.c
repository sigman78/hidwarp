/* Active-low push button (BOOT on most C6 boards), polled from the core task.
 * Short press (< 3 s) -> KBD_BUTTON_SHORT on release.
 * Long press -> KBD_BUTTON_LONG as soon as 3 s is reached (LED feedback while held).
 * Long press re-pairs the active profile, which drops its current bond. */
#include "app.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "sdkconfig.h"

static const char *TAG = "button";

#define DEBOUNCE_MS 30
#define LONG_MS 3000

static bool pressed, long_fired;
static uint32_t edge_ms, press_ms;
static bool raw_last;

void button_init(void)
{
#if CONFIG_HIDWARP_BUTTON_GPIO >= 0
    gpio_config_t c = {
        .pin_bit_mask = 1ULL << CONFIG_HIDWARP_BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    gpio_config(&c);
#endif
}

bool button_poll(uint32_t now, kbd_button_t *ev)
{
#if CONFIG_HIDWARP_BUTTON_GPIO >= 0
    bool raw = gpio_get_level(CONFIG_HIDWARP_BUTTON_GPIO) == 0;
    if (raw != raw_last) {
        raw_last = raw;
        edge_ms = now;
    }
    if (raw != pressed && now - edge_ms >= DEBOUNCE_MS) {
        pressed = raw;
        if (pressed) {
            press_ms = now;
            long_fired = false;
            ESP_LOGI(TAG, "down");
        } else {
            ESP_LOGI(TAG, "up after %lu ms", (unsigned long)(now - press_ms));
        }
        if (!pressed && !long_fired) {
            *ev = KBD_BUTTON_SHORT;
            return true;
        }
    }
    if (pressed && !long_fired && now - press_ms >= LONG_MS) {
        long_fired = true;
        *ev = KBD_BUTTON_LONG;
        return true;
    }
#endif
    return false;
}
