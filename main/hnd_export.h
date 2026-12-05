#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// Handshake export over Telegram: sends the captured 4-way
// handshake pcap to a Telegram chat through the bot API
// (sendDocument), using the watch's existing STA connection on
// the saved Wi-Fi network. No SoftAP or HTTP server involved.
// ------------------------------------------------------------

// True while a Telegram send is running.
bool hnd_export_active(void);

// Start the send (async - association wait, DHCP wait and the TLS
// upload run on a short-lived task; progress lands in the Logs
// console). Requires a completed handshake capture.
esp_err_t hnd_export_start(void);

// Cancel an in-flight send and wait (bounded) for it to finish.
// Synchronous and idempotent.
esp_err_t hnd_export_stop(void);

#ifdef __cplusplus
}
#endif
