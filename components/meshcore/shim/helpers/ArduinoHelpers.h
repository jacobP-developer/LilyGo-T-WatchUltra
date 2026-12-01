#pragma once

// ---------------------------------------------------------------------------
// Shim for MCLite's <helpers/ArduinoHelpers.h> — the same names the vendored
// sources expect (ArduinoMillis, StdRNG, ESP32RTCClock) backed by ESP-IDF.
// ---------------------------------------------------------------------------

#include <Mesh.h>
#include <Arduino.h>
#include <sys/time.h>   // settimeofday

class ArduinoMillis : public mesh::MillisecondClock {
public:
    unsigned long getMillis() override { return millis(); }
};

class StdRNG : public mesh::RNG {
public:
    void begin(long seed) { (void)seed; }   // hardware RNG, no seeding needed
    void random(uint8_t* dest, size_t sz) override {
        esp_fill_random(dest, sz);
    }
};

// System clock based RTC. The watch firmware keeps ESP32 system time synced
// from the PCF85063A RTC at boot, so time(NULL) is already sane — but clamp
// to a sane floor if the RTC was never set.
class ESP32RTCClock : public mesh::RTCClock {
public:
    void begin() {
        // No-op: time_ctl restores the external RTC before app_main runs.
    }
    uint32_t getCurrentTime() override {
        time_t now;
        time(&now);
        if (now < RTC_TIME_FLOOR) return RTC_TIME_FLOOR;
        return (uint32_t)now;
    }
    void setCurrentTime(uint32_t t) override {
        struct timeval tv;
        tv.tv_sec = t;
        tv.tv_usec = 0;
        settimeofday(&tv, NULL);
    }

private:
    static constexpr uint32_t RTC_TIME_FLOOR = 1750000000u;  // Jun 2025
};
