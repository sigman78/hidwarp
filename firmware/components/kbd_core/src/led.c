#include "kbd/led.h"

#include <string.h>

#define SLOW_PERIOD_MS 1000
#define RARE_PERIOD_MS 3000
#define BLIP_MS 120
#define FAST_PERIOD_MS 500 /* 2 Hz */
#define ALERT_PERIOD_MS 2000
#define ALERT_ON_MS 150 /* blinks at 0 and 2 * ALERT_ON_MS within the period */

static uint32_t flash_len(const kbd_led_flash_t *f)
{
    if (f->count == 0) {
        return 0;
    }
    return (uint32_t)f->count * f->on_ms + (uint32_t)(f->count - 1) * f->off_ms;
}

void kbd_led_render_init(kbd_led_render_t *r)
{
    memset(r, 0, sizeof(*r));
}

void kbd_led_render_set(kbd_led_render_t *r, const kbd_led_t *l)
{
    r->base = *l;
}

void kbd_led_render_flash(kbd_led_render_t *r, const kbd_led_flash_t *f, uint32_t now_ms)
{
    uint32_t len = flash_len(f);
    if (len == 0) {
        return;
    }
    if (r->flash_on) {
        uint32_t elapsed = now_ms - r->flash_start;
        uint32_t cur = flash_len(&r->flash);
        if (elapsed < cur && cur - elapsed > len) {
            return; /* a longer sequence is still running */
        }
    }
    r->flash = *f;
    r->flash_start = now_ms;
    r->flash_on = true;
}

static void set(uint8_t rgb[3], uint8_t r, uint8_t g, uint8_t b)
{
    rgb[0] = r;
    rgb[1] = g;
    rgb[2] = b;
}

void kbd_led_render_sample(kbd_led_render_t *r, uint32_t now_ms, uint8_t rgb[3])
{
    if (r->flash_on) {
        uint32_t t = now_ms - r->flash_start;
        if (t < flash_len(&r->flash)) {
            uint32_t slot = (uint32_t)r->flash.on_ms + r->flash.off_ms;
            if (t % slot < r->flash.on_ms) {
                set(rgb, r->flash.r, r->flash.g, r->flash.b);
            } else {
                set(rgb, 0, 0, 0);
            }
            return;
        }
        r->flash_on = false;
    }
    const kbd_led_t *l = &r->base;
    if (l->alert) {
        uint32_t p = now_ms % ALERT_PERIOD_MS;
        if (p < ALERT_ON_MS || (p >= 2 * ALERT_ON_MS && p < 3 * ALERT_ON_MS)) {
            set(rgb, l->alert, 0, 0);
            return;
        }
        if (p < 4 * ALERT_ON_MS) {
            set(rgb, 0, 0, 0); /* gaps around the red blinks, so they read as two */
            return;
        }
    }
    bool main_on;
    switch (l->mode) {
    case KBD_LED_SOLID: main_on = true; break;
    case KBD_LED_BLINK_SLOW: main_on = now_ms % SLOW_PERIOD_MS < BLIP_MS; break;
    case KBD_LED_BLINK_FAST: main_on = now_ms % FAST_PERIOD_MS < FAST_PERIOD_MS / 2; break;
    case KBD_LED_BLINK_RARE: main_on = now_ms % RARE_PERIOD_MS < BLIP_MS; break;
    default: set(rgb, 0, 0, 0); return;
    }
    if (main_on) {
        set(rgb, l->r, l->g, l->b);
    } else {
        set(rgb, l->r2, l->g2, l->b2);
    }
}
