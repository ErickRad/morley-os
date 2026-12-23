/**
 * @file timerDriver.h
 * @brief Periodic tick of both cores.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Driver for Timer Groups 0 and 1.
 * @author Érick Radmann
 */
class TimerDriver {
public:
    /**
     * @brief Starts the core 0 tick.
     *
     * Configures Timer Group 0, Timer 0 to raise a periodic level 1
     * interrupt every 'periodMicroseconds' microseconds
     * @param periodMicroseconds interval between ticks, in microseconds
     * @author Érick Radmann
     */
    static void initPeriodicTick(u32 periodMicroseconds);

    /**
     * @brief Starts the core 1 tick.
     *
     * Configures Timer Group 1, Timer 0 for the APP_CPU (core 1).
     * Must be called on core 1 itself
     * @param periodMicroseconds interval between ticks, in microseconds
     * @author Érick Radmann
     */
    static void initPeriodicTickAppCpu(u32 periodMicroseconds);

    /**
     * @brief Acknowledges the interrupt and rearms the alarm.
     *
     * Must be called inside the interrupt handler to clear the
     * flag and rearm the alarm. Also feeds the WDT periodically
     * @param coreId core: CORE_PRO (0) or CORE_APP (1)
     * @author Érick Radmann
     */
    static void acknowledgeAndRearm(u32 coreId);

    /**
     * @brief Feeds the watchdogs.
     *
     * Feeds the WDTs (RTC and TIMG) - avoids a timeout reset
     * @author Érick Radmann
     */
    static void feedWatchdog();
};
