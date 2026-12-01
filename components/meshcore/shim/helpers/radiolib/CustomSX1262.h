#pragma once

// ---------------------------------------------------------------------------
// Shim for MCLite's <helpers/radiolib/CustomSX1262.h>. The real class is a
// RadioLib SX1262 with custom init; here it is a thin configuration surface
// over the firmware's lora_ctl exclusive raw mode (claim parks the LoRa
// worker, lora_ll_* drive the chip directly). std_init() is where the radio
// is claimed and brought to a known state.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <Arduino.h>

extern "C" {
#include "lora_ctl.h"
}

class CustomSX1262 {
public:
    CustomSX1262() {}

    // MeshCore's std_init: claim the radio and apply a known-good base
    // configuration. `pin_module` (RadioLib Module*) is ignored — the SPI
    // bus and pins are already set up by board init.
    bool std_init(void* pin_module = nullptr) {
        (void)pin_module;
        if (lora_ctl_claim_exclusive(3000) != ESP_OK) {
            return false;
        }
        lora_radio_params_t p = { 0 };
        p.tx_power_dbm = -128;   // keep for now; MeshManager applies config power
        return lora_ll_apply(&p) == ESP_OK;
    }

    void setFrequency(float mhz) {
        _freq_hz = (uint32_t)(mhz * 1000000.0f + 0.5f);
        apply();
    }
    void setSpreadingFactor(uint8_t sf) { _sf = sf; apply(); }
    void setPreambleLength(uint8_t len) { _preamble = len; apply(); }
    void setBandwidth(float khz) { _bw_hz = (uint32_t)(khz * 1000.0f + 0.5f); apply(); }
    void setCodingRate(uint8_t denom) { _cr_denom = denom; apply(); }
    void setOutputPower(int8_t dbm) { _power = dbm; apply(); }

    uint8_t getSpreadingFactor() const { return _sf; }
    float   getFrequency() const { return (float)_freq_hz / 1000000.0f; }
    uint32_t getFrequencyHz() const { return _freq_hz; }
    uint8_t  getPreambleLength() const { return _preamble; }
    uint32_t getBandwidthHz() const { return _bw_hz; }
    uint8_t  getCodingRate() const { return _cr_denom; }

    // last received packet metadata (filled by the wrapper's recvRaw)
    int8_t lastRssiRaw() const { return lora_ll_last_rssi(); }
    float  lastSnrRaw() const { return lora_ll_last_snr(); }
    int    currentRSSI() { return lora_ll_current_rssi(); }

    // Release the claim (mesh stack shutdown path).
    void release() {
        lora_ctl_release_exclusive();
    }

private:
    void apply() {
        lora_radio_params_t p = { 0 };
        p.freq_hz = _freq_hz;
        p.sf = _sf;
        p.bw_hz = _bw_hz;
        p.cr_denom = _cr_denom;
        p.preamble = _preamble;
        p.tx_power_dbm = _power;
        lora_ll_apply(&p);
    }

    uint32_t _freq_hz = 869618000u;
    uint8_t  _sf = 8;
    uint32_t _bw_hz = 62500;
    uint8_t  _cr_denom = 8;
    uint8_t  _preamble = 32;
    int8_t   _power = 22;
};
