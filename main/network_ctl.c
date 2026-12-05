#include "network_ctl.h"
#include "ble_spam.h"
#include "opsec.h"
#include "ui_unlocked.h"
#include "wifi_tools.h"

#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include <stdlib.h>
#include <string.h>

#if CONFIG_BT_ENABLED && CONFIG_BT_NIMBLE_ENABLED
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#define BLE_SUPPORT 1
#endif

static const char *TAG = "NET";

static net_state_t s_state;
static net_state_cb_t s_cb;
static void *s_cb_ctx;

static bool s_wifi_inited;
static bool s_wifi_busy;   // guard against re-entrancy from the LVGL task
static bool s_ble_busy;
static bool s_connect_pending;  // STA_START should connect, not scan
static char s_pending_ssid[33];
static char s_pending_pass[65];
static wifi_ap_record_t s_ap_records[NETWORK_MAX_APS];
static int s_ap_count;
static esp_netif_t *s_sta_netif;
static esp_netif_t *s_ap_netif;    // admin softAP netif (WIFI_AP_DEF)
static bool s_ap_up;               // admin softAP active
#ifdef BLE_SUPPORT
static volatile bool s_ble_stopping;
#endif

static void notify(void)
{
    if (s_cb) {
        s_cb(&s_state, s_cb_ctx);
    }
}

// ------------------------------------------------------------
// Wi-Fi (station: active scan + WPA2-PSK connect, creds in NVS)
// ------------------------------------------------------------
#define WIFI_NVS_NAMESPACE "wifi"

static void wifi_save_credentials(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    if (nvs_open(WIFI_NVS_NAMESPACE, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    nvs_set_str(h, "ssid", ssid);
    nvs_set_str(h, "pass", pass);
    nvs_commit(h);
    nvs_close(h);
}

static bool wifi_load_credentials(char *ssid, size_t ssid_len, char *pass, size_t pass_len)
{
    nvs_handle_t h;
    if (nvs_open(WIFI_NVS_NAMESPACE, NVS_READONLY, &h) != ESP_OK) {
        return false;
    }
    size_t s_len = ssid_len, p_len = pass_len;
    esp_err_t err = nvs_get_str(h, "ssid", ssid, &s_len) || nvs_get_str(h, "pass", pass, &p_len)
                        ? ESP_FAIL : ESP_OK;
    nvs_close(h);
    return err == ESP_OK && ssid[0] != '\0';
}

// ------------------------------------------------------------
// Event-task offload.
//
// The default system event task ("sys_evt") has only a ~2.3 KB stack.
// The handlers below do real work (scan record copy, Logs console
// writes, LVGL list rebuilds through notify()); doing that directly on
// sys_evt overflowed it and rebooted the watch ("A stack overflow in
// task sys_evt"). The handler now only posts the event id to a queue,
// and a dedicated worker task with a 6 KB stack runs the actual logic.
// ------------------------------------------------------------
typedef enum {
    NET_EVT_STA_START,
    NET_EVT_SCAN_DONE,
    NET_EVT_DISCONNECTED,
    NET_EVT_GOT_IP,
} net_evt_t;

// UI-initiated radio commands. The LVGL task holds its port lock while
// dispatching touch callbacks; running esp_wifi_start/stop/scan_start
// directly there meant a slow driver call (congested RF, busy scan
// teardown) froze the whole UI - every other task that needs the LVGL
// lock, including this worker's own notify() path, queued behind it.
// The UI now just posts a command; the worker (which owns all Wi-Fi
// state transitions anyway) executes it.
typedef enum {
    NET_CMD_WIFI_TOGGLE,
    NET_CMD_WIFI_SCAN,
} net_cmd_t;

static QueueHandle_t s_evt_queue;
static QueueHandle_t s_cmd_queue;

static esp_err_t wifi_start_impl(void);

static void post_net_evt(net_evt_t evt)
{
    if (s_evt_queue) {
        xQueueSend(s_evt_queue, &evt, 0);
    }
}

static void wifi_process_evt(net_evt_t evt)
{
    switch (evt) {
    case NET_EVT_STA_START:
        s_state.wifi_active = true;
        if (s_connect_pending) {
            // Connect request arrived while Wi-Fi was off: apply the
            // config and associate instead of scanning.
            s_connect_pending = false;
            wifi_config_t cfg = { 0 };
            strlcpy((char *)cfg.sta.ssid, s_pending_ssid, sizeof(cfg.sta.ssid));
            strlcpy((char *)cfg.sta.password, s_pending_pass, sizeof(cfg.sta.password));
            cfg.sta.threshold.authmode = s_pending_pass[0] ? WIFI_AUTH_WPA2_PSK
                                                           : WIFI_AUTH_OPEN;
            s_state.wifi_connecting = true;
            s_state.wifi_connect_failed = false;
            notify();
            ui_log_append("Wi-Fi: connecting to %s", s_pending_ssid);
            esp_wifi_set_config(WIFI_IF_STA, &cfg);
            esp_wifi_connect();
        } else {
            s_state.wifi_scanning = true;
            notify();
            ui_log_append("Wi-Fi: scan started");
            // Async: results arrive via SCAN_DONE. A blocking scan here
            // would stall the worker (and previously the event task) for
            // the whole scan duration.
            esp_wifi_scan_start(NULL, false);
        }
        break;

    case NET_EVT_SCAN_DONE: {
        s_state.wifi_scanning = false;
        uint16_t ap_count = 0;
        esp_wifi_scan_get_ap_num(&ap_count);
        s_state.wifi_ap_count = ap_count;

        // Keep the records for the Wi-Fi Setup page; log them to the
        // on-device Logs console (SSID / channel / RSSI).
        s_ap_count = 0;
        if (ap_count > 0) {
            uint16_t n = ap_count > NETWORK_MAX_APS ? NETWORK_MAX_APS : ap_count;
            if (esp_wifi_scan_get_ap_records(&n, s_ap_records) == ESP_OK) {
                s_ap_count = n;
                for (int i = 0; i < n; i++) {
                    char ssid[33];
                    memcpy(ssid, s_ap_records[i].ssid, 32);
                    ssid[32] = '\0';
                    // BSSID (AP MAC) is the only way to tell a multi-BSSID
                    // AP (mesh node / band-steered router: consecutive MACs,
                    // same OUI) apart from spoofed clones of one SSID on
                    // different channels. SSID capped at 14 chars so the
                    // whole line fits the Logs console without wrapping.
                    ui_log_append(
                        "%-14.14s ch%-2d %4d dBm %02x:%02x:%02x:%02x:%02x:%02x",
                        ssid[0] ? ssid : "(hidden)",
                        s_ap_records[i].primary, s_ap_records[i].rssi,
                        s_ap_records[i].bssid[0], s_ap_records[i].bssid[1],
                        s_ap_records[i].bssid[2], s_ap_records[i].bssid[3],
                        s_ap_records[i].bssid[4], s_ap_records[i].bssid[5]);
                }
            }
            // Drop any records beyond what we kept.
            esp_wifi_clear_ap_list();
        }
        ui_log_append("Wi-Fi: %d APs visible", ap_count);
        notify();
        break;
    }

    case NET_EVT_DISCONNECTED:
        if (s_state.wifi_connecting) {
            s_state.wifi_connecting = false;
            s_state.wifi_connected = false;
            s_state.wifi_connect_failed = true;
            ui_log_append("Wi-Fi: connect FAILED");
        } else if (s_state.wifi_connected) {
            s_state.wifi_connected = false;
            s_state.wifi_ip[0] = '\0';
            ui_log_append("Wi-Fi: disconnected");
        }
        notify();
        break;

    case NET_EVT_GOT_IP:
        // s_state.wifi_ip was filled in by wifi_event_handler while the
        // event payload was still valid.
        s_state.wifi_connecting = false;
        s_state.wifi_connected = true;
        s_state.wifi_connect_failed = false;
        ui_log_append("Wi-Fi: connected %s", s_state.wifi_ip);
        // Persist the working credentials (only the pair the UI used).
        if (s_pending_ssid[0]) {
            wifi_save_credentials(s_pending_ssid, s_pending_pass);
        }
        notify();
        break;
    }
}

static void net_worker_task(void *arg)
{
    (void)arg;
    net_evt_t evt;
    int cmd;
    for (;;) {
        if (xQueueReceive(s_evt_queue, &evt, pdMS_TO_TICKS(20)) == pdTRUE) {
            wifi_process_evt(evt);
        }
        while (s_cmd_queue &&
               xQueueReceive(s_cmd_queue, &cmd, 0) == pdTRUE) {
            switch (cmd) {
            case NET_CMD_WIFI_TOGGLE:
                if (s_state.wifi_active) {
                    network_wifi_stop();
                } else {
                    wifi_start_impl();
                }
                break;
            case NET_CMD_WIFI_SCAN:
                if (!s_state.wifi_active) {
                    wifi_start_impl();   // STA_START auto-scans
                } else {
                    s_wifi_busy = true;
                    esp_err_t err = esp_wifi_scan_start(NULL, false);
                    if (err == ESP_OK) {
                        s_state.wifi_scanning = true;
                        notify();
                        ui_log_append("Wi-Fi: scan started");
                    } else {
                        ui_log_append("Wi-Fi: scan FAILED (%s)",
                                      esp_err_to_name(err));
                    }
                    s_wifi_busy = false;
                }
                break;
            default:
                break;
            }
        }
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    // Minimal work only: copy tiny payloads, post to the worker queue.
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_START) {
            post_net_evt(NET_EVT_STA_START);
        } else if (id == WIFI_EVENT_SCAN_DONE) {
            post_net_evt(NET_EVT_SCAN_DONE);
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            post_net_evt(NET_EVT_DISCONNECTED);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *evt = (ip_event_got_ip_t *)data;
        snprintf(s_state.wifi_ip, sizeof(s_state.wifi_ip), IPSTR, IP2STR(&evt->ip_info.ip));
        post_net_evt(NET_EVT_GOT_IP);
    }
}

static esp_err_t wifi_ensure_inited(void)
{
    if (s_wifi_inited) {
        return ESP_OK;
    }

    // NVS is required by the Wi-Fi driver (calibration data)
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_RETURN_ON_ERROR(err, TAG, "nvs_flash_init failed");

    // esp_netif_init / event loop may already be up from a previous
    // suspend/resume cycle - tolerate ESP_ERR_INVALID_STATE there.
    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_RETURN_ON_ERROR(err, TAG, "esp_netif_init failed");
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_RETURN_ON_ERROR(err, TAG, "event loop create failed");
    }

    if (s_sta_netif == NULL) {
        esp_netif_create_default_wifi_sta();
        s_sta_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    }

    // Privacy: random per-boot hostname (DHCP/mDNS do not leak the board).
    opsec_apply_hostname(s_sta_netif);

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    // Internal RAM is the scarce resource on this watch: the LCD flush
    // bounces every frame through a DMA buffer allocated from it on the
    // fly, and MeshCore and the BT controller need it too. The driver
    // defaults are sized for throughput, not for a watch doing scans and
    // chat - the dynamic RX pool in particular grows with AMBIENT traffic,
    // so in a dense RF area a scan balloons it (32 x 1600 B) right when
    // the LCD bounce allocation also needs memory. Cap every pool; the
    // freed headroom is what keeps scans working in busy places.
    cfg.static_rx_buf_num = 4;    // default 10  (x 1600 B) - these come out
                                  // of the same internal DMA pool the LCD
                                  // bounce buffer needs; 4 is enough for a
                                  // watch doing scans/chat/EAPOL sniffing
    cfg.dynamic_rx_buf_num = 6;   // default 32  (x 1600 B, scan-time RX)
    cfg.dynamic_tx_buf_num = 12;  // default 32  - the DHCP offer/ack and
                                  // captive-portal replies go out through
                                  // this pool; too small and the first
                                  // offer is dropped and the client sits
                                  // in "obtaining IP address" through
                                  // multi-second retry rounds
    cfg.mgmt_sbuf_num = 8;        // default 32  (min 6, max 32)
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "esp_wifi_init failed");

    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                   wifi_event_handler, NULL), TAG, "register handler failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "set mode failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "set storage failed");

    s_wifi_inited = true;
    return ESP_OK;
}

esp_err_t network_wifi_stop(void)
{
    if (!s_wifi_inited) {
        return ESP_OK;
    }
    if (s_wifi_busy) {
        return ESP_ERR_INVALID_STATE;
    }
    s_wifi_busy = true;

    // Raw TX tools (deauth/beacon) must be fully quiesced before the
    // driver is torn down: stopping while a raw frame is in flight or
    // sniffer mode is still enabled deadlocks it.
    wifi_tools_stop_all();

    if (s_state.wifi_active) {
        ESP_LOGI(TAG, "Wi-Fi stopping");
        esp_wifi_stop();
    }

    // Release the driver completely, not just esp_wifi_stop(): a stopped
    // driver keeps its buffers (~100 KB of internal RAM) allocated, which
    // starved everything else - MeshCore failed with ESP_ERR_NO_MEM and
    // the LCD flush's internal DMA bounce allocation failed, hanging the
    // LVGL task (watch frozen until power cycle). Re-init on the next
    // start takes well under a second and is handled by
    // wifi_ensure_inited().
    esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                 wifi_event_handler);
    esp_err_t err = esp_wifi_deinit();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_wifi_deinit failed: %s", esp_err_to_name(err));
    }
    s_wifi_inited = false;
    if (s_sta_netif != NULL) {
        // Use the official counterpart of esp_netif_create_default_wifi_sta(),
        // NOT bare esp_netif_destroy(): esp_wifi_stop() raises
        // WIFI_EVENT_STA_STOP, whose DEFAULT handler (registered at netif
        // creation) posts an async stop to the lwIP tcpip thread. If that
        // event is still queued in the esp_event task when the netif is
        // freed, the handler runs late and tcpip dereferences a freed
        // esp_netif -> LoadProhibited crash in the tcpip thread right after
        // "wifi:Deinit lldesc rx mblock". destroy_default_wifi unregisters
        // those default handlers first (esp_event resolves handlers at
        // dispatch time, so a queued-but-undelivered event finds nothing),
        // detaches the driver glue, then destroys the netif in lwIP context.
        esp_netif_destroy_default_wifi(s_sta_netif);
        s_sta_netif = NULL;
    }
    if (s_ap_netif != NULL) {
        // Same official-counterpart rule as the STA netif above: the AP
        // default handlers are unregistered first, so the queued-but-
        // undelivered AP_STOP event cannot touch the freed netif.
        esp_netif_destroy_default_wifi(s_ap_netif);
        s_ap_netif = NULL;
    }
    s_ap_up = false;

    s_state.wifi_active = false;
    s_state.wifi_scanning = false;
    s_state.wifi_ap_count = 0;
    s_state.wifi_connecting = false;
    s_state.wifi_connected = false;
    s_state.wifi_connect_failed = false;
    s_state.wifi_ip[0] = '\0';
    ui_log_append("Wi-Fi: off");
    notify();

    s_wifi_busy = false;
    return ESP_OK;
}

// Full suspend used to be a separate "stop + de-init" path; stopping now
// always releases the driver (see network_wifi_stop), so this is just an
// alias kept for the existing callers (BLE spam, power management).
esp_err_t network_wifi_suspend(void)
{
    return network_wifi_stop();
}

// Actual start sequence. Runs on the net worker (via the command queue)
// or synchronously from network_wifi_suspend's power paths - never on the
// LVGL task with its port lock held (see net_cmd_t).
static esp_err_t wifi_start_impl(void)
{
    esp_err_t err = ESP_OK;
    // The BT controller + Wi-Fi driver together exceed the internal RAM
    // this build can spare - enabling both at once exhausted internal
    // memory (LVGL flush buffers failed to allocate). Enforce
    // one-radio-at-a-time.
    if (s_state.ble_active) {
        ui_log_append("Wi-Fi: stopping BLE (one radio at a time)");
        network_ble_stop();
    }
    // BLE spam keeps NimBLE resident; give the controller back first.
    if (ble_spam_is_resident()) {
        ui_log_append("Wi-Fi: releasing BLE spam stack");
        ble_spam_release_radio();
    }
    err = wifi_ensure_inited();
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Wi-Fi initialising (network stack init called)");
        ui_log_append("Wi-Fi: initialising");
        err = esp_wifi_start();
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi start failed: %s", esp_err_to_name(err));
        ui_log_append("Wi-Fi: start FAILED (%s)", esp_err_to_name(err));
    }
    return err;
}

esp_err_t network_wifi_toggle(void)
{
    // Posts the toggle to the net worker and returns immediately: the
    // caller (LVGL touch callback) holds the LVGL port lock, and blocking
    // on esp_wifi_start/stop there froze the whole UI whenever the driver
    // was slow (busy RF). State changes reach the UI via the net_state_cb
    // callback and the Logs console instead.
    if (s_cmd_queue == NULL) {
        // Pre-init fallback (queue not created yet): run synchronously.
        if (s_state.wifi_active) {
            return network_wifi_stop();
        }
        s_wifi_busy = true;
        esp_err_t err = wifi_start_impl();
        s_wifi_busy = false;
        return err;
    }
    int cmd = NET_CMD_WIFI_TOGGLE;
    return xQueueSend(s_cmd_queue, &cmd, 0) == pdTRUE ? ESP_OK : ESP_ERR_NO_MEM;
}

// ------------------------------------------------------------
// WPA2 connection flow
// ------------------------------------------------------------
int network_wifi_get_aps(wifi_ap_record_t *out, int max)
{
    if (out == NULL || max <= 0) {
        return 0;
    }
    int n = s_ap_count < max ? s_ap_count : max;
    memcpy(out, s_ap_records, n * sizeof(wifi_ap_record_t));
    return n;
}

static esp_err_t wifi_connect_common(const char *ssid, const char *pass)
{
    if (ssid == NULL || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    strlcpy(s_pending_ssid, ssid, sizeof(s_pending_ssid));
    strlcpy(s_pending_pass, pass ? pass : "", sizeof(s_pending_pass));

    if (!s_state.wifi_active) {
        // Let the STA_START event apply the config and connect.
        s_connect_pending = true;
        esp_err_t err = wifi_ensure_inited();
        if (err == ESP_OK) {
            ui_log_append("Wi-Fi: initialising");
            err = esp_wifi_start();
        }
        if (err != ESP_OK) {
            s_connect_pending = false;
        }
        return err;
    }

    // Wi-Fi already running: associate directly.
    wifi_config_t cfg = { 0 };
    strlcpy((char *)cfg.sta.ssid, s_pending_ssid, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, s_pending_pass, sizeof(cfg.sta.password));
    cfg.sta.threshold.authmode = s_pending_pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    s_state.wifi_connecting = true;
    s_state.wifi_connect_failed = false;
    s_state.wifi_connected = false;
    notify();
    ui_log_append("Wi-Fi: connecting to %s", s_pending_ssid);
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    if (err == ESP_OK) {
        err = esp_wifi_connect();
    }
    if (err != ESP_OK) {
        s_state.wifi_connecting = false;
        s_state.wifi_connect_failed = true;
        ui_log_append("Wi-Fi: connect FAILED (%s)", esp_err_to_name(err));
        notify();
    }
    return err;
}

esp_err_t network_wifi_connect(const char *ssid, const char *password)
{
    if (s_wifi_busy) {
        return ESP_ERR_INVALID_STATE;
    }
    s_wifi_busy = true;
    esp_err_t err = wifi_connect_common(ssid, password);
    s_wifi_busy = false;
    return err;
}

esp_err_t network_wifi_connect_saved(void)
{
    char ssid[33] = { 0 }, pass[65] = { 0 };
    if (!wifi_load_credentials(ssid, sizeof(ssid), pass, sizeof(pass))) {
        return ESP_ERR_NOT_FOUND;
    }
    return network_wifi_connect(ssid, pass);
}

bool network_wifi_is_connected(void)
{
    return s_state.wifi_connected;
}

// True once esp_wifi is started (tools like deauth/beacon need it up).
bool network_wifi_is_active(void)
{
    return s_state.wifi_active;
}

// Re-scan without dropping an existing connection (starts Wi-Fi if off).
// Posts to the net worker - must not block the LVGL task (see net_cmd_t).
esp_err_t network_wifi_scan_request(void)
{
    if (s_cmd_queue == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    int cmd = NET_CMD_WIFI_SCAN;
    return xQueueSend(s_cmd_queue, &cmd, 0) == pdTRUE ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t network_wifi_forget(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(WIFI_NVS_NAMESPACE, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    nvs_erase_key(h, "ssid");
    nvs_erase_key(h, "pass");
    nvs_commit(h);
    nvs_close(h);
    ui_log_append("Wi-Fi: credentials forgotten");
    return ESP_OK;
}

// ------------------------------------------------------------
// BLE (NimBLE peripheral, advertising)
// ------------------------------------------------------------
#ifdef BLE_SUPPORT

#define BLE_DEVICE_NAME_FALLBACK "Watch-Ultra"
// Privacy: random per-boot BLE name (WU-XXXXXX) from the OpSec layer.
#define BLE_DEVICE_NAME opsec_ble_name()

static void ble_start_advertising(void);

static int ble_gap_event_cb(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            ui_log_append("BLE: connected");
        } else {
            ui_log_append("BLE: connect failed");
            if (!s_ble_stopping) ble_start_advertising();
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ui_log_append("BLE: disconnected");
        if (!s_ble_stopping) ble_start_advertising();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        // Also fires when the host stops advertising during nimble_port_stop().
        // Restarting then races the shutdown and fails with BLE_HS_EDISABLED.
        if (!s_ble_stopping) ble_start_advertising();
        break;
    default:
        break;
    }
    return 0;
}

static void ble_start_advertising(void)
{
    if (s_ble_stopping) {
        return;
    }
    struct ble_gap_adv_params adv_params = { 0 };
    struct ble_hs_adv_fields fields = { 0 };

    // Connectable, general-discoverable, BR/EDR not supported.
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.name = (uint8_t *)BLE_DEVICE_NAME;
    fields.name_len = strlen(BLE_DEVICE_NAME);
    fields.name_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_set_fields rc=%d", rc);
        ui_log_append("BLE: adv fields rc=%d", rc);
        return;
    }
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    // Explicit 20-50 ms fast-advertising interval (units of 0.625 ms) so
    // scanners find the device quickly instead of relying on defaults.
    adv_params.itvl_min = 0x20;  // 32 * 0.625 ms = 20 ms
    adv_params.itvl_max = 0x50;  // 80 * 0.625 ms = 50 ms
    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, BLE_HS_FOREVER, &adv_params,
                           ble_gap_event_cb, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_start rc=%d", rc);
        ui_log_append("BLE: adv start rc=%d", rc);
        return;
    }
    ESP_LOGI(TAG, "BLE advertising as \"%s\"", BLE_DEVICE_NAME);
    ui_log_append("BLE: advertising \"%s\"", BLE_DEVICE_NAME);
}

static void ble_on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_util_ensure_addr rc=%d", rc);
        ui_log_append("BLE: addr sync rc=%d", rc);
        return;
    }
    s_ble_stopping = false;
    ble_start_advertising();
    s_state.ble_active = true;
    notify();
}

static void ble_host_task(void *param)
{
    nimble_port_run(); // returns on nimble_port_stop()
    nimble_port_freertos_deinit();
}

#endif // BLE_SUPPORT

esp_err_t network_ble_stop(void)
{
#ifndef BLE_SUPPORT
    return ESP_OK;
#else
    if (!s_state.ble_active) {
        return ESP_OK;
    }
    if (s_ble_busy) {
        return ESP_ERR_INVALID_STATE;
    }
    s_ble_busy = true;

    esp_err_t err = ESP_OK;
    ESP_LOGI(TAG, "BLE stopping");
    ui_log_append("BLE: off");
    // Stop advertising first and suppress the restart callbacks that the
    // stop procedure itself triggers (they race the shutdown and log
    // BLE_HS_EDISABLED / rc=30).
    s_ble_stopping = true;
    int rc = ble_gap_adv_stop();
    if (rc != 0 && rc != BLE_HS_EALREADY && rc != BLE_HS_EDISABLED) {
        ESP_LOGW(TAG, "ble_gap_adv_stop rc=%d", rc);
    }
    err = nimble_port_stop();
    if (err == ESP_OK) {
        nimble_port_deinit();
        s_state.ble_active = false;
        s_ble_stopping = false;
        notify();
    } else {
        s_ble_stopping = false;
    }

    s_ble_busy = false;
    return err;
#endif
}

esp_err_t network_ble_toggle(void)
{
#ifndef BLE_SUPPORT
    ESP_LOGW(TAG, "BLE requested but BT/NimBLE is not enabled in sdkconfig");
    ui_log_append("BLE: not built into this firmware");
    return ESP_ERR_NOT_SUPPORTED;
#else
    if (s_state.ble_active) {
        return network_ble_stop();
    }
    // The BLE spam module owns NimBLE while it runs - the network stack
    // must not double-init the host.
    if (ble_spam_is_running() || ble_spam_is_resident()) {
        ui_log_append("BLE: busy with BLE Spam - stop it first");
        return ESP_ERR_INVALID_STATE;
    }
    if (s_ble_busy) {
        return ESP_ERR_INVALID_STATE;
    }
    s_ble_busy = true;

    esp_err_t err = ESP_OK;
    {
        // One radio at a time (see network_wifi_toggle)
        if (s_state.wifi_active) {
            ui_log_append("BLE: stopping Wi-Fi (one radio at a time)");
            network_wifi_stop();
        }
        ESP_LOGI(TAG, "BLE initialising (NimBLE stack init called)");
        ui_log_append("BLE: initialising");
        s_ble_stopping = false;
        err = nimble_port_init();
        if (err == ESP_OK) {
            ble_hs_cfg.sync_cb = ble_on_sync;
            ble_svc_gap_init();
            // Set the GAP name once at init (not per sync): it is used both
            // by the advertisement and by GATT queries after connection.
            ble_svc_gap_device_name_set(BLE_DEVICE_NAME);
            nimble_port_freertos_init(ble_host_task);
            // ble_active flips in ble_on_sync when the host is up
        } else {
            ESP_LOGE(TAG, "nimble_port_init failed: %s", esp_err_to_name(err));
            ui_log_append("BLE: init FAILED (%s)", esp_err_to_name(err));
        }
    }

    s_ble_busy = false;
    return err;
#endif
}

bool network_ble_is_active(void)
{
#ifdef BLE_SUPPORT
    return s_state.ble_active;
#else
    return false;
#endif
}

// ------------------------------------------------------------
// Admin softAP
// ------------------------------------------------------------

esp_err_t network_ap_start(const char *ssid, const char *pass)
{
    if (ssid == NULL || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_wifi_busy) {
        return ESP_ERR_INVALID_STATE;
    }
    s_wifi_busy = true;

    esp_err_t err = ESP_OK;
    // One radio at a time (same rule as wifi_start_impl): the AP and the
    // BT controller do not fit in internal RAM together.
    if (s_state.ble_active) {
        ui_log_append("AP: stopping BLE (one radio at a time)");
        network_ble_stop();
    }
    if (ble_spam_is_resident()) {
        ui_log_append("AP: releasing BLE spam stack");
        ble_spam_release_radio();
    }

    err = wifi_ensure_inited();
    if (err == ESP_OK) {
        if (s_ap_netif == NULL) {
            esp_netif_create_default_wifi_ap();
            s_ap_netif = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
        }
        wifi_config_t cfg = { 0 };
        strlcpy((char *)cfg.ap.ssid, ssid, sizeof(cfg.ap.ssid));
        cfg.ap.ssid_len = strlen(ssid);
        if (pass && strlen(pass) >= 8) {
            strlcpy((char *)cfg.ap.password, pass, sizeof(cfg.ap.password));
            cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
        } else {
            cfg.ap.authmode = WIFI_AUTH_OPEN;
        }
        // Hidden: the console network must not show up in scan lists.
        // Connecting still works - the SSID is entered manually.
        cfg.ap.ssid_hidden = 1;
        cfg.ap.max_connection = 4;
        cfg.ap.channel = 6;
        err = esp_wifi_set_mode(WIFI_MODE_AP);
        if (err == ESP_OK) {
            err = esp_wifi_set_config(WIFI_IF_AP, &cfg);
        }
        if (err == ESP_OK) {
            err = esp_wifi_start();
        }
    }

    if (err == ESP_OK) {
        // "Radio active" for the toggle/stop paths: network_wifi_stop()
        // then tears the AP down with the same full driver release.
        s_state.wifi_active = true;
        s_ap_up = true;
        ui_log_append("AP: %s up (192.168.4.1)", ssid);
        notify();
    } else {
        s_ap_up = false;
        ESP_LOGE(TAG, "AP start failed: %s", esp_err_to_name(err));
        ui_log_append("AP: start FAILED (%s)", esp_err_to_name(err));
    }

    s_wifi_busy = false;
    return err;
}

esp_err_t network_ap_stop(void)
{
    if (!s_ap_up) {
        return ESP_OK;
    }
    // network_wifi_stop() stops the radio and releases the driver and its
    // buffers; the AP netif is destroyed there as well.
    return network_wifi_stop();
}

bool network_ap_is_up(void)
{
    return s_ap_up;
}

// ------------------------------------------------------------
esp_err_t network_init(net_state_cb_t cb, void *user_ctx)
{
    s_cb = cb;
    s_cb_ctx = user_ctx;
    memset(&s_state, 0, sizeof(s_state));

    // Event worker: 6 KB stack so scan-record copies, Logs writes and
    // LVGL rebuilds never run on the ~2.3 KB sys_evt task.
    s_evt_queue = xQueueCreate(8, sizeof(net_evt_t));
    if (s_evt_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_cmd_queue = xQueueCreate(4, sizeof(int));
    if (s_cmd_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreate(net_worker_task, "net_work", 6144, NULL, 5, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
