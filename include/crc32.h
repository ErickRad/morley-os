/**
 * @file crc32.h
 * @brief CRC-32 checksum.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Updates a CRC-32 (the zlib polynomial).
 * @param crc previous value; start with 0
 * @param data bytes
 * @param length number of bytes
 * @return new value
 * @author Érick Radmann
 */
u32 crc32(u32 crc, const void* data, u32 length);
