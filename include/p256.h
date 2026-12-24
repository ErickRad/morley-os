/**
 * @file p256.h
 * @brief ECDSA signatures with the curve P-256 and SHA-256 (FIPS 186-4), the kind that browsers accept in certificates.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Signs; checking signatures is not implemented.
 * @author Érick Radmann
 */
class P256 {
public:
    /**
     * @brief Calculates the public key.
     * @param secret 32 random bytes
     * @param result receives the two coordinates
     * @return false if the secret is not valid (try another; practically never happens)
     * @author Érick Radmann
     */
    static bool publicKey(const u8 secret[32], u8 result[64]);

    /**
     * @brief Signs.
     * @param secret valid secret key
     * @param digest SHA-256 of the message
     * @param signature receives r and s
     * @author Érick Radmann
     */
    static void sign(const u8 secret[32], const u8 digest[32], u8 signature[64]);
};
