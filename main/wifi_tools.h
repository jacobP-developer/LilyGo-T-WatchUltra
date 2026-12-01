#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// Raw 802.11 tools: deauth + beacon transmitter.
//
// AUTHORIZED-USE ONLY: for auditing YOUR OWN access points and
// clients. Deauth frames force associated clients off an AP
// (they recover automatically once transmission stops). Beacon
// transmission announces SSIDs taken from your last scan.
// ------------------------------------------------------------

// Frames actually transmitted since boot (both tools).
uint32_t wifi_tools_frames_sent(void);

// --- Deauth -------------------------------------------------
bool wifi_tools_deauth_active(void);

// Start sending deauth bursts spoofing `bssid` on `channel`.
// Targets all clients of the AP (broadcast destination).
// Requires Wi-Fi to be on (network_wifi_toggle) - the module
// switches the radio to the AP's channel itself.
esp_err_t wifi_tools_deauth_start(const uint8_t bssid[6], uint8_t channel);
void wifi_tools_deauth_stop(void);

// --- Beacon -------------------------------------------------
bool wifi_tools_beacon_active(void);

// Beacon one SSID (e.g. a scanned AP to clone), `copies` frames
// per cycle (1/5/32/64 are offered by the UI).
esp_err_t wifi_tools_beacon_start_ssid(const char *ssid, uint8_t channel,
                                       uint8_t copies);

// Beacon a set of predefined SSIDs (novelty networks), `copies`
// frames each per cycle, fresh random MAC per SSID.
esp_err_t wifi_tools_beacon_start_generic(uint8_t copies);

void wifi_tools_beacon_stop(void);

#ifdef __cplusplus
}
#endif
