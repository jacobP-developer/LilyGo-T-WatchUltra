#pragma once

// ---------------------------------------------------------------------------
// Shim for MCLite's <helpers/radiolib/CustomSX1262Wrapper.h>. This is the
// mesh::Radio implementation the Dispatcher drives, ported from MeshCore's
// RadioLibWrapper semantics onto the lora_ctl raw API:
//   - recvRaw() returns a packet when RX_DONE and re-arms continuous RX
//   - preamble SF<=8 -> 32, else 16 (interoperability with MeshCore 1.16)
//   - packetScore() matches RadioLibWrapper (SNR threshold per SF)
//   - getEstAirtimeFor() = LoRa time-on-air in ms (RadioLib formula)
//   - noise-floor sampling in loop(), isReceiving() via instantaneous RSSI
// TX is blocking (lora_ll_send) — the Dispatcher's isSendComplete() contract
// is satisfied by completing the send inside startSendRaw().
// ---------------------------------------------------------------------------

#include <Mesh.h>
#include <Arduino.h>
#include <helpers/radiolib/CustomSX1262.h>

// Blocking TX through the LoRa worker's raw path (defined in the link layer).
extern "C" esp_err_t meshcore_ll_send_blocking(const uint8_t* data, size_t len);

class CustomSX1262Wrapper : public mesh::Radio {
public:
    CustomSX1262Wrapper(CustomSX1262& radio, mesh::MainBoard& board)
        : _radio(radio), _board(board),
          _noise_floor(0), _threshold(0), _cad_enabled(false),
          _num_floor_samples(0), _floor_sample_sum(0),
          _tx_done(false), _sending(false)
    {
        _sf = _radio.getSpreadingFactor();
    }

    void begin() override {
        _noise_floor = 0;
        _threshold = 0;
        _cad_enabled = false;
        _num_floor_samples = 0;
        _floor_sample_sum = 0;
        _sf = _radio.getSpreadingFactor();
    }

    int recvRaw(uint8_t* bytes, int sz) override {
        int n = lora_ll_recv((uint8_t*)bytes, (size_t)sz);
        if (n > 0) {
            ESP_LOGI("MCRX", "%d bytes RSSI %d SNR %.1f", n,
                     (int)_radio.lastRssiRaw(), (double)_radio.lastSnrRaw());
        }
        return n;
    }

    uint32_t getEstAirtimeFor(int len_bytes) override {
        return calcTimeOnAirMs(len_bytes);
    }

    float packetScore(float snr, int packet_len) override {
        return packetScoreInt(snr, (int)_radio.getSpreadingFactor(), packet_len);
    }

    bool startSendRaw(const uint8_t* bytes, int len) override {
        _board.onBeforeTransmit();
        _sending = true;
        // Blocking: full airtime happens here. The Dispatcher sees
        // isSendComplete() on the next loop iteration.
        esp_err_t err = meshcore_ll_send_blocking(bytes, (size_t)len);
        _sending = false;
        if (err == ESP_OK) {
            _tx_done = true;
            _n_sent++;
            return true;
        }
        _board.onAfterTransmit();
        return false;
    }

    bool isSendComplete() override {
        if (_tx_done) {
            _tx_done = false;
            return true;
        }
        return false;
    }

    void onSendFinished() override {
        _board.onAfterTransmit();
        // Radio is already back in continuous RX (lora_ll_send re-arms).
    }

    bool isInRecvMode() const override {
        return !_sending;   // RX is continuous; only TX interrupts it
    }

    int getNoiseFloor() const override { return _noise_floor; }

    void triggerNoiseFloorCalibrate(int threshold) override {
        _threshold = (int16_t)threshold;
        if (_num_floor_samples >= NUM_FLOOR_SAMPLES) {
            _num_floor_samples = 0;
            _floor_sample_sum = 0;
        }
    }

    void setCADEnabled(bool enable) override { _cad_enabled = enable; }

    void resetAGC() override { /* analog front-end reset not available */ }

    bool isReceiving() override {
        if (_sending) return false;
        // RSSI-based channel activity detection (interference threshold).
        if (_threshold != 0) {
            int rssi = _radio.currentRSSI();
            if (rssi > _noise_floor + _threshold) return true;
        }
        return false;
    }

    void loop() override {
        if (_sending) return;
        if (_num_floor_samples < NUM_FLOOR_SAMPLES) {
            int rssi = _radio.currentRSSI();
            if (rssi < _noise_floor + SAMPLING_THRESHOLD) {
                _num_floor_samples++;
                _floor_sample_sum += rssi;
            }
        } else if (_floor_sample_sum != 0) {
            _noise_floor = _floor_sample_sum / NUM_FLOOR_SAMPLES;
            if (_noise_floor < -120) _noise_floor = -120;
            _floor_sample_sum = 0;
        }
    }

    float getLastRSSI() const override {
        return (float)_radio.lastRssiRaw();
    }

    float getLastSNR() const override {
        return _radio.lastSnrRaw();
    }

    uint32_t getPacketsSent() const { return _n_sent; }

private:
    static constexpr int NUM_FLOOR_SAMPLES = 64;
    static constexpr int SAMPLING_THRESHOLD = 14;

    // Approximate SNR threshold per SF for successful reception (Semtech
    // datasheets) — verbatim from RadioLibWrapper.
    static float snr_threshold(uint8_t sf) {
        static const float t[] = { -7.5f, -10.0f, -12.5f, -15.0f, -17.5f, -20.0f };
        return (sf >= 7 && sf <= 12) ? t[sf - 7] : 0.0f;
    }

    static float packetScoreInt(float snr, int sf, int packet_len) {
        if (sf < 7) return 0.0f;
        float thr = snr_threshold((uint8_t)sf);
        if (snr < thr) return 0.0f;
        float success_rate = (snr - thr) / 10.0f;
        float collision_penalty = 1.0f - (packet_len / 256.0f);
        float v = success_rate * collision_penalty;
        if (v < 0.0f) v = 0.0f;
        if (v > 1.0f) v = 1.0f;
        return v;
    }

    // LoRa time-on-air, ms — port of RadioLib's calculateTimeOnAir for
    // explicit header + CRC on + LDRO as configured.
    uint32_t calcTimeOnAirMs(int len_bytes) const {
        uint8_t sf = _radio.getSpreadingFactor();
        uint32_t bw_hz = _radio.getBandwidthHz();
        if (bw_hz == 0 || sf < 5) return 0;
        uint8_t cr = _radio.getCodingRate();
        uint8_t preamble = _radio.getPreambleLength();
        if (cr < 1 || cr > 4) cr = 1;

        // symbol duration in us: 2^sf * 1e6 / bw_hz
        uint64_t sym_us = ((uint64_t)1 << sf) * 1000000ULL / bw_hz;

        bool ldro = sym_us > 16000;
        uint8_t de = ldro ? 1 : 0;

        // payload symbol count (explicit header, CRC on)
        int numerator = 8 * len_bytes - 4 * sf + 28 + 16 - 20 * 0;
        int denom = 4 * (sf - 2 * de);
        if (denom <= 0) return 0;
        int interm = (numerator > 0) ? ((numerator + denom - 1) / denom) : 0;
        int payload_symbols = 8 + interm * (cr + 4);

        // preamble + 4.25 sync symbols
        uint64_t preamble_us = ((uint64_t)(preamble * 4 + 17) * sym_us) / 4;
        uint64_t payload_us = (uint64_t)payload_symbols * sym_us;
        return (uint32_t)((preamble_us + payload_us + 999) / 1000);
    }

    CustomSX1262& _radio;
    mesh::MainBoard& _board;
    int16_t _noise_floor;
    int16_t _threshold;
    bool _cad_enabled;
    uint16_t _num_floor_samples;
    int32_t _floor_sample_sum;
    uint8_t _sf;
    volatile bool _tx_done;
    volatile bool _sending;
    uint32_t _n_sent = 0;
};
