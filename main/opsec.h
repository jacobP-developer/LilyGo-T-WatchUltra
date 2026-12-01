#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// OpSec / privacy layer.
//
// - Rolling MAC: on EVERY reboot a fresh random locally-administered
//   base MAC is generated (Wi-Fi STA and Bluetooth both derive from
//   it, so both radios change identity together). The previous MAC is
//   stored in NVS and never reused immediately. Toggleable, persisted.
// - Random per-boot identities: Wi-Fi hostname and BLE device name are
//   randomised each boot so a fixed name cannot be used to track the
//   watch even when the MAC rolls.
// - Rotate now: apply a new identity immediately (radios are stopped
//   first; the new MAC applies on the next radio bring-up).
// - Panic wipe: erase NVS (saved Wi-Fi credentials, stored MAC, all
//   settings) and reboot.
// ------------------------------------------------------------

// Call once at the very start of app_main (before any radio init).
// Applies a fresh random base MAC when rolling is enabled and logs
// the resulting identity.
void opsec_init(void);

// True when the rolling-MAC feature is enabled (default: on).
bool opsec_rolling_mac_enabled(void);

// Enable/disable the rolling MAC and persist the choice.
void opsec_set_rolling_mac(bool enabled);

// Generate and apply a new random base MAC right now. Stops Wi-Fi and
// releases the BLE stack first if they are up (the new MAC is used at
// the next radio bring-up). Returns the esp_base_mac_addr_set result.
esp_err_t opsec_rotate_now(void);

// Random per-boot Wi-Fi hostname (e.g. "esp-a3f19c"). Call after the
// default STA netif exists. Returns the esp_netif_set_hostname result.
esp_err_t opsec_apply_hostname(void *netif);

// Random per-boot BLE device name (e.g. "WU-7A3F1C").
const char *opsec_ble_name(void);

// Current base MAC as "AA:BB:CC:DD:EE:FF" (static buffer).
const char *opsec_mac_string(void);

// Panic wipe: stop the radios, erase the whole NVS partition and
// reboot. Does not return on success.
esp_err_t opsec_panic_wipe(void);

#ifdef __cplusplus
}
#endif
