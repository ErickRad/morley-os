/**
 * @file clockDriver.h
 * @brief CPU clock and time base.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief CPU clock setup and microsecond time base.
 * @author Érick Radmann
 */
class ClockDriver {
public:
    /**
     * @brief Starts the 480 MHz PLL and runs the CPU at 240 MHz (APB at 80 MHz).
     * | Call once on core 0, before any driver that depends on the APB clock and
     * after the ROM has finished printing.
     * @author Érick Radmann
     */
    static void init();

    /**
     * @brief Time since init().
     * @return microseconds; wraps after about 71 minutes
     * @author Érick Radmann
     */
    static u32 micros();

    /**
     * @brief Measures the CPU frequency against the APB timer.
     * @return frequency in kHz
     * @author Érick Radmann
     */
    static u32 measureCpuKhz();
};
