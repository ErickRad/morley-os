/**
 * @file sha256.h
 * @brief SHA-256 (FIPS 180-4).
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Incremental SHA-256 computation.
 * @author Érick Radmann
 */
class Sha256 {
public:
    /**
     * @brief Starts a new computation.
     * @author Érick Radmann
     */
    Sha256();

    /**
     * @brief Adds data.
     * @param data bytes
     * @param length number of bytes
     * @author Érick Radmann
     */
    void update(const void* data, u32 length);

    /**
     * @brief Finishes the computation.
     * @param digest receives 32 bytes
     * @author Érick Radmann
     */
    void finish(u8 digest[32]);

private:
    /**
     * @brief Processes the full 64-byte block.
     * @author Érick Radmann
     */
    void processBlock();

    u32 state[8];
    u8 block[64];
    u32 total;
};
