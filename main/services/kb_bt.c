#include "kb_bt.h"
#include "app_kb.h"
#include "store.h"
#include "kb_hid_desc.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "os/os_mbuf.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_att.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "services/dis/ble_svc_dis.h"

#include <string.h>
#include <stdio.h>
#include <stdint.h>

extern void ble_store_config_init(void);
static const char *KLOG = "KB_BT";
static const ble_uuid16_t UH = BLE_UUID16_INIT(0x1812);
static const ble_uuid16_t UM = BLE_UUID16_INIT(0x2A4B);
static const ble_uuid16_t UR = BLE_UUID16_INIT(0x2A4D);
static const ble_uuid16_t RR = BLE_UUID16_INIT(0x2908);
static const ble_uuid16_t XR = BLE_UUID16_INIT(0x2907);
static const ble_uuid16_t IH = BLE_UUID16_INIT(0x2A4A);
static const ble_uuid16_t CK = BLE_UUID16_INIT(0x2A4C);
static const ble_uuid16_t PR = BLE_UUID16_INIT(0x2A4E);

static uint8_t b_k[8], b_c[2], b_m[4];
static uint8_t info_b[4] = { 0x11, 0x01, 0, 1 };
static uint8_t mode_b = 1;
static uint8_t rd_k[2] = { 1, 1 }, rd_c[2] = { 2, 1 }, rd_m[2] = { 3, 1 }, rd_x[2] = { 0x0A, 0x18 };

static struct ble_gatt_dsc_def ds_map[2], ds_r0[2], ds_r1[2], ds_r2[2];
static struct ble_gatt_chr_def CH[8];
static struct ble_gatt_svc_def SV[2];

static uint16_t handle_kb, handle_con, handle_ms;
static volatile bool ok_kb, ok_con, ok_ms;
static bool conn_secure;

static bool bt_started;
static volatile bool bt_want;
static TaskHandle_t host_task;
static SemaphoreHandle_t host_sem;
static uint8_t addr_type;
static volatile uint16_t peer_h = 0xFFFFu;

static volatile bool scan_on;
static kb_bt_scan_item_cb scan_cb;
static void *scan_ptr;

static char adv_name[24] = "KeyBox";

static int gap_cb(struct ble_gap_event *ev, void *arg);
static void adv_start(void);

static int read_k(uint16_t a, uint16_t b, struct ble_gatt_access_ctxt *x, void *u) {
    (void)a; (void)b; (void)u;
    return os_mbuf_append(x->om, b_k, 8) == 0 ? 0 : BLE_HS_ENOMEM;
}
static int read_c(uint16_t a, uint16_t b, struct ble_gatt_access_ctxt *x, void *u) {
    (void)a; (void)b; (void)u;
    return os_mbuf_append(x->om, b_c, 2) == 0 ? 0 : BLE_HS_ENOMEM;
}
static int read_m(uint16_t a, uint16_t b, struct ble_gatt_access_ctxt *x, void *u) {
    (void)a; (void)b; (void)u;
    return os_mbuf_append(x->om, b_m, 4) == 0 ? 0 : BLE_HS_ENOMEM;
}
static int read_map(uint16_t a, uint16_t b, struct ble_gatt_access_ctxt *x, void *u) {
    (void)a; (void)b; (void)u;
    return os_mbuf_append(x->om, KB_HID_REPORT_MAP, sizeof(KB_HID_REPORT_MAP)) == 0 ? 0 : BLE_HS_ENOMEM;
}
static int read_info(uint16_t a, uint16_t b, struct ble_gatt_access_ctxt *x, void *u) {
    (void)a; (void)b; (void)u;
    return os_mbuf_append(x->om, info_b, 4) == 0 ? 0 : BLE_HS_ENOMEM;
}
static int read_protoco(uint16_t a, uint16_t b, struct ble_gatt_access_ctxt *x, void *u) {
    (void)a; (void)b; (void)u;
    if (x->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        return os_mbuf_append(x->om, &mode_b, 1) == 0 ? 0 : BLE_HS_ENOMEM;
    }
    int r = os_mbuf_copydata(x->om, 0, 1, &mode_b);
    return r == 0 ? 0 : BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
}
static int noop_write_cb(uint16_t a, uint16_t b, struct ble_gatt_access_ctxt *x, void *u) {
    (void)a; (void)b; (void)x; (void)u;
    return 0;
}
static int read_d22(uint16_t a, uint16_t b, struct ble_gatt_access_ctxt *x, void *u) {
    (void)a; (void)b;
    return os_mbuf_append(x->om, (const uint8_t *)u, 2) == 0 ? 0 : BLE_HS_ENOMEM;
}

static void set_chr(int idx, const ble_uuid_t *u, uint32_t flags, ble_gatt_access_fn *cb,
                    uint16_t *hptr, struct ble_gatt_dsc_def *ds) {
    CH[idx].uuid = u;
    CH[idx].flags = flags;
    CH[idx].access_cb = cb;
    CH[idx].arg = NULL;
    CH[idx].val_handle = hptr;
    CH[idx].descriptors = ds;
}
static void set_dsc(struct ble_gatt_dsc_def *d, const ble_uuid_t *u, ble_gatt_access_fn *cb, uint8_t val[2]) {
    memset(d, 0, sizeof(struct ble_gatt_dsc_def) * 2);
    d[0].uuid = u;
    d[0].att_flags = BLE_ATT_F_READ;
    d[0].access_cb = cb;
    d[0].arg = val;
}

static uint16_t dummy_h1, dummy_h2, dummy_h3, dummy_h4;

static int install_hid_gatt(void) {
    memset(CH, 0, sizeof(CH));
    memset(SV, 0, sizeof(SV));

    set_dsc(ds_map, &XR.u,  read_d22, rd_x);
    set_dsc(ds_r0,  &RR.u,  read_d22, rd_k);
    set_dsc(ds_r1,  &RR.u,  read_d22, rd_c);
    set_dsc(ds_r2,  &RR.u,  read_d22, rd_m);

    set_chr(0, &UM.u, BLE_GATT_CHR_F_READ, read_map, &dummy_h1, ds_map);
    set_chr(1, &IH.u, BLE_GATT_CHR_F_READ, read_info, &dummy_h2, NULL);

    uint32_t rf = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY;
    set_chr(2, &UR.u, rf, read_k,   &handle_kb, ds_r0);
    set_chr(3, &UR.u, rf, read_c,   &handle_con, ds_r1);
    set_chr(4, &UR.u, rf, read_m,   &handle_ms, ds_r2);

    set_chr(5, &PR.u, BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP, read_protoco, &dummy_h3, NULL);
    set_chr(6, &CK.u, BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP, noop_write_cb, &dummy_h4, NULL);
    // CH[7] stays zero terminator.

    SV[0].type = BLE_GATT_SVC_TYPE_PRIMARY;
    SV[0].uuid = &UH.u;
    SV[0].characteristics = CH;
    int rc = ble_gatts_count_cfg(SV);
    if (rc != 0) return rc;
    return ble_gatts_add_svcs(SV);
}

static esp_timer_handle_t safe_timer;
static uint16_t safe_conn = 0xFFFFu;

static void safe_kick(void *ptr) {
    (void)ptr;
    if (bt_started && safe_conn != 0xFFFFu && peer_h == safe_conn && !conn_secure) {
        int rc = ble_gap_security_initiate(peer_h);
        ESP_LOGI(KLOG, "HID pairing initiation rc=%d", rc);
    }
}

static void adv_start(void) {
    if (!bt_started || !bt_want) return;
    struct ble_hs_adv_fields adv;
    memset(&adv, 0, sizeof(adv));
    adv.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    adv.uuids16 = &UH;
    adv.num_uuids16 = 1;
    adv.uuids16_is_complete = 1;
    adv.name = (const uint8_t *)adv_name;
    adv.name_len = (uint8_t)strlen(adv_name);
    adv.name_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&adv);
    if (rc != 0) {
        ESP_LOGE(KLOG, "adv_set_fields failed %d", rc);
        return;
    }
    struct ble_gap_adv_params ap;
    memset(&ap, 0, sizeof(ap));
    ap.conn_mode = BLE_GAP_CONN_MODE_UND;
    ap.disc_mode = BLE_GAP_DISC_MODE_GEN;
    ap.itvl_min = 0x20;
    ap.itvl_max = 0x40;
    rc = ble_gap_adv_start(addr_type, NULL, BLE_HS_FOREVER, &ap, gap_cb, NULL);
    if (rc != 0) ESP_LOGW(KLOG, "advertising start rc=%d", rc);
}

static void scan_restart(void) {
    if (!scan_on || !bt_started) return;
    struct ble_gap_disc_params dp;
    memset(&dp, 0, sizeof(dp));
    dp.itvl = 160;
    dp.window = 64;
    dp.passive = 1;
    dp.filter_duplicates = 0;
    int rc = ble_gap_disc(addr_type, 6000, &dp, gap_cb, NULL);
    if (rc == 0) return;
    if (rc == BLE_HS_EBUSY) ESP_LOGI(KLOG, "BLE scan already running");
    else ESP_LOGE(KLOG, "ble_gap_disc rc=%d", rc);
}

static int recv_adv_name(const uint8_t *d, uint8_t len, char *out, size_t cap) {
    size_t pos = 0;
    out[0] = 0;
    while (pos < len) {
        uint8_t adv_len = d[pos];
        if (adv_len == 0 || pos + 1 + adv_len > len) break;
        uint8_t kind = d[pos + 1];
        if ((kind == 0x09 || kind == 0x08) && adv_len > 1) {
            size_t n = adv_len - 1;
            if (n >= cap) {
                n = cap - 1;
                while (n > 0 && (d[pos + 2 + n] & 0xC0u) == 0x80u) n--;
            }
            memcpy(out, d + pos + 2, n);
            out[n] = 0;
            return (int)n;
        }
        pos += 1 + adv_len;
    }
    return 0;
}

static void handle_subscribe(struct ble_gap_event *ev) {
    uint16_t ah = ev->subscribe.attr_handle;
    uint8_t on = ev->subscribe.cur_notify;
    if (ah == handle_kb) { ok_kb = on != 0; ESP_LOGI(KLOG, "KB notify sub=%u", (unsigned)on); }
    else if (ah == handle_con) { ok_con = on != 0; ESP_LOGI(KLOG, "CC notify sub=%u", (unsigned)on); }
    else if (ah == handle_ms) { ok_ms = on != 0; ESP_LOGI(KLOG, "MS notify sub=%u", (unsigned)on); }
}

static int gap_cb(struct ble_gap_event *ev, void *arg) {
    (void)arg;
    if (!ev) return 0;
    switch (ev->type) {
        case BLE_GAP_EVENT_CONNECT:
            if (ev->connect.status == 0) {
                peer_h = ev->connect.conn_handle;
                conn_secure = false;
                ok_kb = ok_con = ok_ms = false;
                safe_conn = peer_h;
                if (safe_timer) {
                    esp_timer_stop(safe_timer);
                    esp_timer_start_once(safe_timer, 350000);
                }
                ESP_LOGI(KLOG, "BLE link connected handle=%u", (unsigned)peer_h);
            } else if (bt_want) {
                adv_start();                         // the attempt failed and stopped advertising
            }
            return 0;

        case BLE_GAP_EVENT_DISCONNECT:
            ESP_LOGI(KLOG, "BLE link disconnected reason=0x%x", ev->disconnect.reason);
            peer_h = 0xFFFFu;
            safe_conn = 0xFFFFu;
            conn_secure = false;
            ok_kb = ok_con = ok_ms = false;
            if (bt_want) adv_start();
            return 0;

        case BLE_GAP_EVENT_ENC_CHANGE:
            conn_secure = (ev->enc_change.status == 0);
            ESP_LOGI(KLOG, "Encryption change status=%d", ev->enc_change.status);
            return 0;

        case BLE_GAP_EVENT_SUBSCRIBE:
            handle_subscribe(ev);
            return 0;

        case BLE_GAP_EVENT_REPEAT_PAIRING: {
            struct ble_gap_conn_desc desc;
            memset(&desc, 0, sizeof(desc));
            if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &desc) == 0) {
                ESP_LOGW(KLOG, "Repeat pairing: replacing stale peer bond");
                ble_store_util_delete_peer(&desc.peer_id_addr);
            }
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }

        case BLE_GAP_EVENT_ADV_COMPLETE:
            if (bt_want) adv_start();
            return 0;

        case BLE_GAP_EVENT_DISC:
            if (scan_on && scan_cb) {
                char nm[28];
                uint8_t len_d = ev->disc.length_data;
                int written = len_d ? recv_adv_name(ev->disc.data, len_d, nm, sizeof(nm)) : 0;
                if (written <= 0) nm[0] = 0;
                scan_cb(ev->disc.addr.val, ev->disc.addr.type, ev->disc.rssi, nm, scan_ptr);
            }
            return 0;

        case BLE_GAP_EVENT_DISC_COMPLETE:
            if (scan_on) scan_restart();
            return 0;

        default:
            return 0;
    }
}

static void on_reset_cb(int reason) {
    conn_secure = false;
    ESP_LOGW(KLOG, "BLE stack reset event=%d", reason);
}

static void on_sync_cb(void) {
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) rc = ble_hs_id_infer_auto(0, &addr_type);
    ESP_LOGI(KLOG, "NimBLE sync initialized addr_type=%u", (unsigned)addr_type);
    if (rc == 0 && bt_want) adv_start();
    if (scan_on) scan_restart();
}

static void host_task_func(void *p) {
    (void)p;
    nimble_port_run();
    if (host_sem) xSemaphoreGive(host_sem);
    for (;;) vTaskSuspend(NULL);
}

void kb_bt_init_static(void) {
    if (!safe_timer) {
        esp_timer_create_args_t args = { 0 };
        args.callback = safe_kick;
        args.arg = NULL;
        args.dispatch_method = ESP_TIMER_TASK;
        args.name = "bt_sec";
        esp_timer_create(&args, &safe_timer);
    }
}

esp_err_t kb_bt_start(const char *advertised_name) {
    kb_bt_init_static();
    if (bt_started) return ESP_OK;

    char bn[25] = {0};
    store_btname(bn, sizeof(bn));
    const char *chosen = (advertised_name && advertised_name[0]) ? advertised_name : bn;
    size_t off = strlen(chosen);
    if (off > 16) {                                  // longer names do not fit in the advertisement
        off = 16;
        while (off > 0 && ((unsigned char)chosen[off] & 0xC0u) == 0x80u) off--;
    }
    if (off == 0) { chosen = "KeyBox"; off = 6; }
    memcpy(adv_name, chosen, off);
    adv_name[off] = 0;

    bt_want = false;
    bt_started = false;
    ESP_LOGI(KLOG, "Pre-nimble_port_init: internal_free=%u largest_int=%u default_free=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)esp_get_free_heap_size());
    esp_err_t e = nimble_port_init();
    if (e != ESP_OK) { ESP_LOGE(KLOG, "nimble_port_init failed %s", esp_err_to_name(e)); return e; }

    ble_hs_cfg.reset_cb = on_reset_cb;
    ble_hs_cfg.sync_cb = on_sync_cb;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_dis_init();
    ble_svc_gap_device_name_set(adv_name);
    ble_svc_gap_device_appearance_set(961);
    ble_svc_dis_manufacturer_name_set("KeyBox");
    ble_svc_dis_model_number_set("AI Passport");
    ble_svc_dis_hardware_revision_set("ESP32-C3");
    ble_svc_dis_firmware_revision_set(KB_FW_VERSION);

    int rc = install_hid_gatt();
    if (rc != 0) {
        ESP_LOGE(KLOG, "install_hid_gatt failed rc=%d", rc);
        nimble_port_deinit();
        return ESP_FAIL;
    }
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_store_config_init();

    if (host_sem) { vSemaphoreDelete(host_sem); host_sem = NULL; }
    host_sem = xSemaphoreCreateBinary();
    if (!host_sem) {
        nimble_port_deinit();
        return ESP_ERR_NO_MEM;
    }
    bt_started = true;
    bt_want = true;
    BaseType_t ok = xTaskCreate(host_task_func, "kb_nimble", 4096, NULL, configMAX_PRIORITIES - 5, &host_task);
    if (ok != pdPASS) {
        bt_started = false;
        bt_want = false;
        vSemaphoreDelete(host_sem);
        host_sem = NULL;
        host_task = NULL;
        nimble_port_deinit();
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void kb_bt_stop(void) {
    if (!bt_started) return;
    bt_want = false;
    scan_on = false;
    if (peer_h != 0xFFFFu) ble_gap_terminate(peer_h, 0x13);
    ble_gap_adv_stop();
    if (safe_timer) esp_timer_stop(safe_timer);
    int st = nimble_port_stop();
    if (st == 0 && host_sem && host_task) {
        if (xSemaphoreTake(host_sem, pdMS_TO_TICKS(2500)) != pdTRUE) {
            ESP_LOGW(KLOG, "host stop semaphore timeout");
        }
    }
    if (host_task) {
        vTaskDelete(host_task);
        host_task = NULL;
    }
    esp_err_t e = nimble_port_deinit();
    if (e != ESP_OK) ESP_LOGE(KLOG, "nimble_port_deinit err %s", esp_err_to_name(e));
    if (host_sem) { vSemaphoreDelete(host_sem); host_sem = NULL; }
    bt_started = false;
    peer_h = 0xFFFFu;
    conn_secure = false;
    ok_kb = ok_con = ok_ms = false;
}

bool kb_bt_is_on(void) { return bt_started; }
bool kb_bt_is_connected(void) { return bt_started && (peer_h != 0xFFFFu); }
bool kb_bt_is_secure(void) { return bt_started && peer_h != 0xFFFFu && conn_secure; }

void kb_bt_disconnect(void) {
    if (peer_h != 0xFFFFu) ble_gap_terminate(peer_h, 0x13);
}

int kb_bt_peer_rssi(void) {
    int8_t rssi_db = 0;
    if (!kb_bt_is_connected()) return 0;
    int r = ble_gap_conn_rssi(peer_h, &rssi_db);
    return r == 0 ? (int)rssi_db : -127;
}

int kb_bt_bond_entries(void) {
    nvs_handle_t h;
    if (nvs_open("nimble_bond", NVS_READONLY, &h) != ESP_OK) return 0;
    size_t used = 0;
    nvs_get_used_entry_count(h, &used);
    nvs_close(h);
    return (int)used;
}

esp_err_t kb_bt_forget_and_restart(void) {
    char nm[25];
    store_btname(nm, sizeof(nm));
    kb_bt_stop();
    nvs_handle_t h;
    if (nvs_open("nimble_bond", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    return kb_bt_start(nm);
}

int kb_bt_send_input_now(int report_kind, const uint8_t *bytes, size_t len) {
    if (!bt_started || peer_h == 0xFFFFu) return -2;
    uint16_t ch = 0;
    if (report_kind == 0) {
        if (!ok_kb || len > 8) return -4;
        memcpy(b_k, bytes, len);
        ch = handle_kb;
    } else if (report_kind == 1) {
        if (!ok_con || len > 2) return -4;
        memcpy(b_c, bytes, len);
        ch = handle_con;
    } else if (report_kind == 2) {
        if (!ok_ms || len > 4) return -4;
        memcpy(b_m, bytes, len);
        ch = handle_ms;
    } else {
        return -1;
    }
    struct os_mbuf *pkt = ble_hs_mbuf_from_flat(bytes, len);
    if (!pkt) return -5;
    int rc = ble_gatts_notify_custom(peer_h, ch, pkt);
    return rc == 0 ? 0 : rc;
}

esp_err_t kb_bt_scan_start(kb_bt_scan_item_cb cb, void *user) {
    scan_cb = cb;
    scan_ptr = user;
    scan_on = true;
    if (!bt_started) return ESP_ERR_INVALID_STATE;
    scan_restart();
    return ESP_OK;
}

void kb_bt_scan_stop(void) {
    scan_cb = NULL;
    scan_ptr = NULL;
    scan_on = false;
    if (bt_started) ble_gap_disc_cancel();
}

bool kb_bt_scan_running(void) { return scan_on; }
