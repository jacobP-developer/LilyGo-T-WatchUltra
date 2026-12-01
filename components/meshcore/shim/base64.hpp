#pragma once

// ---------------------------------------------------------------------------
// Minimal base64 codec matching the single-header "base64.hpp" library that
// MeshCore's BaseChatMesh links against. Only decode_base64/encode_base64 are
// used (channel PSK handling).
// ---------------------------------------------------------------------------

#include <cstdint>
#include <cstddef>
#include <cstring>

static const char _b64_alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
    "abcdefghijklmnopqrstuvwxyz"
    "0123456789+/";

// Decodes `in_len` base64 chars into `out`. Returns decoded byte count,
// or -1 on invalid input.
inline int decode_base64(const unsigned char* in, size_t in_len,
                         unsigned char* out) {
    int out_len = 0;
    uint32_t acc = 0;
    int nbits = 0;
    for (size_t i = 0; i < in_len; i++) {
        char c = (char)in[i];
        if (c == '=' || c == '\r' || c == '\n') continue;
        const char* p = strchr(_b64_alphabet, c);
        if (!p || c == '\0') return -1;
        acc = (acc << 6) | (uint32_t)(p - _b64_alphabet);
        nbits += 6;
        if (nbits >= 8) {
            nbits -= 8;
            out[out_len++] = (unsigned char)((acc >> nbits) & 0xFF);
        }
    }
    return out_len;
}

// Encodes `in_len` bytes; `out` must hold >= 4*((in_len+2)/3) + 1 bytes.
// NUL-terminates and returns the number of chars written (no newline).
inline size_t encode_base64(const unsigned char* in, size_t in_len,
                            unsigned char* out) {
    size_t o = 0;
    size_t i = 0;
    for (; i + 3 <= in_len; i += 3) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        out[o++] = _b64_alphabet[(v >> 18) & 0x3F];
        out[o++] = _b64_alphabet[(v >> 12) & 0x3F];
        out[o++] = _b64_alphabet[(v >> 6) & 0x3F];
        out[o++] = _b64_alphabet[v & 0x3F];
    }
    size_t rem = in_len - i;
    if (rem == 1) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = _b64_alphabet[(v >> 18) & 0x3F];
        out[o++] = _b64_alphabet[(v >> 12) & 0x3F];
        out[o++] = '=';
        out[o++] = '=';
    } else if (rem == 2) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
        out[o++] = _b64_alphabet[(v >> 18) & 0x3F];
        out[o++] = _b64_alphabet[(v >> 12) & 0x3F];
        out[o++] = _b64_alphabet[(v >> 6) & 0x3F];
        out[o++] = '=';
    }
    out[o] = '\0';
    return o;
}
