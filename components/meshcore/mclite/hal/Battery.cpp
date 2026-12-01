#include "Battery.h"
#include "util/log.h"
#include "Arduino.h"

// board_init.h has its own extern "C" guards; wrapping it here collides with
// the C++ overloads of esp_lcd_new_panel_io_i2c in the esp_lcd headers.
#include "board_init.h"
#include <time.h>

namespace mclite {

Battery& Battery::instance() {
    static Battery inst;
    return inst;
}

void Battery::init() {
    update();
}

void Battery::update() {
    uint32_t now = millis();
    if (now - _lastRead < READ_INTERVAL_MS && _lastRead != 0) return;
    _lastRead = now;

    board_battery_info_t info;
    if (board_battery_get(&info) != ESP_OK || !info.valid) return;

    _pct = info.percent;
    _charging = info.charging;

    // Approximate pack voltage from the fuel-gauge percent (LiPo curve,
    // 4.20 V full -> 3.27 V empty). Good enough for MeshCore telemetry.
    if (info.charging) {
        float v = 3.27f + 0.93f * (info.percent / 100.0f);
        _mv = (uint16_t)(v * 1000.0f);
    } else {
        float v = 3.27f + 0.88f * (info.percent / 100.0f);
        _mv = (uint16_t)(v * 1000.0f);
    }

    if (_prevCharging && !_charging) {
        _lastChargedEpoch  = (uint32_t)time(NULL);
        _lastChargedPct    = _pct;
    }
    _prevCharging = _charging;
}

}  // namespace mclite
