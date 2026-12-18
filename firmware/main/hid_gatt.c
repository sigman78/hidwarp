/* HID over GATT (HOGP) keyboard + consumer control, Device Information, Battery. */
#include <string.h>

#include "app.h"
#include "esp_log.h"
#include "host/ble_hs.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "sdkconfig.h"

static const char *TAG = "hid";

#define RID_KEYBOARD 1
#define RID_CONSUMER 2
#define RPT_TYPE_INPUT 1
#define RPT_TYPE_OUTPUT 2

/* Report map: keyboard (ID 1, with LED output) + consumer control (ID 2, 16-bit usage). */
static const uint8_t report_map[] = {
    0x05, 0x01,       /* Usage Page (Generic Desktop) */
    0x09, 0x06,       /* Usage (Keyboard) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, RID_KEYBOARD, /*   Report ID */
    0x05, 0x07,       /*   Usage Page (Keyboard/Keypad) */
    0x19, 0xE0,       /*   Usage Minimum (LeftControl) */
    0x29, 0xE7,       /*   Usage Maximum (Right GUI) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x25, 0x01,       /*   Logical Maximum (1) */
    0x75, 0x01,       /*   Report Size (1) */
    0x95, 0x08,       /*   Report Count (8) */
    0x81, 0x02,       /*   Input (Data,Var,Abs)  modifiers */
    0x95, 0x01,       /*   Report Count (1) */
    0x75, 0x08,       /*   Report Size (8) */
    0x81, 0x01,       /*   Input (Const)  reserved */
    0x95, 0x05,       /*   Report Count (5) */
    0x75, 0x01,       /*   Report Size (1) */
    0x05, 0x08,       /*   Usage Page (LEDs) */
    0x19, 0x01,       /*   Usage Minimum (Num Lock) */
    0x29, 0x05,       /*   Usage Maximum (Kana) */
    0x91, 0x02,       /*   Output (Data,Var,Abs)  LEDs */
    0x95, 0x01,       /*   Report Count (1) */
    0x75, 0x03,       /*   Report Size (3) */
    0x91, 0x01,       /*   Output (Const)  padding */
    0x95, 0x06,       /*   Report Count (6) */
    0x75, 0x08,       /*   Report Size (8) */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x26, 0xFF, 0x00, /*   Logical Maximum (255) */
    0x05, 0x07,       /*   Usage Page (Keyboard/Keypad) */
    0x19, 0x00,       /*   Usage Minimum (0) */
    0x2A, 0xFF, 0x00, /*   Usage Maximum (255) */
    0x81, 0x00,       /*   Input (Data,Array)  keys */
    0xC0,             /* End Collection */

    0x05, 0x0C,       /* Usage Page (Consumer) */
    0x09, 0x01,       /* Usage (Consumer Control) */
    0xA1, 0x01,       /* Collection (Application) */
    0x85, RID_CONSUMER, /*   Report ID */
    0x15, 0x00,       /*   Logical Minimum (0) */
    0x26, 0xFF, 0x03, /*   Logical Maximum (1023) */
    0x19, 0x00,       /*   Usage Minimum (0) */
    0x2A, 0xFF, 0x03, /*   Usage Maximum (1023) */
    0x75, 0x10,       /*   Report Size (16) */
    0x95, 0x01,       /*   Report Count (1) */
    0x81, 0x00,       /*   Input (Data,Array) */
    0xC0,             /* End Collection */
};

/* bcdHID 1.11, country 0, flags: normally connectable */
static const uint8_t hid_info[4] = {0x11, 0x01, 0x00, 0x02};

static uint8_t proto_mode = 1; /* 0 boot, 1 report */
static uint8_t kbd_report[8];
static uint8_t consumer_report[2];
static uint8_t led_report;
static uint8_t battery_level = 100;

static uint16_t h_kbd_in, h_consumer_in, h_boot_kbd_in, h_battery;
static bool sub_kbd, sub_boot;

/* Report Reference descriptor values: {report id, type} */
static const uint8_t ref_kbd_in[2] = {RID_KEYBOARD, RPT_TYPE_INPUT};
static const uint8_t ref_kbd_out[2] = {RID_KEYBOARD, RPT_TYPE_OUTPUT};
static const uint8_t ref_consumer_in[2] = {RID_CONSUMER, RPT_TYPE_INPUT};

/* Distinguishes characteristics sharing one access callback. */
enum {
    A_PROTO_MODE = 1,
    A_KBD_IN,
    A_KBD_OUT,
    A_CONSUMER_IN,
    A_REPORT_MAP,
    A_BOOT_KBD_IN,
    A_BOOT_KBD_OUT,
    A_HID_INFO,
    A_CTRL_POINT,
    A_REF_KBD_IN,
    A_REF_KBD_OUT,
    A_REF_CONSUMER_IN,
    A_MANUFACTURER,
    A_PNP_ID,
    A_BATTERY,
};

static int append(struct ble_gatt_access_ctxt *ctxt, const void *data, size_t len)
{
    return os_mbuf_append(ctxt->om, data, len) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int read_write_byte(struct ble_gatt_access_ctxt *ctxt, uint8_t *out)
{
    uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (len < 1) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    return ble_hs_mbuf_to_flat(ctxt->om, out, 1, NULL) == 0 ? 0 : BLE_ATT_ERR_UNLIKELY;
}

static void post_leds(uint16_t conn, uint8_t leds)
{
    app_msg_t m = {.kind = MSG_LEDS, .conn = conn, .a = leds};
    app_post(&m);
}

static int access_cb(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    int which = (int)(intptr_t)arg;
    bool write = ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR;
    switch (which) {
    case A_PROTO_MODE:
        if (write) {
            uint8_t v;
            int rc = read_write_byte(ctxt, &v);
            if (rc == 0 && v <= 1) {
                proto_mode = v;
                app_msg_t m = {.kind = MSG_PROTO_MODE, .conn = conn, .a = v};
                app_post(&m);
            }
            return rc;
        }
        return append(ctxt, &proto_mode, 1);
    case A_KBD_IN:
    case A_BOOT_KBD_IN:
        return append(ctxt, kbd_report, sizeof(kbd_report));
    case A_CONSUMER_IN:
        return append(ctxt, consumer_report, sizeof(consumer_report));
    case A_KBD_OUT:
    case A_BOOT_KBD_OUT:
        if (write) {
            int rc = read_write_byte(ctxt, &led_report);
            if (rc == 0) {
                post_leds(conn, led_report);
            }
            return rc;
        }
        return append(ctxt, &led_report, 1);
    case A_REPORT_MAP:
        return append(ctxt, report_map, sizeof(report_map));
    case A_HID_INFO:
        return append(ctxt, hid_info, sizeof(hid_info));
    case A_CTRL_POINT: {
        uint8_t v = 0;
        read_write_byte(ctxt, &v);
        ESP_LOGI(TAG, "host %s", v == 0 ? "suspended" : "exited suspend");
        return 0;
    }
    case A_REF_KBD_IN:
        return append(ctxt, ref_kbd_in, 2);
    case A_REF_KBD_OUT:
        return append(ctxt, ref_kbd_out, 2);
    case A_REF_CONSUMER_IN:
        return append(ctxt, ref_consumer_in, 2);
    case A_MANUFACTURER:
        return append(ctxt, "HIDWarp", 7);
    case A_PNP_ID: {
        const uint16_t vid = CONFIG_HIDWARP_USB_VID, pid = CONFIG_HIDWARP_USB_PID, ver = 0x0100;
        const uint8_t pnp[7] = {0x02, vid & 0xFF, vid >> 8, pid & 0xFF, pid >> 8,
                                ver & 0xFF, ver >> 8};
        return append(ctxt, pnp, sizeof(pnp));
    }
    case A_BATTERY:
        return append(ctxt, &battery_level, 1);
    }
    return BLE_ATT_ERR_UNLIKELY;
}

#define ARG(x) ((void *)(intptr_t)(x))
#define R_ENC (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC)
#define W_ENC (BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC)
#define WNR (BLE_GATT_CHR_F_WRITE_NO_RSP)

static const struct ble_gatt_svc_def services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x180A), /* Device Information */
        .characteristics =
            (struct ble_gatt_chr_def[]){
                {.uuid = BLE_UUID16_DECLARE(0x2A29), .access_cb = access_cb,
                 .arg = ARG(A_MANUFACTURER), .flags = BLE_GATT_CHR_F_READ},
                {.uuid = BLE_UUID16_DECLARE(0x2A50), .access_cb = access_cb,
                 .arg = ARG(A_PNP_ID), .flags = BLE_GATT_CHR_F_READ},
                {0},
            },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x180F), /* Battery */
        .characteristics =
            (struct ble_gatt_chr_def[]){
                {.uuid = BLE_UUID16_DECLARE(0x2A19), .access_cb = access_cb,
                 .arg = ARG(A_BATTERY), .val_handle = &h_battery,
                 .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY},
                {0},
            },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x1812), /* HID */
        .characteristics =
            (struct ble_gatt_chr_def[]){
                {.uuid = BLE_UUID16_DECLARE(0x2A4E), .access_cb = access_cb,
                 .arg = ARG(A_PROTO_MODE), .flags = R_ENC | WNR | BLE_GATT_CHR_F_WRITE_ENC},
                {.uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = access_cb,
                 .arg = ARG(A_KBD_IN), .val_handle = &h_kbd_in,
                 .flags = R_ENC | BLE_GATT_CHR_F_NOTIFY,
                 .descriptors =
                     (struct ble_gatt_dsc_def[]){
                         {.uuid = BLE_UUID16_DECLARE(0x2908), .att_flags = BLE_ATT_F_READ | BLE_ATT_F_READ_ENC,
                          .access_cb = access_cb, .arg = ARG(A_REF_KBD_IN)},
                         {0},
                     }},
                {.uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = access_cb,
                 .arg = ARG(A_KBD_OUT), .flags = R_ENC | W_ENC | WNR,
                 .descriptors =
                     (struct ble_gatt_dsc_def[]){
                         {.uuid = BLE_UUID16_DECLARE(0x2908), .att_flags = BLE_ATT_F_READ | BLE_ATT_F_READ_ENC,
                          .access_cb = access_cb, .arg = ARG(A_REF_KBD_OUT)},
                         {0},
                     }},
                {.uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = access_cb,
                 .arg = ARG(A_CONSUMER_IN), .val_handle = &h_consumer_in,
                 .flags = R_ENC | BLE_GATT_CHR_F_NOTIFY,
                 .descriptors =
                     (struct ble_gatt_dsc_def[]){
                         {.uuid = BLE_UUID16_DECLARE(0x2908), .att_flags = BLE_ATT_F_READ | BLE_ATT_F_READ_ENC,
                          .access_cb = access_cb, .arg = ARG(A_REF_CONSUMER_IN)},
                         {0},
                     }},
                {.uuid = BLE_UUID16_DECLARE(0x2A4B), .access_cb = access_cb,
                 .arg = ARG(A_REPORT_MAP), .flags = R_ENC},
                {.uuid = BLE_UUID16_DECLARE(0x2A22), .access_cb = access_cb,
                 .arg = ARG(A_BOOT_KBD_IN), .val_handle = &h_boot_kbd_in,
                 .flags = R_ENC | BLE_GATT_CHR_F_NOTIFY},
                {.uuid = BLE_UUID16_DECLARE(0x2A32), .access_cb = access_cb,
                 .arg = ARG(A_BOOT_KBD_OUT), .flags = R_ENC | W_ENC | WNR},
                {.uuid = BLE_UUID16_DECLARE(0x2A4A), .access_cb = access_cb,
                 .arg = ARG(A_HID_INFO), .flags = R_ENC},
                {.uuid = BLE_UUID16_DECLARE(0x2A4C), .access_cb = access_cb,
                 .arg = ARG(A_CTRL_POINT), .flags = WNR | BLE_GATT_CHR_F_WRITE_ENC},
                {0},
            },
    },
    {0},
};

int hid_gatt_init(void)
{
    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(services);
    if (rc == 0) {
        rc = ble_gatts_add_svcs(services);
    }
    if (rc != 0) {
        ESP_LOGE(TAG, "GATT registration failed: %d", rc);
    }
    return rc;
}

bool hid_gatt_on_subscribe(uint16_t conn, uint16_t attr, bool notify)
{
    if (attr == h_kbd_in) {
        sub_kbd = notify;
    } else if (attr == h_boot_kbd_in) {
        sub_boot = notify;
    } else {
        return false;
    }
    return true;
}

bool hid_gatt_kbd_notify_enabled(void)
{
    return sub_kbd || sub_boot;
}

void hid_gatt_reset_conn(void)
{
    sub_kbd = sub_boot = false;
    proto_mode = 1;
    memset(kbd_report, 0, sizeof(kbd_report));
    memset(consumer_report, 0, sizeof(consumer_report));
    led_report = 0;
}

uint8_t hid_gatt_proto_mode(void)
{
    return proto_mode;
}

static int notify(uint16_t conn, uint16_t handle, const void *data, size_t len)
{
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, len);
    if (!om) {
        return KBD_ST_BUSY;
    }
    int rc = ble_gatts_notify_custom(conn, handle, om); /* consumes om */
    if (rc == 0) {
        return KBD_ST_OK;
    }
    ESP_LOGW(TAG, "notify failed: %d", rc);
    return rc == BLE_HS_ENOMEM || rc == BLE_HS_EBUSY ? KBD_ST_BUSY : KBD_ST_NOT_READY;
}

int hid_gatt_notify_keyboard(uint16_t conn, const uint8_t report[8])
{
    memcpy(kbd_report, report, 8);
    uint16_t h = proto_mode == 0 ? h_boot_kbd_in : h_kbd_in;
    return notify(conn, h, kbd_report, 8);
}

int hid_gatt_notify_consumer(uint16_t conn, uint16_t usage)
{
    consumer_report[0] = (uint8_t)usage;
    consumer_report[1] = (uint8_t)(usage >> 8);
    if (proto_mode == 0) {
        return KBD_ST_OK; /* boot protocol has no consumer report */
    }
    return notify(conn, h_consumer_in, consumer_report, 2);
}
