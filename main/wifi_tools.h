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

// BSSID mode: deauth `bssid` with one burst per channel, rotating
// through `channels` (every channel the AP was seen on) in sequence.
// Requires Wi-Fi to be on.
esp_err_t wifi_tools_deauth_start_multichannel(const uint8_t bssid[6],
                                               const uint8_t *channels, int nch);
void wifi_tools_deauth_stop(void);

// --- Beacon -------------------------------------------------
bool wifi_tools_beacon_active(void);

// Beacon one SSID (e.g. a scanned AP to clone) from `copies` distinct
// BSSIDs (1/5/32/64 are offered by the UI), advertised as WPA2-PSK with a
// random password logged at start. Copy 0 keeps the original name; every
// other copy gets one SSID character swapped for a random alphanumeric,
// because phone Wi-Fi lists collapse rows by SSID name and would show
// identical-name clones as a single entry. Raw TX only - nothing answers
// probes or association requests.
esp_err_t wifi_tools_beacon_start_ssid(const char *ssid, uint8_t channel,
                                       uint8_t copies);

// Beacon a set of predefined SSIDs (novelty networks), open (no auth),
// one stable random MAC per SSID, `copies` frames each per cycle.
esp_err_t wifi_tools_beacon_start_generic(uint8_t copies);

void wifi_tools_beacon_stop(void);

// --- Handshake capture --------------------------------------
bool wifi_tools_hnd_active(void);

// Capture a WPA2 4-way handshake for `bssid` (an AP from the last scan,
// `channels` = every channel it was seen on, `ssid` for the log): sends
// deauth bursts to force clients to re-associate while a promiscuous
// sniffer collects their EAPOL key frames. Self-stops (deauth included)
// as soon as any client completes a handshake (M1+M2 or M2+M3).
// Requires Wi-Fi to be on.
esp_err_t wifi_tools_hnd_start(const uint8_t bssid[6],
                               const uint8_t *channels, int nch,
                               const char *ssid);
void wifi_tools_hnd_stop(void);

// True once a handshake has been captured (until the next hnd_start).
bool wifi_tools_hnd_captured(void);
// Number of distinct clients heard during the current/last capture.
int  wifi_tools_hnd_clients(void);
// Formatted MAC (or "" if none) of the client the handshake came from.
void wifi_tools_hnd_client(char out[18]);
// SSID of the AP the current/last capture ran against (or "").
void wifi_tools_hnd_ssid(char out[33]);
// Captured pair type ("M1+M2" / "M2+M3"), or "" when none held.
const char *wifi_tools_hnd_pair(void);

// Called from the capture worker when a complete handshake pair is
// snapped (before the UI log line). Registered via ..._set_capture_cb.
typedef void (*wifi_tools_hnd_capture_cb_t)(const char *ssid,
                                            const char *client,
                                            const char *pair);
void wifi_tools_hnd_set_capture_cb(wifi_tools_hnd_capture_cb_t cb);

// Build a pcap file (radiotap + 802.11, LINKTYPE 127) holding the two
// captured EAPOL frames - the actual handshake, readable by aircrack-ng
// and hcxpcapngtool/hashcat. Returns byte count, 0 when nothing captured.
size_t wifi_tools_hnd_pcap(uint8_t *out, size_t cap);

// Stop every raw-transmission tool (deauth + beacons) and wait (bounded)
// until the worker has left the TX loop and disabled promiscuous mode.
// Must be called before Wi-Fi teardown (esp_wifi_stop / esp_wifi_deinit).
void wifi_tools_stop_all(void);

#ifdef __cplusplus
}
#endif
