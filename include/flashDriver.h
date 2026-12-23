/**
 * @file flashDriver.h
 * @brief Direct access to the SPI flash.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Reads, writes and erases the flash through the SPI1 controller.
 * 
 * Safe because the whole kernel runs from RAM: nothing reads the flash through the cache.
 * Use from a single thread.
 * @author Érick Radmann
 */
class FlashDriver {
public:
    static constexpr u32 SECTOR_SIZE = 4096;

    /**
     * @brief Configures SPI1 and identifies the chip.
     * @return false if the flash does not answer
     * @author Érick Radmann
     */
    static bool init();

    /**
     * @brief Chip capacity.
     * @return size in bytes, 0 before a successful init()
     * @author Érick Radmann
     */
    static u32 sizeBytes();

    /**
     * @brief Reads bytes.
     * @param address flash address
     * @param out destination
     * @param length number of bytes
     * @author Érick Radmann
     */
    static void read(u32 address, u8* out, u32 length);

    /**
     * @brief Erases one sector (every byte becomes 0xFF).
     * @param address address inside the sector
     * @return false on timeout
     * @author Érick Radmann
     */
    static bool eraseSector(u32 address);

    /**
     * @brief Writes to an area that is already erased.
     * @param address flash address
     * @param data source bytes
     * @param length number of bytes
     * @return false on timeout
     * @author Érick Radmann
     */
    static bool write(u32 address, const u8* data, u32 length);
};
