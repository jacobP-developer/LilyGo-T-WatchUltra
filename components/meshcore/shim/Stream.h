#pragma once

// ---------------------------------------------------------------------------
// Minimal Arduino Stream/Print shim. The MeshCore core uses Stream only for
// Identity::readFrom/writeFrom/printTo and debug paths; Serial is a null sink
// routed to ESP_LOG (compile with MESH_PACKET_LOGGING=0 to mute entirely).
// ---------------------------------------------------------------------------

#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cstdarg>

#include "esp_log.h"
#include "WString.h"

class Print {
public:
    virtual ~Print() {}
    virtual size_t write(uint8_t b) = 0;
    virtual size_t write(const uint8_t* buf, size_t len) {
        size_t n = 0;
        while (len--) n += write(*buf++);
        return n;
    }
    size_t write(const char* s) { return s ? write((const uint8_t*)s, strlen(s)) : 0; }

    virtual size_t print(const char* s) { return write(s); }
    size_t print(char c) { return write((uint8_t)c); }
    size_t print(int v) { char b[16]; snprintf(b, sizeof(b), "%d", v); return write(b); }
    size_t print(unsigned v) { char b[16]; snprintf(b, sizeof(b), "%u", v); return write(b); }
    size_t print(long v) { char b[24]; snprintf(b, sizeof(b), "%ld", v); return write(b); }
    size_t print(unsigned long v) { char b[24]; snprintf(b, sizeof(b), "%lu", v); return write(b); }
    size_t print(double v) { char b[32]; snprintf(b, sizeof(b), "%.2f", v); return write(b); }
    size_t print(const String& s) { return write(s.c_str()); }

    size_t println() { return write("\r\n"); }
    size_t println(const char* s) { size_t n = print(s); n += println(); return n; }
    size_t println(const String& s) { size_t n = print(s); n += println(); return n; }
    size_t println(int v) { size_t n = print(v); n += println(); return n; }
    size_t println(unsigned v) { size_t n = print(v); n += println(); return n; }
    size_t println(long v) { size_t n = print(v); n += println(); return n; }
    size_t println(unsigned long v) { size_t n = print(v); n += println(); return n; }
    size_t println(double v) { size_t n = print(v); n += println(); return n; }

    size_t printf(const char* fmt, ...) __attribute__((format(printf, 2, 3)));
};

inline size_t Print::printf(const char* fmt, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return 0;
    if ((size_t)n >= sizeof(buf)) n = sizeof(buf) - 1;
    return write((const uint8_t*)buf, (size_t)n);
}

class Stream : public Print {
public:
    virtual int available() { return 0; }
    virtual int read() { return -1; }
    virtual int peek() { return -1; }
    virtual void flush() {}

    size_t readBytes(uint8_t* buf, size_t len) {
        size_t n = 0;
        while (n < len) {
            int c = read();
            if (c < 0) break;
            buf[n++] = (uint8_t)c;
        }
        return n;
    }
};

// Debug serial sink -> ESP_LOG. Always compiled; mute by leaving the debug
// build flags off (MESH_PACKET_LOGGING / MESH_DEBUG / BRIDGE_DEBUG = 0).
class NullSerial : public Stream {
public:
    size_t write(uint8_t b) override {
        if (b == '\n') _flush_line();
        else if (b != '\r' && _pos < sizeof(_buf) - 1) _buf[_pos++] = (char)b;
        return 1;
    }
    size_t write(const uint8_t* buf, size_t len) override {
        for (size_t i = 0; i < len; i++) write(buf[i]);
        return len;
    }
private:
    void _flush_line() {
        _buf[_pos] = '\0';
        if (_pos) ESP_LOGI("MC", "%s", _buf);
        _pos = 0;
    }
    char _buf[256];
    size_t _pos = 0;
};

// Single shared instance (C++17 inline variable — header-only component).
inline NullSerial Serial;
