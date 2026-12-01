#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// ------------------------------------------------------------
// GPS receiver front-end (NMEA 0183 over UART).
//
// The T-Watch Ultra has no on-board GNSS receiver; this module is the
// plumbing for an external one wired to GPS_UART_TX/GPS_UART_RX
// (board_config.h). A background task reads UART1, parses $GxGGA and
// $GxRMC sentences and keeps a latest-fix snapshot the GPS page polls.
// ------------------------------------------------------------

typedef struct {
    bool     seen_receiver;   // at least one NMEA sentence parsed
    bool     has_fix;         // GGA fix quality > 0
    int      satellites;
    double   lat;             // decimal degrees, north positive
    double   lon;             // decimal degrees, east positive
    float    altitude_m;
    float    speed_kmh;       // from RMC ground speed
    int      utc_hour, utc_min, utc_sec;
    uint32_t sentences;       // total NMEA sentences parsed
    uint32_t checksum_errors;
} gps_info_t;

// Start the UART reader task. Idempotent; safe to call at boot.
esp_err_t gps_ctl_init(void);

// True once the reader task is running.
bool gps_ctl_running(void);

// Snapshot of the latest navigation data.
gps_info_t gps_ctl_get(void);

#ifdef __cplusplus
}
#endif
