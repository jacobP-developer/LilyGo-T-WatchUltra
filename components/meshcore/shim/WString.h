#pragma once

// ---------------------------------------------------------------------------
// Minimal Arduino String over std::string — covers exactly the API subset the
// vendored MCLite sources use (ConfigManager, MessageStore, stores, MCLiteMesh).
// ---------------------------------------------------------------------------

#include <string>
#include <cstdint>
#include <cstring>
#include <cctype>
#include <cstdio>

class String {
public:
    String() {}
    String(const char* s) : _s(s ? s : "") {}
    String(const char* s, size_t len) : _s(s ? s : "", s ? len : 0) {}
    String(const String& o) : _s(o._s) {}
    String(char c) : _s(1, c) {}
    String(int v) : _s(std::to_string(v)) {}
    String(unsigned v) : _s(std::to_string(v)) {}
    String(long v) : _s(std::to_string(v)) {}
    String(unsigned long v) : _s(std::to_string(v)) {}
    String(float v) { char b[32]; snprintf(b, sizeof(b), "%.2f", v); _s = b; }
    String(double v) { char b[32]; snprintf(b, sizeof(b), "%.6f", v); _s = b; }

    // ----- std::string interop (lets the rest of the code use std APIs) -----
    String(const std::string& s) : _s(s) {}
    const std::string& std_str() const { return _s; }

    // ----- capacity -----
    size_t length() const { return _s.size(); }
    size_t size() const { return _s.size(); }
    bool isEmpty() const { return _s.empty(); }
    void clear() { _s.clear(); }
    void reserve(size_t n) { _s.reserve(n); }
    char charAt(size_t i) const { return i < _s.size() ? _s[i] : '\0'; }
    char operator[](size_t i) const { return i < _s.size() ? _s[i] : '\0'; }

    const char* c_str() const { return _s.c_str(); }

    // ----- search -----
    int indexOf(char c) const {
        size_t p = _s.find(c);
        return p == std::string::npos ? -1 : (int)p;
    }
    int indexOf(const char* s) const {
        size_t p = _s.find(s ? s : "");
        return p == std::string::npos ? -1 : (int)p;
    }
    int indexOf(const String& s) const { return indexOf(s.c_str()); }
    int lastIndexOf(char c) const {
        size_t p = _s.rfind(c);
        return p == std::string::npos ? -1 : (int)p;
    }
    bool startsWith(const String& prefix) const {
        return _s.rfind(prefix._s, 0) == 0;
    }
    bool endsWith(const String& suffix) const {
        if (suffix._s.size() > _s.size()) return false;
        return _s.compare(_s.size() - suffix._s.size(), suffix._s.size(),
                          suffix._s) == 0;
    }

    // ----- transform (Arduino semantics return new/modified copies) -----
    String substring(size_t from) const {
        if (from >= _s.size()) return String();
        return String(_s.substr(from));
    }
    String substring(size_t from, size_t to) const {
        if (from >= _s.size()) return String();
        if (to > _s.size()) to = _s.size();
        if (to <= from) return String();
        return String(_s.substr(from, to - from));
    }
    void trim() {
        size_t b = 0;
        while (b < _s.size() && isspace((unsigned char)_s[b])) b++;
        size_t e = _s.size();
        while (e > b && isspace((unsigned char)_s[e - 1])) e--;
        _s = _s.substr(b, e - b);
    }
    void toLowerCase() {
        for (auto& c : _s) c = (char)tolower((unsigned char)c);
    }
    void toUpperCase() {
        for (auto& c : _s) c = (char)toupper((unsigned char)c);
    }
    void replace(const String& from, const String& to) {
        if (from._s.empty()) return;
        size_t pos = 0;
        while ((pos = _s.find(from._s, pos)) != std::string::npos) {
            _s.replace(pos, from._s.size(), to._s);
            pos += to._s.size();
        }
    }
    void remove(size_t from, size_t count) {
        if (from < _s.size()) _s.erase(from, count);
    }

    long toInt() const { return strtol(_s.c_str(), nullptr, 10); }
    float toFloat() const { return strtof(_s.c_str(), nullptr); }

    // ----- Stream-style interface (required by ArduinoJson when a String is
    // used as a JSON source/destination) -----
    int read() {
        if (_s.empty()) return -1;
        char c = _s[0];
        _s.erase(0, 1);
        return (unsigned char)c;
    }
    size_t readBytes(char* buf, size_t len) {
        size_t n = len < _s.size() ? len : _s.size();
        if (n) { _s.copy(buf, n); _s.erase(0, n); }
        return n;
    }
    size_t write(uint8_t c) { _s += (char)c; return 1; }
    size_t write(const uint8_t* buf, size_t n) {
        if (buf) _s.append((const char*)buf, n);
        return n;
    }

    // ----- concat / assign -----
    void concat(const String& o) { _s += o._s; }
    void concat(const char* s) { if (s) _s += s; }
    void concat(char c) { _s += c; }

    String& operator+=(const String& o) { _s += o._s; return *this; }
    String& operator+=(const char* s) { if (s) _s += s; return *this; }
    String& operator+=(char c) { _s += c; return *this; }
    String& operator=(const String& o) { _s = o._s; return *this; }
    String& operator=(const char* s) { _s = s ? s : ""; return *this; }
    String& operator=(char c) { _s.assign(1, c); return *this; }

    friend String operator+(const String& a, const String& b) {
        return String(a._s + b._s);
    }
    friend String operator+(const String& a, const char* b) {
        return String(a._s + (b ? b : ""));
    }
    friend String operator+(const char* a, const String& b) {
        return String(std::string(a ? a : "") + b._s);
    }
    friend String operator+(const String& a, char b) {
        return String(a._s + std::string(1, b));
    }

    friend bool operator==(const String& a, const String& b) { return a._s == b._s; }
    friend bool operator==(const String& a, const char* b) { return a._s == (b ? b : ""); }
    friend bool operator==(const char* a, const String& b) { return (a ? a : "") == b._s; }
    friend bool operator!=(const String& a, const String& b) { return a._s != b._s; }
    friend bool operator!=(const String& a, const char* b) { return a._s != (b ? b : ""); }
    friend bool operator!=(const char* a, const String& b) { return (a ? a : "") != b._s; }

    bool equalsIgnoreCase(const String& o) const {
        if (_s.size() != o._s.size()) return false;
        for (size_t i = 0; i < _s.size(); i++) {
            if (tolower((unsigned char)_s[i]) != tolower((unsigned char)o._s[i]))
                return false;
        }
        return true;
    }

    // Arduino iteration support used by ranged-for in some libs
    // (not needed by the vendored set).

private:
    std::string _s;
};
