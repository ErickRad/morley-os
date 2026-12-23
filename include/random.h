/**
 * @file random.h
 * @brief Gerador de numeros aleatorios para criptografia.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Gerador ChaCha20 com semente secreta.
 * 
 * Sem o PLL, o RNG do chip nao tem fonte de entropia garantida. Por isso a
 * seguranca vem da semente enviada pelo PC (tools/morley-ssh.py --setup); o
 * ruido do chip so e misturado a ela.
 * Usar de uma unica thread.
 * @author Érick Radmann
 */
class Random {
public:
    /**
     * @brief Mistura a semente guardada com o ruido do chip.
     * @param seed semente secreta
     * @param length tamanho da semente
     * @param nextSeed recebe a semente que deve substituir a atual ANTES de usar fill
     * @author Érick Radmann
     */
    static void init(const u8* seed, u32 length, u8 nextSeed[32]);

    /**
     * @brief Gera bytes aleatorios.
     * @param out destino
     * @param length quantidade de bytes
     * @author Érick Radmann
     */
    static void fill(u8* out, u32 length);
};
