/* HIDWarp host-link protocol constants. Spec: docs/protocol.md */
#pragma once

#define KBD_PROTO_MAJOR 1
#define KBD_PROTO_MINOR 1

#define KBD_MAX_PAYLOAD 240
#define KBD_MAX_BODY (2 + KBD_MAX_PAYLOAD + 2)
#define KBD_MAX_WIRE (KBD_MAX_BODY + KBD_MAX_BODY / 254 + 1 + 1)

#define KBD_PROFILE_COUNT 3
#define KBD_LABEL_MAX 16
#define KBD_NAME_MAX 24
#define KBD_PAIR_TIMEOUT_DEFAULT_S 60

/* Requests (PC -> device). Response type = request | 0x80. */
enum {
    KBD_REQ_HELLO = 0x01,
    KBD_REQ_PING = 0x02,
    KBD_REQ_STATUS = 0x03,
    KBD_REQ_KEYBOARD = 0x10,
    KBD_REQ_CONSUMER = 0x11,
    KBD_REQ_RELEASE_ALL = 0x12,
    KBD_REQ_SELECT = 0x20,
    KBD_REQ_PAIR_START = 0x21,
    KBD_REQ_PAIR_CANCEL = 0x22,
    KBD_REQ_PASSKEY = 0x23,
    KBD_REQ_UNPAIR = 0x24,
    KBD_REQ_SET_LABEL = 0x25,
    KBD_REQ_DISCONNECT = 0x26,
    KBD_REQ_CONFIG_GET = 0x30,
    KBD_REQ_CONFIG_SET = 0x31,
    KBD_REQ_REBOOT = 0x3F,
};
#define KBD_RESP_FLAG 0x80

/* Events (device -> PC). */
enum {
    KBD_EVT_LOG = 0xC0,
    KBD_EVT_BOOT = 0xC1,
    KBD_EVT_LINK = 0xC2,
    KBD_EVT_PROFILE = 0xC3,
    KBD_EVT_PASSKEY_REQUEST = 0xC4,
    KBD_EVT_PAIRING = 0xC5,
    KBD_EVT_LEDS = 0xC6,
    KBD_EVT_WATCHDOG = 0xC7,
    KBD_EVT_ERROR = 0xC8, /* since 1.1 */
};

/* ERROR event codes. */
enum {
    KBD_ERR_BLE = 1,     /* advertising could not be (re)started, or the BLE stack reset */
    KBD_ERR_STORAGE = 2, /* saving settings/bonds failed */
};

/* Status codes. */
enum {
    KBD_ST_OK = 0,
    KBD_ST_UNKNOWN_CMD = 1,
    KBD_ST_BAD_LEN = 2,
    KBD_ST_BAD_ARG = 3,
    KBD_ST_NOT_READY = 4,
    KBD_ST_BUSY = 5,
    KBD_ST_BAD_STATE = 6,
    KBD_ST_STORAGE = 7,
    KBD_ST_INTERNAL = 8,
};

/* Link state of the active profile. */
typedef enum {
    KBD_LINK_IDLE = 0,
    KBD_LINK_ADVERTISING = 1,
    KBD_LINK_PAIRING = 2,
    KBD_LINK_CONNECTED = 3,
    KBD_LINK_SECURED = 4,
    KBD_LINK_READY = 5,
    KBD_LINK_SWITCHING = 6,
} kbd_link_t;

/* PAIRING event results. */
enum {
    KBD_PAIR_OPENED = 0,
    KBD_PAIR_SUCCESS = 1,
    KBD_PAIR_FAILED = 2,
    KBD_PAIR_TIMEOUT = 3,
    KBD_PAIR_CANCELLED = 4,
};

/* Config keys. */
enum {
    KBD_CFG_NAME = 1,
    KBD_CFG_PAIR_METHOD = 2,
    KBD_CFG_KEEPALIVE_MS = 3,
    KBD_CFG_LOG_LEVEL = 4,
    KBD_CFG_LED_LEVEL = 5,
};

enum { KBD_PAIR_METHOD_PASSKEY = 0, KBD_PAIR_METHOD_JUST_WORKS = 1 };

/* Log levels (LOG event / LOG_LEVEL config). */
enum { KBD_LOG_NONE = 0, KBD_LOG_ERROR = 1, KBD_LOG_WARN = 2, KBD_LOG_INFO = 3, KBD_LOG_DEBUG = 4 };

/* Profile record flags. */
#define KBD_PROFILE_F_BONDED 0x01
#define KBD_PROFILE_F_ACTIVE 0x02
