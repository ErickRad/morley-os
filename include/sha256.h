/**
 * @file sha256.h
 * @brief SHA-256 (FIPS 180-4).
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Calculo incremental de SHA-256.
 * @author Érick Radmann
 */
class Sha256 {
public:
    /**
     * @brief Comeca um novo calculo.
     * @author Érick Radmann
     */
    Sha256();

    /**
     * @brief Acrescenta dados.
     * @param data bytes
     * @param length quantidade de bytes
     * @author Érick Radmann
     */
    void update(const void* data, u32 length);

    /**
     * @brief Termina o calculo.
     * @param digest recebe 32 bytes
     * @author Érick Radmann
     */
    void finish(u8 digest[32]);

private:
    /**
     * @brief Processa o bloco completo de 64 bytes.
     * @author Érick Radmann
     */
    void processBlock();

    u32 state[8];
    u8 block[64];
    u32 total;
};
