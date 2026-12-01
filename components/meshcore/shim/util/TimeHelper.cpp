// ---------------------------------------------------------------------------
// TimeHelper implementation for the Watch-Ultra MeshCore port. The watch
// firmware already keeps ESP32 system time synced from the PCF85063A RTC and
// applies a GPS-derived timezone, so this is a thin, WiFi/NTP-free version.
// ---------------------------------------------------------------------------

#include "TimeHelper.h"
#include <time.h>
#include <sys/time.h>

namespace mclite {

static constexpr uint32_t EPOCH_FLOOR = 1750000000u;   // Jun 2025

void TimeHelper::applyTimezone() {
    // Our firmware owns timezone handling (time_ctl GPS auto-timezone).
    // The system TZ is already configured; nothing to do here.
    _tz = "";
}

void TimeHelper::syncSystemClock(uint32_t utcEpoch) {
    if (utcEpoch < EPOCH_FLOOR) return;
    time_t now;
    time(&now);
    if ((uint32_t)now != utcEpoch) {
        struct timeval tv;
        tv.tv_sec = utcEpoch;
        tv.tv_usec = 0;
        settimeofday(&tv, NULL);
    }
    _synced = true;
    _lastSyncEpoch = utcEpoch;
}

void TimeHelper::syncAndPersist(uint32_t utcEpoch) {
    syncSystemClock(utcEpoch);
}

void TimeHelper::maybeNtpSync() {
    // No WiFi/NTP on this port.
}

bool TimeHelper::ntpSyncBlocking(uint32_t timeoutMs) {
    (void)timeoutMs;
    return isSynced();
}

void TimeHelper::formatHHMM(uint32_t utcEpoch, char* buf, size_t bufLen) const {
    time_t t = (time_t)utcEpoch;
    struct tm tm_local;
    localtime_r(&t, &tm_local);
    TimeHelper::formatClock(buf, bufLen, tm_local.tm_hour, tm_local.tm_min,
                            /*h12=*/false);
}

bool TimeHelper::isValidPosixTz(const String& tz) {
    if (tz.length() < 3) return false;
    if (!isalpha((unsigned char)tz[0])) return false;
    for (size_t i = 0; i < tz.length(); i++) {
        if (isdigit((unsigned char)tz[i])) return true;
    }
    return false;
}

uint32_t TimeHelper::nowEpoch() const {
    time_t now;
    time(&now);
    if (now < (time_t)EPOCH_FLOOR) return 0;
    return (uint32_t)now;
}

uint32_t TimeHelper::bestEpoch() const {
    uint32_t t = nowEpoch();
    if (t != 0) return t;
    return millis() / 1000;   // unique-per-boot fallback
}

void TimeHelper::recordBootTime() {
    if (_bootRecorded) return;
    _bootRecorded = true;
    _bootMillis = millis();
    _bootEpoch = bestEpoch();
}

void TimeHelper::formatAgo(uint32_t diffSeconds, char* buf, size_t bufLen) {
    if (!buf || bufLen == 0) return;
    if (diffSeconds < 60) {
        snprintf(buf, bufLen, "%us", (unsigned)diffSeconds);
    } else if (diffSeconds < 3600) {
        snprintf(buf, bufLen, "%um", (unsigned)(diffSeconds / 60));
    } else if (diffSeconds < 86400) {
        snprintf(buf, bufLen, "%uh", (unsigned)(diffSeconds / 3600));
    } else {
        snprintf(buf, bufLen, "%ud", (unsigned)(diffSeconds / 86400));
    }
}

void TimeHelper::formatTimestamp(uint32_t utcEpoch, char* buf, size_t bufLen) const {
    time_t t = (time_t)utcEpoch;
    struct tm tm_local;
    localtime_r(&t, &tm_local);
    strftime(buf, bufLen, "%Y-%m-%d %H:%M", &tm_local);
}

}  // namespace mclite
