/**
 * @file memFuncs.cpp
 * @brief Funcoes de suporte que o GCC exige: memoria e inteiros de 64 bits.
 * @author Érick Radmann
 */

#include "kernelTypes.h"

/* O GCC pode gerar chamadas a estas funcoes mesmo em modo freestanding.
 * O atributo impede que ele troque os proprios loops por chamadas a elas. */
#define NO_LOOP_IDIOM __attribute__((optimize("no-tree-loop-distribute-patterns")))

/**
 * @brief Preenche uma regiao de memoria.
 * @param dst destino
 * @param value byte repetido
 * @param size tamanho em bytes
 * @return dst
 * @author Érick Radmann
 */
extern "C" NO_LOOP_IDIOM void* memset(void* dst, int value, size_t size) {
    for (size_t i = 0; i < size; i++) ((u8*)dst)[i] = (u8)value;
    return dst;
}

/**
 * @brief Copia memoria entre regioes que nao se sobrepoem.
 * @param dst destino
 * @param src origem
 * @param size tamanho em bytes
 * @return dst
 * @author Érick Radmann
 */
extern "C" NO_LOOP_IDIOM void* memcpy(void* dst, const void* src, size_t size) {
    for (size_t i = 0; i < size; i++) ((u8*)dst)[i] = ((const u8*)src)[i];
    return dst;
}

/* A libgcc do toolchain usa a ABI "windowed" e nao pode ser ligada a este
 * kernel (CALL0), entao as funcoes de 64 bits usadas ficam aqui. */

/**
 * @brief Deslocamento de 64 bits para a esquerda.
 * @param value valor
 * @param shift bits, de 0 a 63
 * @return resultado
 * @author Érick Radmann
 */
extern "C" u64 __ashldi3(u64 value, int shift) {
    u32 low = (u32)value, high = (u32)(value >> 32);
    if (shift >= 32) {
        high = low << (shift - 32);
        low = 0;
    } else if (shift > 0) {
        high = high << shift | low >> (32 - shift);
        low <<= shift;
    }
    return (u64)high << 32 | low;
}

/**
 * @brief Deslocamento de 64 bits para a direita, sem sinal.
 * @param value valor
 * @param shift bits, de 0 a 63
 * @return resultado
 * @author Érick Radmann
 */
extern "C" u64 __lshrdi3(u64 value, int shift) {
    u32 low = (u32)value, high = (u32)(value >> 32);
    if (shift >= 32) {
        low = high >> (shift - 32);
        high = 0;
    } else if (shift > 0) {
        low = low >> shift | high << (32 - shift);
        high >>= shift;
    }
    return (u64)high << 32 | low;
}

/**
 * @brief Inverte a ordem dos bytes de um valor de 64 bits.
 * @param value valor
 * @return valor invertido
 * @author Érick Radmann
 */
extern "C" u64 __bswapdi2(u64 value) {
    union { u64 word; u8 bytes[8]; } from = { value }, to;
    for (u32 i = 0; i < 8; i++) to.bytes[i] = from.bytes[7 - i];
    return to.word;
}
