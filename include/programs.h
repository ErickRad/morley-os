/**
 * @file programs.h
 * @brief Programs that stay in flash: the shell, its commands and the SSH server.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Makes the programs in flash readable and executable as if they were memory.
 *
 * The flash cache of core 0 brings in only the 32-byte pieces in use, and drops them when it needs room.
 * Rules: only the shell thread and those created with usesFlash may run or read what is in flash, always on core 0,
 * because core 1 has no cache; and whatever writes to the flash must be in RAM, because the flash answers nothing
 * while it writes.
 * @author Érick Radmann
 */
class Programs {
public:
    static const u32 FLASH_ADDRESS = 0x40000; /* must match the Makefile and kernel.ld */

    /**
     * @brief Checks the programs and maps them.
     * @return false if the flash does not hold the programs built with this kernel
     * @author Érick Radmann
     */
    static bool map();
    /**
     * @brief Maps other pages of the flash, besides the programs.
     * @param address where the processor sees them, multiple of 64 KB; it decides whether they are code or constants
     * @param flashAddress where they are in the flash, multiple of 64 KB
     * @param pages number of 64 KB pages
     * @author Érick Radmann
     */
    static void mapPages(u32 address, u32 flashAddress, u32 pages);
    /**
     * @brief Size of the programs.
     * @return bytes in flash
     * @author Érick Radmann
     */
    static u32 sizeBytes();
};
