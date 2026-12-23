/**
 * @file memFuncs.cpp
 * @brief memset e memcpy, exigidas pelo GCC sem libc.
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
