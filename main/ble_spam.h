#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// BLE advertisement spam (port of the LilyGo T-Dongle-C5 module).
// NimBLE-based non-connectable advertising with rotating random
// MACs and vendor payload sets (Apple continuity, Samsung buds,
// Windows Swift Pair, Google Fast Pair).
// ------------------------------------------------------------

typedef enum {
    BLE_SPAM_APPLEJUICE = 0,
    BLE_SPAM_SOURAPPLE,
    BLE_SPAM_SAMSUNG,
    BLE_SPAM_WINDOWS,
    BLE_SPAM_FASTPAIR,
    BLE_SPAM_COUNT
} ble_spam_type_t;

esp_err_t ble_spam_init(void);

// Start spamming with the given payload set. Stops Wi-Fi first
// (one radio at a time); requires network BLE to be off.
esp_err_t ble_spam_start(ble_spam_type_t type);

// Stop spamming. The NimBLE stack stays resident (fast restart);
// use ble_spam_release_radio() to fully tear it down.
esp_err_t ble_spam_stop(void);

// Full NimBLE teardown so Wi-Fi can take the controller back.
esp_err_t ble_spam_release_radio(void);

bool ble_spam_is_running(void);
bool ble_spam_is_resident(void);

// Last error (BLE host rc or module code); 0 = no error.
int  ble_spam_last_error(void);
void ble_spam_clear_error(void);

const char *ble_spam_type_name(ble_spam_type_t type);
int ble_spam_type_count(void);

#ifdef __cplusplus
}
#endif
