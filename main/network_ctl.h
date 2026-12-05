#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "esp_wifi_types.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// Software-controlled Wi-Fi / BLE network stack for the watch.
//
// Standard ESP-IDF station Wi-Fi (init -> start -> active scan ->
// WPA2-PSK connect) and NimBLE (init -> advertise) wrapped behind
// simple toggles that the UI buttons call. State changes are reported
// back through a callback so the UI can update its labels.
// ------------------------------------------------------------

#define NETWORK_MAX_APS 20

typedef struct {
    bool wifi_active;      // esp_wifi started
    bool wifi_scanning;    // scan in progress
    int  wifi_ap_count;    // APs found by the last completed scan
    bool wifi_connecting;  // association attempt in progress
    bool wifi_connected;   // associated + IP acquired
    bool wifi_connect_failed; // last association attempt failed
    char wifi_ip[16];      // dotted-quad once connected
    bool ble_active;       // NimBLE initialized + advertising
} net_state_t;

typedef void (*net_state_cb_t)(const net_state_t *state, void *user_ctx);

// Register the state callback. Call once from the UI before any toggle.
// (No radio work happens here.)
esp_err_t network_init(net_state_cb_t cb, void *user_ctx);

// Turn Wi-Fi on and run an active scan (or turn it off). ASYNC: posts to
// the net worker and returns at once, so it is safe to call from LVGL
// touch callbacks (the driver calls can take hundreds of ms under RF
// load). Progress arrives through the state callback and the Logs console.
esp_err_t network_wifi_toggle(void);

// Turn Wi-Fi off unconditionally (no-op when already off).
esp_err_t network_wifi_stop(void);

// Stop the Wi-Fi radio AND de-initialise the driver, returning its
// internal RAM to the heap (needed before the BT controller starts).
// The next network_wifi_toggle()/connect re-initialises everything.
esp_err_t network_wifi_suspend(void);

// Run a scan without dropping an existing connection (starts Wi-Fi if
// it is off). ASYNC: posts to the net worker; results arrive through the
// state callback as usual.
esp_err_t network_wifi_scan_request(void);

// Turn BLE on and start advertising (or turn it off).
esp_err_t network_ble_toggle(void);

// Turn BLE off unconditionally (no-op when already off).
esp_err_t network_ble_stop(void);

// True while the NimBLE host is initialised and advertising.
bool network_ble_is_active(void);

// ------------------------------------------------------------
// Admin softAP (WPA2, own netif, 192.168.4.1/24).
// Reuses the same Wi-Fi driver lifecycle as the STA path (one-radio
// rule enforced: BLE / BLE spam are released first). The stop path
// tears the driver down completely, like network_wifi_stop().
// ------------------------------------------------------------

// Bring up the softAP with the given SSID/PSK (PSK >= 8 chars -> WPA2,
// otherwise open). Synchronous: call from a worker, not the LVGL task.
esp_err_t network_ap_start(const char *ssid, const char *pass);

// Tear the softAP (and the whole Wi-Fi driver) down. Synchronous.
esp_err_t network_ap_stop(void);

// True while the admin softAP is up.
bool network_ap_is_up(void);

// ------------------------------------------------------------
// WPA2 connection flow (Wi-Fi Setup page)
// ------------------------------------------------------------

// Copy of the last scan results for the UI list. Returns the number of
// records copied.
int network_wifi_get_aps(wifi_ap_record_t *out, int max);

// Associate with an AP (WPA2-PSK; open networks pass an empty password).
// Starts Wi-Fi first if it is not on. Safe to call from the LVGL task.
esp_err_t network_wifi_connect(const char *ssid, const char *password);

// Connect using the credentials saved in NVS ("" if none stored).
esp_err_t network_wifi_connect_saved(void);

// True when associated and an IP was acquired.
bool network_wifi_is_connected(void);

// True once esp_wifi is started (deauth/beacon tools need it up).
bool network_wifi_is_active(void);

// Forget the stored credentials (NVS).
esp_err_t network_wifi_forget(void);

#ifdef __cplusplus
}
#endif
