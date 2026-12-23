/**
 * @file random.h
 * @brief Random number generator for cryptography.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief ChaCha20 generator with a secret seed.
 * 
 * With the radio off, the chip RNG has no guaranteed entropy source. So
 * security comes from the seed sent by the PC (tools/morley-ssh.py --setup);
 * chip noise is only mixed into it.
 * Use from a single thread.
 * @author Érick Radmann
 */
class Random {
public:
    /**
     * @brief Mixes the stored seed with chip noise.
     * @param seed secret seed
     * @param length seed size
     * @param nextSeed receives the seed that must replace the current one BEFORE fill is used
     * @author Érick Radmann
     */
    static void init(const u8* seed, u32 length, u8 nextSeed[32]);

    /**
     * @brief Collects chip noise directly, without the generator.
     *
     * unpredictable only while the radio is on
     * @param out receives 32 bytes
     * @author Érick Radmann
     */
    static void noise(u8 out[32]);

    /**
     * @brief Generates random bytes.
     * @param out destination
     * @param length number of bytes
     * @author Érick Radmann
     */
    static void fill(u8* out, u32 length);
};
