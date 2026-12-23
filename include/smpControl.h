/**
 * @file smpControl.h
 * @brief Control of the second core.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Turns on the APP_CPU.
 * @author Érick Radmann
 */
class SmpControl {
public:
    /**
     * @brief Wakes up core 1.
     *
     * releases the APP_CPU (core 1) to start running from
     * _resetVector, just as the ROM bootloader did with the
     * PRO_CPU. Must be called only by core 0, and only once.
     * @author Érick Radmann
     */
    static void wakeAppCpu();
};
