#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// SX1262 LoRa radio (LilyGo T-Watch-Ultra, 868 MHz variant).
// SPI3 shared bus, NSS 36 / RST 47 / BUSY 48 / DIO1 14.
// SF7 BW125 CR4/5, explicit header, CRC on, 868.1 MHz default.
// ------------------------------------------------------------

// Max single-packet payload on air. 256 = MeshCore MAX_TRANS_UNIT + 1;
// the chat text path keeps using small frames, so this only costs buffer space.
#define LORA_MAX_PAYLOAD 256

typedef struct {
    bool ready;             // radio initialised and responsive
    uint32_t freq_hz;       // current frequency
    uint32_t tx_count;
    uint32_t rx_count;
    int8_t   last_rssi;     // dBm of last received packet
    float    last_snr;      // dB of last received packet
    bool     last_tx_ok;    // last TX completed (no timeout)
} lora_status_t;

// Bring the radio up (SPI, reset, calibration) and start a
// continuous RX. Safe to call from the LVGL task.
esp_err_t lora_ctl_init(void);

bool lora_ctl_ready(void);

// Copy current status. Returns false when the radio is absent.
bool lora_ctl_get_status(lora_status_t *out);

// Queue a text frame for transmission (max 127 bytes, truncated).
// Returns ESP_OK when the worker accepted it (not necessarily sent
// yet - check lora_status_t.last_tx_ok / tx_count).
esp_err_t lora_ctl_send(const char *msg);

// Last received text (empty string if none).
const char *lora_ctl_last_rx(void);

// Change frequency at runtime (queued; applied between packets).
esp_err_t lora_ctl_set_frequency(uint32_t hz);

// --- Raw access (used by the MeshCore-style chat layer) -----

// Callback invoked from the LoRa worker task for every received
// packet. Keep it fast: copy out and return (no blocking).
typedef void (*lora_rx_cb_t)(const uint8_t *data, size_t len,
                             int8_t rssi, float snr);
void lora_ctl_set_rx_cb(lora_rx_cb_t cb);

// Queue raw bytes for transmission (max LORA_MAX_PAYLOAD, truncated).
esp_err_t lora_ctl_send_raw(const uint8_t *data, size_t len);

// --- Exclusive raw access (MeshCore stack) ------------------
//
// While claimed, the LoRa worker task parks and the claimant drives the
// SX1262 directly through the lora_ll_* calls. Our chat path (worker queue)
// is frozen for the duration; release_exclusive() re-applies the chat
// parameters (868.1 MHz SF7 BW125 CR4/5 preamble 8) and resumes.

typedef struct {
    uint32_t freq_hz;       // 0 = keep current
    uint8_t  sf;            // 0 = keep (7..12)
    uint32_t bw_hz;         // 0 = keep (e.g. 62500, 125000, 250000)
    uint8_t  cr_denom;      // 0 = keep (5..8, i.e. 4/5 .. 4/8)
    uint8_t  preamble;      // 0 = keep
    int8_t   tx_power_dbm;  // -128 = keep
} lora_radio_params_t;

esp_err_t lora_ctl_claim_exclusive(uint32_t timeout_ms);
esp_err_t lora_ctl_release_exclusive(void);
bool      lora_ctl_is_claimed(void);

// Apply modem parameters. Only valid while exclusively claimed.
esp_err_t lora_ll_apply(const lora_radio_params_t *p);

// Poll for a received packet. Returns length (0 = nothing), -1 on error.
// Re-arms continuous RX after a packet or timeout.
int       lora_ll_recv(uint8_t *buf, size_t sz);

// Blocking transmit. Returns ESP_OK when TX_DONE was seen.
esp_err_t lora_ll_send(const uint8_t *data, size_t len, uint32_t timeout_ms);

// Last received packet's metadata (from lora_ll_recv).
int8_t    lora_ll_last_rssi(void);
float     lora_ll_last_snr(void);

// Instantaneous RSSI (for noise-floor sampling / channel activity).
int       lora_ll_current_rssi(void);

#ifdef __cplusplus
}
#endif
