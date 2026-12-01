#include "GPS.h"
#include "util/log.h"
#include "Arduino.h"

extern "C" {
#include "gps_ctl.h"
}

namespace mclite {

GPS& GPS::instance() {
    static GPS inst;
    return inst;
}

bool GPS::init() {
    gps_ctl_init();
    return true;
}

void GPS::update() {
    uint32_t now = millis();
    if (now - _lastUpdate < UPDATE_INTERVAL_MS) return;
    _lastUpdate = now;

    gps_info_t info = gps_ctl_get();
    if (info.has_fix) {
        _cached.lat = info.lat;
        _cached.lon = info.lon;
        _cached.altitude = info.altitude_m;
        _cached.satellites = (uint8_t)info.satellites;
        _cached.fixMillis = now;
        _cached.fixEpoch = (uint32_t)time(NULL);
        _cached.valid = true;
    }
}

bool GPS::hasFix() const {
    return fixStatus() == FixStatus::LIVE;
}

double GPS::lat() const {
    gps_info_t info = gps_ctl_get();
    return info.lat;
}

double GPS::lon() const {
    gps_info_t info = gps_ctl_get();
    return info.lon;
}

double GPS::altitude() const {
    gps_info_t info = gps_ctl_get();
    return info.altitude_m;
}

uint8_t GPS::satellites() const {
    gps_info_t info = gps_ctl_get();
    return (uint8_t)info.satellites;
}

FixStatus GPS::fixStatus() const {
    gps_info_t info = gps_ctl_get();
    if (!info.has_fix) {
        return _cached.valid && fixAgeSeconds() < _lastKnownMaxAge
                   ? FixStatus::LAST_KNOWN
                   : FixStatus::NO_FIX;
    }
    // A stale live fix (reader stopped updating) falls back to the cache path.
    if (fixAgeSeconds() >= _lastKnownMaxAge) {
        return _cached.valid ? FixStatus::LAST_KNOWN : FixStatus::NO_FIX;
    }
    return FixStatus::LIVE;
}

uint32_t GPS::fixAgeSeconds() const {
    gps_info_t info = gps_ctl_get();
    if (!info.has_fix || _cached.fixMillis == 0) return 0xFFFFFFFFu;
    uint32_t elapsed = (millis() - _cached.fixMillis) / 1000u;
    return elapsed;
}

}  // namespace mclite
