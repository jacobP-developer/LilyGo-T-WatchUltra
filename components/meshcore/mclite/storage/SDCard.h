#pragma once

// Stub SDCard for the T-Watch-Ultra port: the watch has no SD slot, so the
// card is never mounted and every file operation fails. MCLite layers are
// written to degrade gracefully (RAM-only history, config via NVS shim).

#include <Arduino.h>

namespace mclite {

class SDCard {
public:
    bool init() { return false; }
    bool isMounted() const { return false; }

    bool fileExists(const char* path) { (void)path; return false; }
    bool dirExists(const char* path) { (void)path; return false; }
    String readFile(const char* path, size_t maxSize = 32768) {
        (void)path; (void)maxSize; return String();
    }
    bool writeFile(const char* path, const String& content) {
        (void)path; (void)content; return false;
    }
    bool writeAtomic(const char* path, const String& content) {
        (void)path; (void)content; return false;
    }
    bool appendFile(const char* path, const String& content) {
        (void)path; (void)content; return false;
    }
    bool mkdir(const char* path) { (void)path; return false; }
    bool remove(const char* path) { (void)path; return false; }

    static SDCard& instance() {
        static SDCard inst;
        return inst;
    }

private:
    SDCard() = default;
    bool _mounted = false;
};

}  // namespace mclite
