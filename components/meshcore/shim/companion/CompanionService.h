#pragma once

// ---------------------------------------------------------------------------
// Stub for MCLite's companion BLE service. The companion protocol is not
// ported (standalone on-device UI only), so every tee is a no-op.
// ---------------------------------------------------------------------------

#include <Arduino.h>
#include <cstdint>

namespace mclite {

class CompanionService {
public:
    void onContactMessage(const uint8_t* pubKey, uint32_t timestamp, const char* text) {
        (void)pubKey; (void)timestamp; (void)text;
    }
    void onChannelMessage(uint8_t channelIdx, uint32_t timestamp, const char* text) {
        (void)channelIdx; (void)timestamp; (void)text;
    }
    static CompanionService& instance() {
        static CompanionService inst;
        return inst;
    }
};

}  // namespace mclite
