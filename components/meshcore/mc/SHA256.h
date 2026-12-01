#pragma once

// ESP-IDF compatibility: SHA-256 + HMAC-SHA256 over mbedtls.
// Covers the subset of the Arduino "SHA256" library API that MeshCore uses:
//   update(const void*, size_t), finalize(void*, size_t),
//   resetHMAC(const void*, size_t), finalizeHMAC(const void*, size_t, void*, size_t)
// (finalize/finalizeHMAC take void* — callers pass &array and &uint16_t.)

#include <mbedtls/sha256.h>
#include <mbedtls/md.h>
#include <cstdint>
#include <cstring>

class SHA256 {
    mbedtls_sha256_context _hash;
    mbedtls_md_context_t   _hmac;
    bool _started;      // plain hash in progress
    bool _hmac_active;  // HMAC in progress
    bool _hmac_setup;   // md context configured for HMAC

public:
    SHA256() : _started(false), _hmac_active(false), _hmac_setup(false) {
        mbedtls_sha256_init(&_hash);
        mbedtls_md_init(&_hmac);
    }

    ~SHA256() {
        mbedtls_sha256_free(&_hash);
        mbedtls_md_free(&_hmac);
    }

    void update(const void* data, size_t len) {
        if (_hmac_active) {
            mbedtls_md_hmac_update(&_hmac, (const unsigned char*)data, len);
        } else {
            if (!_started) {
                mbedtls_sha256_starts(&_hash, 0);
                _started = true;
            }
            mbedtls_sha256_update(&_hash, (const unsigned char*)data, len);
        }
    }

    void finalize(void* out, size_t len) {
        unsigned char tmp[32];
        memset(tmp, 0, sizeof(tmp));
        if (_hmac_active) {
            mbedtls_md_hmac_finish(&_hmac, tmp);
            _hmac_active = false;
        } else if (_started) {
            mbedtls_sha256_finish(&_hash, tmp);
            _started = false;
        }
        if (len) memcpy(out, tmp, len < sizeof(tmp) ? len : sizeof(tmp));
    }

    void resetHMAC(const void* key, size_t keyLen) {
        if (!_hmac_setup) {
            const mbedtls_md_info_t* info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
            mbedtls_md_setup(&_hmac, info, 1);
            _hmac_setup = true;
        }
        mbedtls_md_hmac_starts(&_hmac, (const unsigned char*)key, keyLen);
        _hmac_active = true;
    }

    void finalizeHMAC(const void* key, size_t keyLen, void* hash, size_t hashLen) {
        (void)key;      // key already captured by resetHMAC
        (void)keyLen;
        finalize(hash, hashLen);
    }
};
