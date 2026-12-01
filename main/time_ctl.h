#pragma once

#include <stdbool.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// Time & timezone management.
//
// - On boot: restore system time from the PCF85063A RTC.
// - Timezone: a curated POSIX TZ table (setenv + tzset), used by the
//   Time sub-page dropdown.
// - Resync: SNTP over the connected Wi-Fi; on sync the system clock is
//   set by lwip and the PCF85063A is written back so the time survives
//   power-off.
// ------------------------------------------------------------

// Number of entries in the timezone table (for the dropdown).
int time_ctl_tz_count(void);
// Label of entry i ("UTC+1 Berlin" etc.).
const char *time_ctl_tz_label(int i);

// Apply timezone entry i (setenv("TZ") + tzset). UI clock follows on its
// next 1 Hz tick.
void time_ctl_set_timezone(int i);

// Currently selected timezone index (default 0 = UTC; persisted in NVS).
int time_ctl_get_timezone(void);

// Auto-select the timezone from a GPS position (called by the GPS reader
// whenever a fix arrives, and from the last-known-fix cache at boot).
// Picks the table entry nearest to longitude/15 h (England -> London
// GMT/BST), remembers the fix in NVS, and persists the choice. Ignores
// the 0,0 unfixed placeholder.
void time_ctl_auto_timezone(float lat, float lon);

// Start SNTP (pool.ntp.org). Returns ESP_ERR_INVALID_STATE when Wi-Fi is
// not connected. sntp_set_time_sync_notification_cb handles the rest.
esp_err_t time_ctl_resync(void);

// True once an SNTP sync completed since boot (or the resync succeeded).
bool time_ctl_is_synced(void);

// Restore system time from the RTC. Call once at boot, before the UI.
void time_ctl_init(void);

#ifdef __cplusplus
}
#endif
