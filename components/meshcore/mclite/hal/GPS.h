#pragma once

#include <cstdint>

namespace mclite {

enum class FixStatus { NO_FIX, LAST_KNOWN, LIVE };

struct CachedPosition {
    double lat = 0;
    double lon = 0;
    double altitude = 0;
    uint32_t fixMillis = 0;   // millis() when this fix was captured
    uint32_t fixEpoch = 0;    // Unix epoch (reboot-safe timestamp)
    uint8_t satellites = 0;
    float hdop = 99.9f;
    bool valid = false;        // has ever had a fix
};

// GPS HAL for the Watch-Ultra port. Backed by gps_ctl_get() (NMEA reader task
// over UART). Maintains a last-known position cache with expiry, matching the
// MCLite GPS API used by MCLiteMesh (advert location + telemetry responses).
class GPS {
public:
    bool init();
    void update();  // Call from main loop

    bool     hasFix() const;
    double   lat() const;
    double   lon() const;
    double   altitude() const;
    uint8_t  satellites() const;
    float    hdop() const { return 99.9f; }  // GGA HDOP not parsed by gps_ctl

    // Fix status with last-known position support
    FixStatus fixStatus() const;
    const CachedPosition& lastPosition() const { return _cached; }
    double   cachedLat() const  { return _cached.lat; }
    double   cachedLon() const  { return _cached.lon; }
    uint32_t fixAgeSeconds() const;

    bool     fixAgeUnknown() const { return false; }

    void     setLastKnownMaxAge(uint32_t seconds) { _lastKnownMaxAge = seconds; }

    static GPS& instance();

private:
    GPS() = default;
    CachedPosition _cached;
    uint32_t _lastKnownMaxAge = 1800;
    uint32_t _lastUpdate = 0;
    static constexpr uint32_t UPDATE_INTERVAL_MS = 1000;
};

}  // namespace mclite
