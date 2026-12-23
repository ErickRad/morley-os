/**
 * @file kernelTypes.h
 * @brief Integer types, kernel limits and register access.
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

#define MORLEY_VERSION "0.4"
#define KERNEL_TICK_HZ 1000

#define MAX_THREADS 32
#define MAX_OPEN_FILES 32
#define MAX_PATH_LEN 256
#define MAX_FILENAME_LEN 64
#define MAX_DIR_ENTRIES 64
#define SHELL_LINE_MAX 256
#define SHELL_HISTORY_MAX 16

/**
 * @brief Writes 32 bits to a register.
 * @param address address
 * @param value value
 * @author Érick Radmann
 */
static inline void writeReg32(u32 address, u32 value) {
    *(volatile u32*)address = value;
}

/**
 * @brief Reads 32 bits from a register.
 * @param address address
 * @return value read
 * @author Érick Radmann
 */
static inline u32 readReg32(u32 address) {
    return *(volatile u32*)address;
}

/**
 * @brief Sets register bits (read, OR and write; not atomic).
 * @param address address
 * @param mask affected bits
 * @author Érick Radmann
 */
static inline void setRegBits(u32 address, u32 mask) {
    *(volatile u32*)address |= mask;
}

/**
 * @brief Clears register bits (read, AND and write; not atomic).
 * @param address address
 * @param mask affected bits
 * @author Érick Radmann
 */
static inline void clearRegBits(u32 address, u32 mask) {
    *(volatile u32*)address &= ~mask;
}
