/*
 * Bluetooth LE: one GATT service with two characteristics.
 *
 *   service 8f1c0001-7b2a-4d8e-9a43-63726162c0de
 *     rx    8f1c0002-...  write: host -> display, JSON lines, in chunks of any size
 *     tx    8f1c0003-...  notify: display -> host, JSON lines, chunked to the MTU
 *
 * Both need an encrypted, authenticated link. The first time a laptop connects,
 * the display shows a six-digit code and macOS asks for it; after that the bond
 * is stored on both sides and reconnects need nothing. Up to three laptops can
 * be connected at once; it keeps advertising while there is room.
 */
#include "ble.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#define TAG "ble"
#define SLOTS 3 /* links 1..3; matches CONFIG_BT_NIMBLE_MAX_CONNECTIONS */
#define RX_MAX 2048

void ble_store_config_init(void);

static const ble_uuid128_t SVC_UUID = BLE_UUID128_INIT(
    0xde, 0xc0, 0x62, 0x61, 0x72, 0x63, 0x43, 0x9a, 0x8e, 0x4d, 0x2a, 0x7b, 0x01, 0x00, 0x1c, 0x8f);
static const ble_uuid128_t RX_UUID = BLE_UUID128_INIT(
    0xde, 0xc0, 0x62, 0x61, 0x72, 0x63, 0x43, 0x9a, 0x8e, 0x4d, 0x2a, 0x7b, 0x02, 0x00, 0x1c, 0x8f);
static const ble_uuid128_t TX_UUID = BLE_UUID128_INIT(
    0xde, 0xc0, 0x62, 0x61, 0x72, 0x63, 0x43, 0x9a, 0x8e, 0x4d, 0x2a, 0x7b, 0x03, 0x00, 0x1c, 0x8f);

typedef struct {
    bool used;
    bool subscribed;
    uint16_t conn;
    size_t rx_len;
    bool rx_overflow;
    char rx[RX_MAX];
} slot_t;

static ble_callbacks_t s_cb;
static slot_t s_slots[SLOTS];
static uint16_t s_tx_handle;
static uint8_t s_own_addr_type;
static char s_name[32] = "crab-switcher";
static uint16_t s_pairing_conn = BLE_HS_CONN_HANDLE_NONE;

static int gap_event(struct ble_gap_event *event, void *arg);

static slot_t *slot_for_conn(uint16_t conn)
{
    for (int i = 0; i < SLOTS; i++) {
        if (s_slots[i].used && s_slots[i].conn == conn) {
            return &s_slots[i];
        }
    }
    return NULL;
}

static int link_of(const slot_t *slot)
{
    return 1 + (int)(slot - s_slots);
}

/* ---- GATT ---- */

static void rx_bytes(slot_t *slot, const char *data, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        char c = data[i];
        if (c == '\n' || c == '\r') {
            if (slot->rx_overflow) {
                s_cb.on_line(link_of(slot), "", 0); /* answered with "invalid JSON" */
            } else if (slot->rx_len > 0) {
                s_cb.on_line(link_of(slot), slot->rx, slot->rx_len);
            }
            slot->rx_len = 0;
            slot->rx_overflow = false;
        } else if (slot->rx_len < RX_MAX - 1) {
            slot->rx[slot->rx_len++] = c;
        } else {
            slot->rx_overflow = true;
        }
    }
}

static int chr_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)attr;
    (void)arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        return 0; /* tx reads as empty; it is for notifications */
    }
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    slot_t *slot = slot_for_conn(conn);
    if (!slot) {
        return BLE_ATT_ERR_UNLIKELY;
    }
    char buf[512];
    uint16_t len = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &len) != 0) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    rx_bytes(slot, buf, len);
    return 0;
}

static const struct ble_gatt_svc_def s_services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &SVC_UUID.u,
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                .uuid = &RX_UUID.u,
                .access_cb = chr_access,
                .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC |
                         BLE_GATT_CHR_F_WRITE_AUTHEN,
            },
            {
                .uuid = &TX_UUID.u,
                .access_cb = chr_access,
                .val_handle = &s_tx_handle,
                .flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                         BLE_GATT_CHR_F_READ_AUTHEN,
            },
            {0},
        },
    },
    {0},
};

bool ble_send(int link, const char *text, size_t len)
{
    if (link < 1 || link > SLOTS) {
        return false;
    }
    slot_t *slot = &s_slots[link - 1];
    if (!slot->used || !slot->subscribed) {
        return false;
    }
    uint16_t conn = slot->conn;
    size_t chunk = ble_att_mtu(conn);
    chunk = chunk > 3 ? chunk - 3 : 20;
    char *line = malloc(len + 1);
    if (!line) {
        return false;
    }
    memcpy(line, text, len);
    line[len] = '\n';
    bool ok = true;
    for (size_t off = 0; ok && off < len + 1; off += chunk) {
        size_t n = len + 1 - off < chunk ? len + 1 - off : chunk;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(line + off, n);
        ok = om && ble_gatts_notify_custom(conn, s_tx_handle, om) == 0; /* the stack frees om */
    }
    free(line);
    return ok;
}

/* ---- GAP ---- */

static void advertise(void)
{
    int used = 0;
    for (int i = 0; i < SLOTS; i++) {
        used += s_slots[i].used;
    }
    if (used >= SLOTS || ble_gap_adv_active()) {
        return;
    }
    struct ble_hs_adv_fields fields = {0};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &SVC_UUID;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "adv fields: %d", rc);
        return;
    }
    struct ble_hs_adv_fields rsp = {0};
    rsp.name = (const uint8_t *)s_name;
    rsp.name_len = strlen(s_name);
    rsp.name_is_complete = 1;
    ble_gap_adv_rsp_set_fields(&rsp);

    /* Slow-ish advertising: reconnecting takes a moment longer, the battery lasts longer. */
    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
        .itvl_min = BLE_GAP_ADV_ITVL_MS(200),
        .itvl_max = BLE_GAP_ADV_ITVL_MS(400),
    };
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "adv start: %d", rc);
    }
}

/* Within Apple's accessory guidelines; a longer interval plus peripheral latency saves power. */
static void relax_connection(uint16_t conn)
{
    struct ble_gap_upd_params params = {
        .itvl_min = BLE_GAP_CONN_ITVL_MS(30),
        .itvl_max = BLE_GAP_CONN_ITVL_MS(60),
        .latency = 4,
        .supervision_timeout = BLE_GAP_SUPERVISION_TIMEOUT_MS(5000),
    };
    ble_gap_update_params(conn, &params);
}

static void pairing_done(uint16_t conn, bool ok)
{
    if (s_pairing_conn == conn) {
        s_pairing_conn = BLE_HS_CONN_HANDLE_NONE;
        if (s_cb.on_paired) {
            s_cb.on_paired(ok);
        }
    }
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            slot_t *slot = NULL;
            for (int i = 0; i < SLOTS && !slot; i++) {
                if (!s_slots[i].used) {
                    slot = &s_slots[i];
                }
            }
            if (!slot) {
                ble_gap_terminate(event->connect.conn_handle, BLE_ERR_CONN_LIMIT);
            } else {
                memset(slot, 0, sizeof(*slot));
                slot->used = true;
                slot->conn = event->connect.conn_handle;
            }
        }
        advertise();
        return 0;

    case BLE_GAP_EVENT_DISCONNECT: {
        uint16_t conn = event->disconnect.conn.conn_handle;
        pairing_done(conn, false);
        slot_t *slot = slot_for_conn(conn);
        if (slot) {
            int link = link_of(slot);
            slot->used = false;
            slot->subscribed = false;
            if (s_cb.on_closed) {
                s_cb.on_closed(link);
            }
        }
        advertise();
        return 0;
    }

    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        return 0;

    case BLE_GAP_EVENT_ENC_CHANGE:
        pairing_done(event->enc_change.conn_handle, event->enc_change.status == 0);
        if (event->enc_change.status == 0) {
            relax_connection(event->enc_change.conn_handle);
        }
        return 0;

    case BLE_GAP_EVENT_PASSKEY_ACTION:
        if (event->passkey.params.action == BLE_SM_IOACT_DISP) {
            struct ble_sm_io io = {
                .action = BLE_SM_IOACT_DISP,
                .passkey = esp_random() % 1000000,
            };
            s_pairing_conn = event->passkey.conn_handle;
            if (s_cb.on_passkey) {
                s_cb.on_passkey(io.passkey);
            }
            ble_sm_inject_io(event->passkey.conn_handle, &io);
        }
        return 0;

    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        /* The laptop lost its bond (e.g. "Forget this device") and pairs again: let it. */
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
            ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == s_tx_handle) {
            slot_t *slot = slot_for_conn(event->subscribe.conn_handle);
            if (slot) {
                slot->subscribed = event->subscribe.cur_notify;
            }
        }
        return 0;

    default:
        return 0;
    }
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    uint8_t addr[6] = {0};
    ble_hs_id_copy_addr(s_own_addr_type, addr, NULL);
    snprintf(s_name, sizeof(s_name), "crab-switcher-%02X%02X", addr[1], addr[0]);
    ble_svc_gap_device_name_set(s_name);
    advertise();
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "stack reset: %d", reason);
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_start(const ble_callbacks_t *callbacks)
{
    s_cb = *callbacks;
    if (nimble_port_init() != ESP_OK) {
        ESP_LOGE(TAG, "nimble init failed");
        return;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr; /* bond list full: drop the oldest */
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    if (ble_gatts_count_cfg(s_services) != 0 || ble_gatts_add_svcs(s_services) != 0) {
        ESP_LOGE(TAG, "gatt setup failed");
        return;
    }
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
}

const char *ble_name(void)
{
    return s_name;
}
