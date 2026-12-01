#pragma once

// ---------------------------------------------------------------------------
// Minimal CayenneLPP (Cayenne Low Power Payload) buffer builder — only the
// record types MCLiteMesh emits for MeshCore telemetry: voltage (116),
// GPS (136). Standard TLV format: 1-byte channel, 1-byte type, payload.
// ---------------------------------------------------------------------------

#include <cstdint>
#include <cstddef>
#include <cstring>

class CayenneLPP {
public:
    explicit CayenneLPP(uint8_t size) : _size(size) {
        _buf = new uint8_t[size];
        reset();
    }
    ~CayenneLPP() { delete[] _buf; }

    void reset() { _cursor = 0; }

    uint8_t getSize() const { return _cursor; }
    uint8_t* getBuffer() { return _buf; }
    const uint8_t* getBuffer() const { return _buf; }
    uint8_t copy(uint8_t* dest) {
        memcpy(dest, _buf, _cursor);
        return _cursor;
    }

    // Type 116, 2 bytes: centivolts (value * 100), big-endian.
    bool addVoltage(uint8_t channel, float volts) {
        if (_cursor + 4 > _size) return false;
        uint16_t raw = (uint16_t)(volts * 100.0f);
        _buf[_cursor++] = channel;
        _buf[_cursor++] = 116;
        _buf[_cursor++] = (uint8_t)(raw >> 8);
        _buf[_cursor++] = (uint8_t)(raw & 0xFF);
        return true;
    }

    // Type 136, 9 bytes: lat / lon /1e4 deg, alt /100 m, signed, big-endian.
    bool addGPS(uint8_t channel, float lat, float lon, float alt_m) {
        if (_cursor + 11 > _size) return false;
        int32_t la = (int32_t)(lat * 10000.0f);
        int32_t lo = (int32_t)(lon * 10000.0f);
        int32_t al = (int32_t)(alt_m * 100.0f);
        _buf[_cursor++] = channel;
        _buf[_cursor++] = 136;
        _buf[_cursor++] = (uint8_t)(la >> 16);
        _buf[_cursor++] = (uint8_t)(la >> 8);
        _buf[_cursor++] = (uint8_t)la;
        _buf[_cursor++] = (uint8_t)(lo >> 16);
        _buf[_cursor++] = (uint8_t)(lo >> 8);
        _buf[_cursor++] = (uint8_t)lo;
        _buf[_cursor++] = (uint8_t)(al >> 16);
        _buf[_cursor++] = (uint8_t)(al >> 8);
        _buf[_cursor++] = (uint8_t)al;
        return true;
    }

    // Type 103, 2 bytes: temperature, signed, /10 degC.
    bool addTemperature(uint8_t channel, float deg_c) {
        if (_cursor + 4 > _size) return false;
        int16_t raw = (int16_t)(deg_c * 10.0f);
        _buf[_cursor++] = channel;
        _buf[_cursor++] = 103;
        _buf[_cursor++] = (uint8_t)(raw >> 8);
        _buf[_cursor++] = (uint8_t)(raw & 0xFF);
        return true;
    }

    // Type 1, 2 bytes: digital out.
    bool addDigitalOutput(uint8_t channel, uint8_t value) {
        if (_cursor + 3 > _size) return false;
        _buf[_cursor++] = channel;
        _buf[_cursor++] = 1;
        _buf[_cursor++] = value;
        return true;
    }

private:
    uint8_t* _buf;
    uint8_t  _size;
    uint8_t  _cursor = 0;
};
