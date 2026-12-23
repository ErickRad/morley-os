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
 * Rules: only the shell thread may run or read what is in flash, because core 1 has no cache; and whatever
 * writes to the flash must be in RAM, because the flash answers nothing while it writes.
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
     * @brief Size of the programs.
     * @return bytes in flash
     * @author Érick Radmann
     */
    static u32 sizeBytes();
};
