#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// Handshake relay: completed 4-way handshake captures are stored
// in a small PSRAM ring and served by the Admin web console under
// "Handshakes" (list + pcap download). Captures are relayed
// automatically as soon as they complete; the Handshake page's
// "Send to Admin" button relays the current capture on demand.
// No Telegram, no internet access, no TLS involved.
// ------------------------------------------------------------

// One stored handshake, as served to the Admin console. The string
// and pcap pointers stay valid until the next completed capture
// pushes this entry out of the ring (oldest is dropped first).
typedef struct {
    const char    *ssid;    // AP the capture ran against
    const char    *client;  // formatted MAC of the client
    const char    *pair;    // "M1+M2" or "M2+M3"
    int64_t        ts;      // capture time (epoch seconds, 0 if RTC unset)
    const uint8_t *pcap;    // full pcap file (radiotap, LINKTYPE 127)
    size_t         len;
} hnd_store_rec_t;

// Register the automatic relay of completed captures. Safe to call
// before or after Wi-Fi is up.
void hnd_export_init(void);

// Relay the current completed capture into the store on demand
// ("Send to Admin" on the watch). Progress lands in the Logs console.
esp_err_t hnd_export_send(void);

// Number of handshakes currently stored.
int hnd_store_count(void);

// Fetch entry `idx` (0 = newest). Returns false when out of range.
bool hnd_store_get(int idx, hnd_store_rec_t *rec);

#ifdef __cplusplus
}
#endif
