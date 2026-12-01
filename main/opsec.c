#include "opsec.h"

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

#include "ble_spam.h"
#include "network_ctl.h"
#include "ui_unlocked.h"

static const char *TAG = "OPSEC";

#define OPSEC_NVS_NS        "opsec"
#define NVS_KEY_ROLL        "roll"
#define NVS_KEY_LASTMAC     "lastmac"

static bool s_rolling_enabled = true;
static uint8_t s_mac[6];
static char s_mac_str[18];
static char s_ble_name[12];
static char s_hostname[16];

// ------------------------------------------------------------
// Random identity generation
// ------------------------------------------------------------

// Generate a random locally-administered, unicast MAC.
// First octet: x2/x6/xA/xE (locally administered bit set, multicast clear).
static void random_mac(uint8_t out[6])
{
    esp_fill_random(out, 6);
    out[0] = (uint8_t)((out[0] & 0xFC) | 0x02);
}

static void mac_to_strings(void)
{
    snprintf(s_mac_str, sizeof(s_mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             s_mac[0], s_mac[1], s_mac[2], s_mac[3], s_mac[4], s_mac[5]);
    snprintf(s_ble_name, sizeof(s_ble_name), "WU-%02X%02X%02X",
             s_mac[3], s_mac[4], s_mac[5]);
    snprintf(s_hostname, sizeof(s_hostname), "esp-%02x%02x%02x",
             s_mac[3], s_mac[4], s_mac[5]);
}

static void load_roll_setting(void)
{
    nvs_handle_t h;
    if (nvs_open(OPSEC_NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        uint8_t v = 1;
        nvs_get_u8(h, NVS_KEY_ROLL, &v);
        s_rolling_enabled = v != 0;
        nvs_close(h);
    }
}

// One fresh MAC per boot: reroll while it matches the previously used
// one (cheap insurance against a Static MAC filter pinning the old one).
static void roll_mac(void)
{
    uint8_t last[6] = { 0 };
    bool have_last = false;
    nvs_handle_t h;
    if (nvs_open(OPSEC_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        size_t len = sizeof(last);
        if (nvs_get_blob(h, NVS_KEY_LASTMAC, last, &len) == ESP_OK &&
            len == sizeof(last)) {
            have_last = true;
        }
    }

    for (int i = 0; i < 8; i++) {
        random_mac(s_mac);
        if (!have_last || memcmp(s_mac, last, 6) != 0) {
            break;
        }
    }

    if (h) {
        nvs_set_blob(h, NVS_KEY_LASTMAC, s_mac, sizeof(s_mac));
        nvs_commit(h);
        nvs_close(h);
    }

    esp_base_mac_addr_set(s_mac);
}

// ------------------------------------------------------------
// Public API
// ------------------------------------------------------------

void opsec_init(void)
{
    // NVS may not be initialised yet at this point (network_ctl does it
    // lazily); init here so the rolling-MAC setting and history can be
    // read/written before any radio comes up.
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    load_roll_setting();

    if (s_rolling_enabled) {
        roll_mac();
        mac_to_strings();
        ESP_LOGI(TAG, "Rolling MAC enabled - identity this boot: %s", s_mac_str);
    } else {
        esp_read_mac(s_mac, ESP_MAC_WIFI_STA);
        mac_to_strings();
        ESP_LOGI(TAG, "Rolling MAC disabled - factory identity: %s", s_mac_str);
    }
}

bool opsec_rolling_mac_enabled(void)
{
    return s_rolling_enabled;
}

void opsec_set_rolling_mac(bool enabled)
{
    s_rolling_enabled = enabled;
    nvs_handle_t h;
    if (nvs_open(OPSEC_NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_KEY_ROLL, enabled ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
    ui_log_append("OpSec: rolling MAC %s", enabled ? "ON" : "OFF");
}

esp_err_t opsec_rotate_now(void)
{
    // Radios must be down before the base MAC changes.
    if (ble_spam_is_running()) {
        ble_spam_stop();
    }
    if (ble_spam_is_resident()) {
        ble_spam_release_radio();
    }
    network_wifi_stop();
    network_ble_stop();

    // Re-roll from the current (possibly factory) base.
    if (s_rolling_enabled) {
        roll_mac();
        mac_to_strings();
    } else {
        // Even with rolling off, rotate-now forces a random identity
        // for this session (it is not persisted as the boot default).
        random_mac(s_mac);
        esp_base_mac_addr_set(s_mac);
        mac_to_strings();
    }
    ui_log_append("OpSec: new identity %s (applies on radio start)",
                  s_mac_str);
    return ESP_OK;
}

esp_err_t opsec_apply_hostname(void *netif_ptr)
{
    esp_netif_t *netif = (esp_netif_t *)netif_ptr;
    if (netif == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return esp_netif_set_hostname(netif, s_hostname);
}

const char *opsec_ble_name(void)
{
    return s_ble_name;
}

const char *opsec_mac_string(void)
{
    return s_mac_str;
}

esp_err_t opsec_panic_wipe(void)
{
    ui_log_append("OpSec: PANIC WIPE - erasing NVS and rebooting");
    ESP_LOGW(TAG, "Panic wipe requested");

    if (ble_spam_is_running()) {
        ble_spam_stop();
    }
    if (ble_spam_is_resident()) {
        ble_spam_release_radio();
    }
    network_wifi_stop();
    network_ble_stop();

    vTaskDelay(pdMS_TO_TICKS(300)); // let the logs/UI settle

    esp_err_t err = nvs_flash_erase();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs erase failed: %s", esp_err_to_name(err));
        return err;
    }
    esp_restart();
    return ESP_OK; // unreachable
}
