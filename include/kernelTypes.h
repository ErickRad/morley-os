/**
 * @file kernelTypes.h
 * @brief Tipos inteiros, limites do kernel e acesso a registradores.
 * @author Érick Radmann
 */

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

typedef uint8_t  u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int8_t   s8;
typedef int16_t  s16;
typedef int32_t  s32;
typedef int64_t  s64;

#define ATTR_IRAM   __attribute__((section(".iram.text")))
#define ATTR_ALIGN(x) __attribute__((aligned(x)))
#define ATTR_PACKED __attribute__((packed))
#define ATTR_NORETURN __attribute__((noreturn))
#define ATTR_NAKED __attribute__((naked))
#define ATTR_USED __attribute__((used))
#define ATTR_WEAK __attribute__((weak))

#define NUM_CORES 2
#define CORE_PRO 0
#define CORE_APP 1

#define KERNEL_TICK_HZ 1000

#define MAX_THREADS 32
#define MAX_OPEN_FILES 32
#define MAX_PATH_LEN 256
#define MAX_FILENAME_LEN 64
#define MAX_DIR_ENTRIES 64
#define SHELL_LINE_MAX 256
#define SHELL_HISTORY_MAX 16

/**
 * @brief Escreve 32 bits em um registrador.
 * @param address endereco
 * @param value valor
 * @author Érick Radmann
 */
static inline void writeReg32(u32 address, u32 value) {
    *(volatile u32*)address = value;
}

/**
 * @brief Le 32 bits de um registrador.
 * @param address endereco
 * @return valor lido
 * @author Érick Radmann
 */
static inline u32 readReg32(u32 address) {
    return *(volatile u32*)address;
}

/**
 * @brief Liga bits de um registrador (leitura, OR e escrita; nao e atomico).
 * @param address endereco
 * @param mask bits afetados
 * @author Érick Radmann
 */
static inline void setRegBits(u32 address, u32 mask) {
    *(volatile u32*)address |= mask;
}

/**
 * @brief Desliga bits de um registrador (leitura, AND e escrita; nao e atomico).
 * @param address endereco
 * @param mask bits afetados
 * @author Érick Radmann
 */
static inline void clearRegBits(u32 address, u32 mask) {
    *(volatile u32*)address &= ~mask;
}
