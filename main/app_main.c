#include "app_kb.h"
#include "kb_input.h"
#include "ui_core.h"
#include "ui_live_api.h"

#include "store.h"
#include "kb_bt.h"
#include "radio_mgr.h"
#include "hid_engine.h"
#include "audio_kit.h"
#include "net_tools.h"
#include "mac_link.h"
#include "senses.h"
#include "ssh_key.h"
#include "wake_time.h"
#include "serial_proto.h"

#include "bsp_display.h"
#include "bsp_button.h"
#include "bsp_pins.h"
#include "bsp_battery.h"
#include "bsp_i2c.h"
#include "bsp_audio.h"

#include "lvgl.h"

#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "nvs.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_random.h"
#include "esp_sleep.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_err.h"

#include <stdio.h>
#include <time.h>
#include <string.h>

static const char *ATAG = "KeyBox_APP";



typedef struct {
    uint8_t btn;
    uint8_t ev;   // BSP_BTN_PRESS (0) or BSP_BTN_RELEASE (4) only
} raw_btn_msg_t;

static QueueHandle_t s_btn_queue;
static kb_input_t s_kin;
static volatile int s_req_queue_busy;
static int s_req_list[16];
static volatile int s_req_count;
static portMUX_TYPE s_req_mux = portMUX_INITIALIZER_UNLOCKED;

static uint32_t ms_now(void) {
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

const char *app_keybox_fw_version(void) {
    return KB_FW_VERSION;
}

void app_keybox_post_request(int req_id) {
    if (req_id <= 0) return;
    taskENTER_CRITICAL(&s_req_mux);
    for (int i = 0; i < s_req_count; i++) {
        if (s_req_list[i] == req_id) { taskEXIT_CRITICAL(&s_req_mux); return; } // de-duplicate repeated clicks
    }
    if (s_req_count < 16) {
        s_req_list[s_req_count++] = req_id;
        s_req_queue_busy = 1;
    }
    taskEXIT_CRITICAL(&s_req_mux);
}

static bool take_next_request(int *out_id) {
    bool got = false;
    taskENTER_CRITICAL(&s_req_mux);
    if (s_req_count > 0) {
        int one = s_req_list[0];
        for (int i = 1; i < s_req_count; i++) s_req_list[i - 1] = s_req_list[i];
        s_req_count--;
        *out_id = one;
        got = true;
        s_req_queue_busy = (s_req_count > 0);
    }
    taskEXIT_CRITICAL(&s_req_mux);
    return got;
}

static void on_bsp_button(bsp_btn_t btn, bsp_btn_ev_t ev, void *user) {
    (void)user;
    // Rule from BSP guide: runs in shared esp_timer TASK -> bounded non-blocking enqueue only.
    if (ev != BSP_BTN_PRESS && ev != BSP_BTN_RELEASE) return;
    if (!s_btn_queue) return;
    raw_btn_msg_t m = { (uint8_t)btn, (uint8_t)ev };
    (void)xQueueSend(s_btn_queue, &m, 0); // esp_timer callback is a task, never call ISR API
}

static uint32_t s_web_pin_u32 = 0;
volatile uint32_t g_remote_ui_jump = 0;
volatile uint32_t g_remote_ui_btn_event = 0;  // atomic {param16, page16} jump request set by serial CLI

// Expose current local HTTP session PIN for UI debug docs; never secrets (it IS shown on screen).
uint32_t app_keybox_web_pin(void) { return s_web_pin_u32; }

static int s_hotspot = KB_HOTSPOT_OFF;
int app_keybox_hotspot_state(void) { return s_hotspot; }

static void stop_web_if_running(void) {
    if (net_web_running()) {
        net_web_stop();
        vTaskDelay(pdMS_TO_TICKS(80));
    }
}

static void drain_audio_activity(void) {
    audio_kit_mic_close();   // coordinated worker-owned close up to <=950ms, leaves ES8311 sleeping
    audio_kit_morse_stop();  // cancels melodies and suspends codec on worker cleanly
    vTaskDelay(pdMS_TO_TICKS(80));
}

static bool s_web_tried;       // one start per connection
static bool s_web_off;         // switched off by hand

static void start_web_when_connected(uint32_t now) {
    if (s_hotspot != KB_HOTSPOT_OFF || ui_is_dark() || g_ui.page == PG_WAKE) return;
    if (!radio_wifi_connected()) { s_web_tried = false; return; }
    if (s_web_tried || s_web_off) return;
    s_web_tried = true;
    if (net_web_running()) return;          // the network only went away for a moment
    char ip[24], msg[64];
    radio_wifi_ip(ip, sizeof(ip));
    uint32_t pin = 100000u + (uint32_t)(esp_random() % 900000u);
    esp_err_t e = net_web_start(pin);
    if (e != ESP_OK) {
        ESP_LOGW(ATAG, "net_web_start failed: %s", esp_err_to_name(e));
        ui_toast(T("Wi-Fi is on, but the web page did not start", "Wi-Fi 已连接，但网页没有启动"), true, now);
        return;
    }
    s_web_pin_u32 = pin;
    audio_kit_beep(880, 80);
    snprintf(msg, sizeof(msg), T("Wi-Fi connected, %s", "Wi-Fi 已连接，%s"), ip);
    ui_toast(msg, false, now);
    (void)net_tools_sync_now(true);
}

static void switch_boot_to_stock_factory(void) {
    const esp_partition_t *p = esp_partition_find_first(ESP_PARTITION_TYPE_APP,
                                                       ESP_PARTITION_SUBTYPE_APP_FACTORY,
                                                       "factory");
    if (!p || p->address != 0x10000u) {
        ESP_LOGE(ATAG, "Original factory partition not found at 0x10000 — aborting safely");
        ui_toast(T("The original firmware was not found", "没有找到原厂系统"), true, ms_now());
        return;
    }
    ESP_LOGI(ATAG, "ota_set_boot_partition(factory@0x%06X, %u B) — app never erased", (unsigned)p->address, (unsigned)p->size);
    // Flush toast/LVGL before reboot so the user sees the switch confirmation.
    ui_toast(T("Starting the original firmware", "正在启动原厂系统"), false, ms_now());
    for (int i = 0; i < 10; i++) {
        ui_tick(ms_now());
        vTaskDelay(pdMS_TO_TICKS(40));
    }
    esp_err_t e = esp_ota_set_boot_partition(p);
    if (e != ESP_OK) {
        ESP_LOGE(ATAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(e));
        ui_toast(T("The original firmware did not pass its check", "原厂系统校验没有通过"), true, ms_now());
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(80));
    esp_restart();
}

static void say_good_night(void) {
    char at[8], msg[80];
    alarm_time_text(at);
    snprintf(msg, sizeof(msg), alarm_due_s() ? T("Good night. The alarm is at %s", "晚安，闹钟 %s 响") : T("Good night. Any button wakes me", "晚安，按任意键唤醒"), at);
    ui_toast(msg, false, ms_now());
    for (uint32_t from = ms_now(); ms_now() - from < 1500u;) {
        ui_tick(ms_now());
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

static void enter_terminal_deep_sleep(void) {
    uint32_t nap = 0;
    if (alarm_due_s()) {
        nap = wake_nap(alarm_light_s());
        if (!nap) {
            ui_toast(T("The alarm is due soon, so I stay awake", "闹钟快响了，我先不睡"), false, ms_now());
            return;
        }
    }
    if (!ui_is_dark()) say_good_night();

    drain_audio_activity();
    stop_web_if_running();
    radio_all_off();   // cleanly stops BLE HID stack and Wi-Fi stack

    // Refuse sleeping with key held so low-level GPIO0 wake condition is not armed under our own finger.
    for (int attempt = 0; attempt < 40; attempt++) {
        int mv = bsp_button_read_mv();
        if (mv >= BSP_BTN_MV_RELEASED_MIN) break;
        vTaskDelay(pdMS_TO_TICKS(80));
    }

    esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    if (nap) ESP_ERROR_CHECK_WITHOUT_ABORT(esp_sleep_enable_timer_wakeup((uint64_t)nap * 1000000ULL));

    int level = 0;
    esp_err_t berr = bsp_button_prepare_deep_sleep(&level);
    if (berr != ESP_OK) {
        ESP_LOGE(ATAG, "button handoff failure %s -> restart for recovery", esp_err_to_name(berr));
        esp_restart();
        return;
    }
    (void)level;

    esp_deep_sleep_enable_gpio_wakeup(1ULL << BSP_BTN_GPIO, ESP_GPIO_WAKEUP_GPIO_LOW);
    (void)bsp_battery_sleep();
    (void)bsp_audio_sleep();
    (void)bsp_audio_prepare_deep_sleep();
    (void)bsp_i2c_prepare_deep_sleep();

    if (!bsp_lvgl_lock(1000)) {
        ESP_LOGE(ATAG, "LVGL lock acquire failed pre-deep sleep — restarting");
        esp_restart();
        return;
    }
    (void)bsp_display_prepare_deep_sleep();  // terminal; keep LVGL lock held until deep sleep
    ESP_LOGI(ATAG, "Entering deep sleep");
    esp_deep_sleep_start();

    esp_restart();
}

static void enter_ap_setup_mode(void) {
    if (g_ui.page != PG_PHONE_SETUP) {
        ui_open_from_item(PG_PHONE_SETUP, 0);        // the page asks for the hotspot itself
        return;
    }
    if (s_hotspot == KB_HOTSPOT_ON) return;
    drain_audio_activity();
    stop_web_if_running();

    const uint32_t pin = 100000u + (uint32_t)(esp_random() % 900000u);
    esp_err_t e = radio_wifi_start_ap_wizard();
    vTaskDelay(pdMS_TO_TICKS(250));
    if (e == ESP_OK) e = net_web_start(pin);
    if (e == ESP_OK) s_web_pin_u32 = pin;
    s_hotspot = e == ESP_OK ? KB_HOTSPOT_ON : KB_HOTSPOT_FAILED;
    ESP_LOGI(ATAG, "Phone setup hotspot %s: %s", radio_ap_ssid(), esp_err_to_name(e));
}

// The radio is about to change: leave the QR page without letting it ask for Bluetooth again.
static void close_hotspot(void) {
    if (s_hotspot == KB_HOTSPOT_OFF) return;
    s_hotspot = KB_HOTSPOT_OFF;
    stop_web_if_running();
    if (g_ui.page == PG_PHONE_SETUP) ui_go_back();
}

static bool has_wifi(void) {
    char ssid[34];
    store_wifi_ssid(ssid, sizeof(ssid));
    return ssid[0];
}

// Without Wi-Fi the guard only listens, and a running timer would not survive the restart.
static void start_guard(bool silent) {
    if (!has_wifi() || lab_timer_runs()) return;
    drain_audio_activity();
    radio_all_off();
    senses_guard_restart(silent);
}

static void service_one_request(int id) {
    switch (id) {
        case KB_REQ_TO_BLE: {
            drain_audio_activity();
            close_hotspot();
            stop_web_if_running();
            bool was_on = radio_kind() == KB_RADIO_BT;
            esp_err_t e = radio_to_bt();
            ESP_LOGI(ATAG, "KB_REQ_TO_BLE result=%d", (int)e);
            store_set_last_radio(KB_RADIO_BT);
            if (e != ESP_OK) ui_toast(T("Bluetooth did not start", "蓝牙没有启动"), true, ms_now());
            else if (!was_on) ui_toast(T("Bluetooth is on", "蓝牙已打开"), false, ms_now());
            ui_recount_items();
            break;
        }
        case KB_REQ_TO_WIFI: {
            drain_audio_activity();
            close_hotspot();
            stop_web_if_running();
            s_web_tried = s_web_off = false;
            (void)radio_wifi_start_sta(true);
            char ssid[34];
            store_wifi_ssid(ssid, sizeof(ssid));
            if (ssid[0]) store_set_last_radio(KB_RADIO_WIFI);
            if (radio_kind() != KB_RADIO_WIFI) ui_toast(T("Wi-Fi did not start", "Wi-Fi 没有启动"), true, ms_now());
            else if (ssid[0]) ui_toast(T("Joining Wi-Fi...", "正在连接 Wi-Fi…"), false, ms_now());
            else ui_toast(T("Wi-Fi is on. No network saved yet", "Wi-Fi 已打开，还没有保存网络"), false, ms_now());
            ui_recount_items();
            break;
        }
        case KB_REQ_WEB_TOGGLE:
            if (s_hotspot != KB_HOTSPOT_OFF) break;
            s_web_off = net_web_running();
            s_web_tried = false;
            stop_web_if_running();
            break;
        case KB_REQ_FORGET_BONDS: {
            drain_audio_activity();
            close_hotspot();
            stop_web_if_running();
            if (radio_kind() != KB_RADIO_BT) radio_to_bt();
            esp_err_t e = kb_bt_forget_and_restart();
            ui_toast(e == ESP_OK ? T("Pairings erased. Remove KeyBox on the computer too", "配对已清除，电脑上的 KeyBox 也要删除")
                                 : T("Bluetooth did not start", "蓝牙没有启动"), e != ESP_OK, ms_now());
            ui_recount_items();
            break;
        }
        case KB_REQ_BOOT_STOCK:
            switch_boot_to_stock_factory();
            break;
        case KB_REQ_REBOOT:
            ESP_LOGI(ATAG, "User requested reboot");
            drain_audio_activity();
            vTaskDelay(pdMS_TO_TICKS(80));
            esp_restart();
            break;
        case KB_REQ_SYNC_TIME: {
            if (!radio_wifi_connected()) ui_toast(T("Connect Wi-Fi first", "请先连接 Wi-Fi"), true, ms_now());
            else (void)net_tools_sync_now(false);
            break;
        }
        case KB_REQ_DEEP_SLEEP:
            enter_terminal_deep_sleep();
            break;
        case KB_REQ_GUARD:
        case KB_REQ_GUARD_SILENT:
            start_guard(id == KB_REQ_GUARD_SILENT);
            break;
        case KB_REQ_AP_WIZARD:
            enter_ap_setup_mode();
            break;
        default:
            break;
    }
}

// The alarm's timer ended the deep sleep. Its clock drifts by minutes in a night, so a time server is asked before going on.
static struct { bool night, checked; } s_alarm_wake;
static bool s_back_to_bt;            // Wi-Fi is only needed for the alarm or the guard

static void alarm_wake_tick(uint32_t now) {
    if (s_alarm_wake.night && !ui_is_dark()) s_alarm_wake.night = false;
    if (s_alarm_wake.night && !s_alarm_wake.checked) {
        static bool asked;
        if (!asked && radio_wifi_connected()) asked = net_tools_sync_now(true) == 1;
        if (!net_tools_clock_syncs() && now < 45000u) return;
        s_alarm_wake.checked = true;
        if (!alarm_due_s() || wake_nap(alarm_light_s())) enter_terminal_deep_sleep();
    }
    if (!s_alarm_wake.night && s_back_to_bt && g_ui.page != PG_WAKE && g_ui.page != PG_GUARD) {
        s_back_to_bt = false;
        app_keybox_post_request(KB_REQ_TO_BLE);
    }
}

static void app_main_loop_forever(void) {
    kb_input_init(&s_kin);
    uint32_t last_ui_ms = 0;

    static uint32_t s_boot_diag_ms = 0;
    int s_diag_beats = 0;
    for (;;) {
        uint32_t now = ms_now();
        if (s_diag_beats < 8 && (uint32_t)(now - s_boot_diag_ms) > 1800u) {
            s_boot_diag_ms = now;
            s_diag_beats++;
            ESP_LOGI(ATAG, "MainLoop ALIVE #%d page=%d heap=%u",
                     s_diag_beats, g_ui.page, (unsigned)esp_get_free_heap_size());
        }


        raw_btn_msg_t m;
        while (s_btn_queue && xQueueReceive(s_btn_queue, &m, 0) == pdTRUE) {
            if (m.ev == BSP_BTN_PRESS) {
                kb_input_on_press(&s_kin, (kb_btn_t)m.btn, now);
            } else if (m.ev == BSP_BTN_RELEASE) {
                kb_action_t a = kb_input_on_release(&s_kin, (kb_btn_t)m.btn, now);
                if (a.kind != KB_ACT_NONE) ui_handle_action(a.kind, (int)a.btn);
            }
        }

        s_kin.no_panic = face_live_talking();
        kb_action_t tk = kb_input_tick(&s_kin, now);
        if (tk.kind == KB_ACT_LONG) {
            ui_handle_action(KB_ACT_LONG, (int)tk.btn);
        } else if (tk.kind == KB_ACT_EMERGENCY) {
            ESP_LOGW(ATAG, "5s hold emergency UI recovery reboot");
            radio_all_off();
            esp_restart();
        }

        int req_id = KB_REQ_NONE;
        while (take_next_request(&req_id)) {
            service_one_request(req_id);
            now = ms_now();
        }

        uint32_t jw = g_remote_ui_jump;
        if (jw != 0u) {
            g_remote_ui_jump = 0u;
            int jp = (int)(jw & 0xFFFFu);
            int ja = (int)((jw >> 16) & 0xFFFFu) - 32768;
            if (jp == 0) ui_go_home();
            else ui_open_from_item(jp, ja);
        }
        uint32_t bkw = g_remote_ui_btn_event;
        if (bkw != 0u) {
            g_remote_ui_btn_event = 0u;
            ui_handle_action((int)((bkw >> 16u) & 0xFFu), (int)(bkw & 0xFFu));
        }
        radio_wifi_tick(now);
        start_web_when_connected(now);
        alarm_wake_tick(now);
        hid_engine_tick(now);

        if ((uint32_t)(now - last_ui_ms) >= 15u) {
            last_ui_ms = now;
            ui_tick(now);
        }
        vTaskDelay(pdMS_TO_TICKS(4));
    }
}

void app_main(void) {
    // 1) Storage first (uses own NVS namespace/partition; leaves stock NVS namespaces intact)
    store_init();
    radio_mgr_init_base();
    kb_bt_init_static();

    // 2) Light the ST7789 LCD as early as possible — undo "not lighting up" right on boot!
    esp_err_t derr = bsp_display_init();
    ESP_LOGI(ATAG, "Display init status: %d (%s)", (int)derr, esp_err_to_name(derr));
    s_alarm_wake.night = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER && alarm_due_s();
    bsp_display_backlight(s_alarm_wake.night ? 0 : 88);
    lv_display_t *disp = bsp_lvgl_init();
    ESP_LOGI(ATAG, "bsp_lvgl_init handle=%p", (void *)disp);

    s_btn_queue = xQueueCreate(32, sizeof(raw_btn_msg_t));
    bsp_lvgl_set_overlay(ui_compose);
    ui_init_shell();
    ui_boot_screen();
    if (s_alarm_wake.night) ui_start_dark();
    else bsp_display_backlight((uint8_t)store_brightness()); // default 88% bright, never dark-sleep default

    // 3) Shared I2C bus + battery gauge (do NOT create a second I2C bus — BSP owns single handle).
    bsp_i2c_init();
    bsp_i2c_scan();
    esp_err_t batt_e = bsp_battery_init();
    ESP_LOGI(ATAG, "Battery gauge init=%s soc=%d mv=%d", esp_err_to_name(batt_e),
             bsp_battery_soc(), bsp_battery_mv());

    // 4) Physical button queue + start lightweight BLE HID stack FIRST while full internal SRAM is still available.
    // Previously, pre-allocating 45KB LVGL pool + I2S/audio/net worker stacks BEFORE nimble_port_init caused internal
    // BT heap allocations to run out of contiguous SRAM inside ble_gatts_init() (assert ble_hs.c:990).
    bsp_button_init(on_bsp_button, NULL);
    ESP_LOGI(ATAG, "Pre-BT internal free=%u largest=%u (total heap=%u)",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)esp_get_free_heap_size());

    int guard = senses_guard_boot();
    s_back_to_bt = (s_alarm_wake.night || guard) && has_wifi() && store_last_radio() != KB_RADIO_WIFI;
    bool wifi = (s_back_to_bt || store_last_radio() == KB_RADIO_WIFI) && has_wifi();
    esp_err_t bt_e = wifi ? radio_wifi_start_sta(true) : radio_to_bt();
    ESP_LOGI(ATAG, "Radio start launched result=%s internal_free=%u largest_internal=%u free_heap=%u",
             esp_err_to_name(bt_e),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
             (unsigned)esp_get_free_heap_size());

    // 5) Once Bluetooth has reserved its coherent core heap, start audio task, HTTP worker and serial protocol CLI.
    ESP_LOGI(ATAG, "Stage A: initializing audio_kit...");
    audio_kit_init();
    ESP_LOGI(ATAG, "Stage C: net_tools initialized -> serial_proto_init...");
    serial_proto_init();
    link_init();
    ESP_LOGI(ATAG, "Stage D: serial_proto initialized -> entering idle-free main loop");

    (void)ssh_key_point(NULL);

    ui_boot_done();
    ui_go_home();
    if (guard) ui_open_from_item(PG_GUARD, guard);
    app_main_loop_forever();
}
