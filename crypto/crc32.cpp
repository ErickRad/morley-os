/**
 * @file crc32.cpp
 * @brief CRC-32 implementation (API documented in crc32.h).
 * @author Érick Radmann
 */

#include "crc32.h"

u32 crc32(u32 crc, const void* data, u32 length) {
    crc = ~crc;
    for (u32 i = 0; i < length; i++) {
        crc ^= ((const u8*)data)[i];
        for (u32 bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
    }
    return ~crc;
}
