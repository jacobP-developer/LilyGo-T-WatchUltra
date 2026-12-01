#pragma once

// ---------------------------------------------------------------------------
// Shim for <helpers/ESP32Board.h> — the MCLite sources derive their board from
// ESP32Board and instantiate ESP32RTCClock. This is the HAL-replacement point:
// the board is backed by our firmware's battery driver instead of Arduino ADC.
// ---------------------------------------------------------------------------

#include <MeshCore.h>
#include <Arduino.h>
#include <helpers/ArduinoHelpers.h>

// board_init.h has its own extern "C" guards; wrapping it here collides with
// the C++ overloads of esp_lcd_new_panel_io_i2c in the esp_lcd headers.
#include "board_init.h"

class ESP32Board : public mesh::MainBoard {
public:
    void begin() {
        _startup_reason = BD_STARTUP_NORMAL;
    }

    float getMCUTemperature() override {
        return NAN;   // not wired up on this port
    }

    uint16_t getBattMilliVolts() override {
        board_battery_info_t info;
        if (board_battery_get(&info) != ESP_OK || !info.valid) return 0;
        // Fuel-gauge percent only — approximate the LiPo curve.
        float v = info.charging ? 3.27f + 0.93f * (info.percent / 100.0f)
                                : 3.27f + 0.88f * (info.percent / 100.0f);
        return (uint16_t)(v * 1000.0f);
    }

    const char* getManufacturerName() const override {
        return "Watch-Ultra";
    }

    void reboot() override {
        esp_restart();
    }

    uint8_t getStartupReason() const override { return _startup_reason; }

    uint32_t getResetReason() const override {
        return (uint32_t)esp_reset_reason();
    }

private:
    uint8_t _startup_reason = BD_STARTUP_NORMAL;
};
