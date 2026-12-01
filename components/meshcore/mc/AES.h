#pragma once

// ESP-IDF compatibility: AES single-block ECB wrapper over mbedtls.
// Covers the subset of the Arduino AES library API MeshCore uses in
// mc/Utils.cpp: setKey(key, keyBytes), encryptBlock(dst, src),
// decryptBlock(dst, src). CIPHER_BLOCK_SIZE lives in MeshCore.h.

#include <mbedtls/aes.h>
#include <cstdint>

class AES128 {
    mbedtls_aes_context _enc;
    mbedtls_aes_context _dec;
    bool _ready;

public:
    AES128() : _ready(false) {
        mbedtls_aes_init(&_enc);
        mbedtls_aes_init(&_dec);
    }

    ~AES128() {
        mbedtls_aes_free(&_enc);
        mbedtls_aes_free(&_dec);
    }

    void setKey(const uint8_t* key, size_t keyBytes) {
        if (keyBytes != 16 && keyBytes != 24 && keyBytes != 32) return;
        mbedtls_aes_setkey_enc(&_enc, key, (unsigned int)(keyBytes * 8));
        mbedtls_aes_setkey_dec(&_dec, key, (unsigned int)(keyBytes * 8));
        _ready = true;
    }

    void encryptBlock(void* dest, const void* src) {
        if (_ready)
            mbedtls_aes_crypt_ecb(&_enc, MBEDTLS_AES_ENCRYPT,
                                  (const unsigned char*)src, (unsigned char*)dest);
    }

    void decryptBlock(void* dest, const void* src) {
        if (_ready)
            mbedtls_aes_crypt_ecb(&_dec, MBEDTLS_AES_DECRYPT,
                                  (const unsigned char*)src, (unsigned char*)dest);
    }
};
