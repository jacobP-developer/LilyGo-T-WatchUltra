// ESP-IDF compatibility: C++ wrapper implementation over the C ed25519 API

#include "../mc/Ed25519.h"

namespace mesh {

void Ed25519::sign(uint8_t sig[64], const uint8_t* message, size_t message_len,
                   const uint8_t pub[32], const uint8_t priv[64])
{
    ed25519_sign(sig, message, message_len, pub, priv);
}

bool Ed25519::verify(const uint8_t sig[64], const uint8_t pub[32],
                      const uint8_t* message, size_t message_len)
{
    return ed25519_verify(sig, message, message_len, pub) != 0;
}

void Ed25519::create_keypair(uint8_t pub[32], uint8_t priv[64], const uint8_t seed[32])
{
    ed25519_create_keypair(pub, priv, seed);
}

} // namespace mesh
