/* NimBLE GAP glue: advertising with per-profile identity, security, connection events.
 * GAP callbacks run in the NimBLE host task and only post messages to the core task;
 * the ble_hid_* operations are called from the core task. */
#include <string.h>

#include "app.h"
#include "esp_log.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "store/config/ble_store_config.h"

static const char *TAG = "ble";

void ble_store_config_init(void);

static void (*synced_cb)(void);
/* Mirrors the core's pairing window (updated by the core task) for the synchronous
 * REPEAT_PAIRING decision taken in the host task. */
static volatile bool pairing_open;

void ble_hid_set_pairing_window(bool open)
{
    pairing_open = open;
}

static int gap_event(struct ble_gap_event *ev, void *arg);

/* ------------------------------------------------------------------ connection interval
 * A key waits for the next connection event, so the interval bounds the radio's share of the
 * typing latency. The host decides it; we can only ask. 7.5-15 ms is requested as soon as the
 * link is encrypted. Once the host has subscribed and had time to finish its setup (some
 * hosts refuse or postpone requests until then) we ask for 7.5 ms, and ask for 7.5-15 ms
 * again if the link is still slower than that. All of this runs in the NimBLE host task. */

#define ITVL_FAST 6  /* 7.5 ms, the minimum */
#define ITVL_OK 12   /* 15 ms */
#define ITVL_SETTLE_MS 2000
#define ITVL_MAX_TRIES 4 /* per connection: don't argue with a host that keeps refusing */

static struct ble_npl_callout itvl_timer;
static uint16_t itvl_conn;
static uint8_t itvl_tries;
static bool itvl_fast_tried;

static int request_itvl(uint16_t conn, uint16_t max)
{
    struct ble_gap_upd_params up = {
        .itvl_min = ITVL_FAST, .itvl_max = max, .latency = 0, .supervision_timeout = 400};
    int rc = ble_gap_update_params(conn, &up);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGW(TAG, "conn params request (max %.2f ms) failed: %d", max * 1.25, rc);
    }
    return rc;
}

static void itvl_reset(void)
{
    ble_npl_callout_stop(&itvl_timer);
    itvl_tries = 0;
    itvl_fast_tried = false;
}

static void itvl_arm(uint16_t conn)
{
    itvl_conn = conn;
    ble_npl_callout_reset(&itvl_timer, ble_npl_time_ms_to_ticks32(ITVL_SETTLE_MS));
}

static void itvl_check(struct ble_npl_event *ev)
{
    struct ble_gap_conn_desc d;
    if (itvl_tries >= ITVL_MAX_TRIES || ble_gap_conn_find(itvl_conn, &d) != 0 ||
        d.conn_itvl <= ITVL_FAST || (itvl_fast_tried && d.conn_itvl <= ITVL_OK)) {
        return;
    }
    int rc = request_itvl(itvl_conn, itvl_fast_tried ? ITVL_OK : ITVL_FAST);
    if (rc == 0) {
        itvl_tries++;
        itvl_fast_tried = true; /* the outcome arrives as BLE_GAP_EVENT_CONN_UPDATE */
    } else if (rc == BLE_HS_EALREADY) {
        itvl_arm(itvl_conn); /* the previous request is still pending (NimBLE ends it in 40 s) */
    }
}

static void post(msg_kind_t kind, uint16_t conn, uint8_t a, uint8_t b, const ble_addr_t *addr)
{
    app_msg_t m = {.kind = (uint8_t)kind, .conn = conn, .a = a, .b = b};
    if (addr) {
        m.addr.type = addr->type & 1; /* public/random; *_ID types fold onto these */
        memcpy(m.addr.val, addr->val, 6);
    }
    app_post(&m);
}

static void on_reset(int reason)
{
    /* NimBLE host task: hand it to the core task, which owns kbd_core_t */
    ESP_LOGE(TAG, "host reset, reason %d", reason);
    post(MSG_BLE_RESET, 0, (uint8_t)reason, 0, NULL);
}

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(1); /* make sure a random address can be used */
    if (rc != 0) {
        ESP_LOGW(TAG, "ensure_addr: %d", rc);
    }
    if (synced_cb) {
        synced_cb();
        synced_cb = NULL; /* first sync only starts the core */
    } else {
        post(MSG_ADV_ENDED, 0, 0, 0, NULL); /* after a stack reset: restart advertising */
    }
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_hid_init(void (*on_synced)(void))
{
    synced_cb = on_synced;
    ESP_ERROR_CHECK(nimble_port_init());
    ble_npl_callout_init(&itvl_timer, nimble_port_get_dflt_eventq(), itvl_check, NULL);

    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_KEYBOARD_ONLY;
    /* Exchange LTKs and identity keys; ours carries the profile's static address. */
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ESP_ERROR_CHECK(hid_gatt_init() == 0 ? ESP_OK : ESP_FAIL);
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
}

/* ------------------------------------------------------------------ advertising */

void ble_hid_adv_stop(void)
{
    if (ble_gap_adv_active()) {
        ble_gap_adv_stop();
    }
}

bool ble_hid_adv_start(const kbd_addr_t *own, bool discoverable, const char *name,
                       uint8_t pair_method)
{
    ble_hid_adv_stop();

    int rc = ble_hs_id_set_rnd(own->val);
    if (rc != 0) {
        ESP_LOGE(TAG, "set_rnd failed: %d", rc);
        return false;
    }
    ble_svc_gap_device_name_set(name);

    bool passkey = pair_method == KBD_PAIR_METHOD_PASSKEY;
    ble_hs_cfg.sm_io_cap = passkey ? BLE_HS_IO_KEYBOARD_ONLY : BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_mitm = passkey;

    struct ble_hs_adv_fields f = {0};
    f.flags = BLE_HS_ADV_F_BREDR_UNSUP | (discoverable ? BLE_HS_ADV_F_DISC_GEN : 0);
    f.appearance = 0x03C1; /* keyboard */
    f.appearance_is_present = 1;
    f.uuids16 = (ble_uuid16_t[]){BLE_UUID16_INIT(0x1812)};
    f.num_uuids16 = 1;
    f.uuids16_is_complete = 1;
    size_t nlen = strlen(name);
    if (nlen <= 18) { /* 31 - flags(3) - appearance(4) - uuid(4) - header(2) */
        f.name = (const uint8_t *)name;
        f.name_len = (uint8_t)nlen;
        f.name_is_complete = 1;
    }
    rc = ble_gap_adv_set_fields(&f);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv_set_fields: %d", rc);
        return false;
    }
    struct ble_hs_adv_fields sr = {0};
    sr.name = (const uint8_t *)name;
    sr.name_len = (uint8_t)nlen;
    sr.name_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&sr);
    if (rc != 0) {
        ESP_LOGW(TAG, "adv_rsp_set_fields: %d", rc);
    }

    struct ble_gap_adv_params p = {0};
    p.conn_mode = BLE_GAP_CONN_MODE_UND;
    p.disc_mode = discoverable ? BLE_GAP_DISC_MODE_GEN : BLE_GAP_DISC_MODE_NON;
    p.itvl_min = BLE_GAP_ADV_ITVL_MS(20);
    p.itvl_max = BLE_GAP_ADV_ITVL_MS(30);
    rc = ble_gap_adv_start(BLE_OWN_ADDR_RANDOM, NULL, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv_start: %d", rc);
        return false;
    }
    ESP_LOGI(TAG, "advertising as %02X:%02X:%02X:%02X:%02X:%02X (%s)", own->val[5], own->val[4],
             own->val[3], own->val[2], own->val[1], own->val[0],
             discoverable ? "discoverable" : "reconnect only");
    return true;
}

/* ------------------------------------------------------------------ operations */

void ble_hid_disconnect(uint16_t conn)
{
    int rc = ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    if (rc == BLE_HS_ENOTCONN) {
        post(MSG_DISCONNECTED, conn, 0, 0, NULL);
    }
}

int ble_hid_send_keyboard(uint16_t conn, const uint8_t report[8])
{
    return hid_gatt_notify_keyboard(conn, report);
}

int ble_hid_send_consumer(uint16_t conn, uint16_t usage)
{
    return hid_gatt_notify_consumer(conn, usage);
}

void ble_hid_passkey_reply(uint16_t conn, bool accept, uint32_t passkey)
{
    if (!accept) {
        ble_gap_terminate(conn, BLE_ERR_AUTH_FAIL);
        return;
    }
    struct ble_sm_io io = {.action = BLE_SM_IOACT_INPUT, .passkey = passkey};
    int rc = ble_sm_inject_io(conn, &io);
    if (rc != 0) {
        ESP_LOGW(TAG, "inject passkey: %d", rc);
    }
}

void ble_hid_delete_bond(const kbd_addr_t *peer)
{
    ble_addr_t a = {.type = peer->type};
    memcpy(a.val, peer->val, 6);
    int rc = ble_store_util_delete_peer(&a);
    if (rc != 0 && rc != BLE_HS_ENOENT) {
        ESP_LOGW(TAG, "delete bond: %d", rc);
    }
}

/* ------------------------------------------------------------------ GAP events */

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    struct ble_gap_conn_desc d;
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status != 0) {
            ESP_LOGW(TAG, "connect failed: %d", ev->connect.status);
            post(MSG_ADV_ENDED, 0, 0, 0, NULL);
            break;
        }
        hid_gatt_reset_conn();
        itvl_reset();
        if (ble_gap_conn_find(ev->connect.conn_handle, &d) == 0) {
            post(MSG_CONNECTED, ev->connect.conn_handle, 0, 0, &d.peer_id_addr);
        }
        /* HOGP: ask the host to (re)encrypt right away */
        ble_gap_security_initiate(ev->connect.conn_handle);
        break;

    case BLE_GAP_EVENT_DISCONNECT:
        hid_gatt_reset_conn();
        itvl_reset();
        post(MSG_DISCONNECTED, ev->disconnect.conn.conn_handle,
             (uint8_t)(ev->disconnect.reason & 0xFF), 0, NULL);
        break;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        post(MSG_ADV_ENDED, 0, 0, 0, NULL);
        break;

    case BLE_GAP_EVENT_ENC_CHANGE:
        if (ble_gap_conn_find(ev->enc_change.conn_handle, &d) != 0) {
            break;
        }
        if (ev->enc_change.status == 0) {
            post(MSG_ENCRYPTED, ev->enc_change.conn_handle, 1, 0, &d.peer_id_addr);
            request_itvl(ev->enc_change.conn_handle, ITVL_OK);
        } else {
            post(MSG_ENCRYPTED, ev->enc_change.conn_handle, 0,
                 (uint8_t)(ev->enc_change.status & 0xFF), &d.peer_id_addr);
        }
        break;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (hid_gatt_on_subscribe(ev->subscribe.conn_handle, ev->subscribe.attr_handle,
                                  ev->subscribe.cur_notify)) {
            post(MSG_SUBSCRIBED, ev->subscribe.conn_handle, hid_gatt_kbd_notify_enabled(), 0,
                 NULL);
            if (hid_gatt_kbd_notify_enabled()) {
                itvl_arm(ev->subscribe.conn_handle);
            }
        }
        break;

    case BLE_GAP_EVENT_PASSKEY_ACTION:
        if (ev->passkey.params.action == BLE_SM_IOACT_INPUT) {
            post(MSG_PASSKEY_REQ, ev->passkey.conn_handle, 0, 0, NULL);
        } else {
            ESP_LOGW(TAG, "unsupported passkey action %d", ev->passkey.params.action);
        }
        break;

    case BLE_GAP_EVENT_REPEAT_PAIRING:
        /* A host we have a bond with wants to pair again (it lost its keys). Allow it
         * only while the pairing window is open; otherwise keep the old bond. */
        if (pairing_open && ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) {
            ble_store_util_delete_peer(&d.peer_id_addr);
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }
        return BLE_GAP_REPEAT_PAIRING_IGNORE;

    case BLE_GAP_EVENT_CONN_UPDATE:
        if (ble_gap_conn_find(ev->conn_update.conn_handle, &d) == 0) {
            ESP_LOGI(TAG, "conn params: itvl %.2f ms, latency %d, timeout %d ms (status %d)",
                     d.conn_itvl * 1.25, d.conn_latency, d.supervision_timeout * 10,
                     ev->conn_update.status);
            /* refused, or the host slowed the link down later */
            if (hid_gatt_kbd_notify_enabled() && d.conn_itvl > ITVL_OK) {
                itvl_arm(ev->conn_update.conn_handle);
            }
        }
        break;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGD(TAG, "mtu %d", ev->mtu.value);
        break;

    default:
        break;
    }
    return 0;
}
