/**
 * @file memFuncs.cpp
 * @brief Support functions required by GCC: memory and 64-bit integers.
 * @author Érick Radmann
 */

#include "kernelTypes.h"

/* GCC may generate calls to these functions even in freestanding mode.
 * The attribute stops it from replacing their own loops with calls to them. */
#define NO_LOOP_IDIOM __attribute__((optimize("no-tree-loop-distribute-patterns")))

/**
 * @brief Fills a memory region.
 * @param dst destination
 * @param value repeated byte
 * @param size size in bytes
 * @return dst
 * @author Érick Radmann
 */
extern "C" NO_LOOP_IDIOM void* memset(void* dst, int value, size_t size) {
    for (size_t i = 0; i < size; i++) ((u8*)dst)[i] = (u8)value;
    return dst;
}

/**
 * @brief Copies memory between regions that do not overlap.
 * @param dst destination
 * @param src source
 * @param size size in bytes
 * @return dst
 * @author Érick Radmann
 */
extern "C" NO_LOOP_IDIOM void* memcpy(void* dst, const void* src, size_t size) {
    for (size_t i = 0; i < size; i++) ((u8*)dst)[i] = ((const u8*)src)[i];
    return dst;
}

/* The toolchain's libgcc uses the "windowed" ABI and cannot be linked into this
 * kernel (CALL0), so the 64-bit functions we use live here. */

/**
 * @brief 64-bit left shift.
 * @param value value
 * @param shift bits, 0 to 63
 * @return result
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
 * @brief 64-bit unsigned right shift.
 * @param value value
 * @param shift bits, 0 to 63
 * @return result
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
 * @brief Reverses the byte order of a 32-bit value.
 * @param value value
 * @return reversed value
 * @author Érick Radmann
 */
extern "C" u32 __bswapsi2(u32 value) {
    /* in C, GCC recognises the pattern and turns it into a call to this same function */
    u32 t;
    __asm__("ssai 8; srli %0, %1, 16; src %0, %0, %1; src %0, %0, %0; src %0, %1, %0" : "=&r"(t) : "r"(value));
    return t;
}

/**
 * @brief Reverses the byte order of a 64-bit value.
 * @param value value
 * @return reversed value
 * @author Érick Radmann
 */
extern "C" u64 __bswapdi2(u64 value) {
    union { u64 word; u8 bytes[8]; } from = { value }, to;
    for (u32 i = 0; i < 8; i++) to.bytes[i] = from.bytes[7 - i];
    return to.word;
}

/**
 * @brief Remainder of 64-bit numbers, which Argon2 needs and the compiler takes from a library built for another ABI.
 * @param n dividend
 * @param d divisor, not zero and below 2^63
 * @return n % d
 * @author Érick Radmann
 */
extern "C" u64 __umoddi3(u64 n, u64 d) {
    u64 rest = 0;
    for (u32 bit = 64; bit > 0; bit--) {
        rest = rest << 1 | (n >> (bit - 1) & 1);
        if (rest >= d) rest -= d;
    }
    return rest;
}
