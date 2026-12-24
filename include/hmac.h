/**
 * @file hmac.h
 * @brief HMAC-SHA256 (RFC 2104).
 * @author Érick Radmann
 */

#pragma once

#include "monocypher.h"
#include "sha256.h"

/**
 * @brief HMAC-SHA256 with a key that can be reused.
 * @author Érick Radmann
 */
struct Hmac {
    Sha256 inner, outer;

    /**
     * @brief Prepares the key.
     * @param key bytes
     * @param length up to 64
     * @author Érick Radmann
     */
    Hmac(const u8* key, u32 length) {
        u8 pad[64];
        for (u32 i = 0; i < sizeof(pad); i++) pad[i] = (u8)((i < length ? key[i] : 0) ^ 0x36);
        inner.update(pad, sizeof(pad));
        for (u8& b : pad) b ^= 0x36 ^ 0x5C;
        outer.update(pad, sizeof(pad));
        crypto_wipe(pad, sizeof(pad));
    }

    /**
     * @brief Signs a message that is whole in memory.
     * @param message bytes
     * @param length number of bytes
     * @param result receives 32 bytes; may be the message itself
     * @author Érick Radmann
     */
    void sign(const void* message, u32 length, u8 result[32]) const {
        Sha256 hash = inner;
        hash.update(message, length);
        finish(hash, result);
    }

    /**
     * @brief Finishes a signature.
     * @param message copy of inner that already received the message
     * @param result receives 32 bytes
     * @author Érick Radmann
     */
    void finish(Sha256& message, u8 result[32]) const {
        message.finish(result);
        Sha256 last = outer;
        last.update(result, 32);
        last.finish(result);
    }
};
