/**
 * @file sha1.h
 * @brief SHA-1 and the functions WPA2 builds on it.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Incremental SHA-1 (FIPS 180-4). Only for WPA2, which requires it.
 * @author Érick Radmann
 */
class Sha1 {
public:
    /**
     * @brief Starts a new computation.
     * @author Érick Radmann
     */
    Sha1();

    /**
     * @brief Adds data.
     * @param data bytes
     * @param length number of bytes
     * @author Érick Radmann
     */
    void update(const void* data, u32 length);

    /**
     * @brief Finishes the computation.
     * @param digest receives 20 bytes
     * @author Érick Radmann
     */
    void finish(u8 digest[20]);

private:
    /**
     * @brief Processes the full 64-byte block.
     * @author Érick Radmann
     */
    void processBlock();

    u32 state[5];
    u8 block[64];
    u32 total;
};

/**
 * @brief HMAC-SHA1 (RFC 2104) with a key that can be reused.
 * @author Érick Radmann
 */
class HmacSha1 {
public:
    /**
     * @brief Prepares the key.
     * @param key secret
     * @param length key bytes, up to 64
     * @author Érick Radmann
     */
    HmacSha1(const u8* key, u32 length);

    /**
     * @brief Authenticates a message.
     * @param data message
     * @param length message bytes
     * @param digest receives 20 bytes; may be the same memory as data
     * @author Érick Radmann
     */
    void compute(const void* data, u32 length, u8 digest[20]) const;

private:
    Sha1 inner, outer; /* states after the padded key */
};

/**
 * @brief Derives the 256-bit WPA2 key from a password: PBKDF2-HMAC-SHA1, 4096 rounds.
 *
 * takes a few tenths of a second on the ESP32
 * @param password 8 to 63 characters
 * @param passwordLength password bytes
 * @param name network name
 * @param nameLength name bytes, up to 32
 * @param key receives 32 bytes
 * @author Érick Radmann
 */
void wpaPasswordKey(const char* password, u32 passwordLength, const char* name, u32 nameLength, u8 key[32]);
