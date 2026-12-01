#pragma once

// ESP-IDF compatibility: C++ wrapper over the C ed25519 API

#include <stddef.h>
#include <stdint.h>

// Include the C API
#include "ed_25519.h"

namespace mesh {

class Ed25519 {
public:
    // Sign a message
    static void sign(uint8_t sig[64], const uint8_t* message, size_t message_len,
                     const uint8_t pub[32], const uint8_t priv[64]);
    
    // Verify a signature
    static bool verify(const uint8_t sig[64], const uint8_t pub[32],
                       const uint8_t* message, size_t message_len);
    
    // Create a keypair from a seed
    static void create_keypair(uint8_t pub[32], uint8_t priv[64], const uint8_t seed[32]);
};

} // namespace mesh
