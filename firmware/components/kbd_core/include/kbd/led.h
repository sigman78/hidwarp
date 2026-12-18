/* Status LED model. The core decides *what* to show (kbd_led_t + one-shot kbd_led_flash_t);
 * the renderer here turns that into an RGB value for a given time. The renderer is portable,
 * so the blink patterns are covered by the host tests; the firmware only writes the pixel. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KBD_LED_OFF = 0,
    KBD_LED_SOLID,
    KBD_LED_BLINK_SLOW, /* 120 ms blip every 1 s: waiting for the bonded host */
    KBD_LED_BLINK_FAST, /* 2 Hz, alternating colour and colour 2: pairing window open */
    KBD_LED_BLINK_RARE, /* 120 ms blip every 3 s: nothing to connect to */
} kbd_led_mode_t;

/* Steady pattern. Colours are final values (already scaled to LED_LEVEL). */
typedef struct {
    uint8_t r, g, b;    /* main colour */
    uint8_t r2, g2, b2; /* colour of the "off" phase of blink modes; black unless alternating */
    kbd_led_mode_t mode;
    uint8_t alert;      /* > 0: error overlay, two red blinks every 2 s at this brightness */
} kbd_led_t;

/* One-shot sequence shown over the steady pattern: `count` pulses of `on_ms` in the colour,
 * `off_ms` apart. */
typedef struct {
    uint8_t r, g, b;
    uint8_t count;
    uint16_t on_ms, off_ms;
} kbd_led_flash_t;

typedef struct {
    kbd_led_t base;
    kbd_led_flash_t flash;
    uint32_t flash_start;
    bool flash_on;
} kbd_led_render_t;

void kbd_led_render_init(kbd_led_render_t *r);
void kbd_led_render_set(kbd_led_render_t *r, const kbd_led_t *l);
/* Starts a one-shot sequence. It never cuts short a running sequence that lasts longer,
 * so a key-press flash cannot hide an error. */
void kbd_led_render_flash(kbd_led_render_t *r, const kbd_led_flash_t *f, uint32_t now_ms);
/* Colour to show at now_ms. Priority: one-shot sequence > error overlay > steady pattern. */
void kbd_led_render_sample(kbd_led_render_t *r, uint32_t now_ms, uint8_t rgb[3]);

#ifdef __cplusplus
}
#endif
