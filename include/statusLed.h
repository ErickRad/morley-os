/**
 * @file statusLed.h
 * @brief State of the system shown by the board LED.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Drives the board LED (D2, GPIO 2) from the timer tick, so it works even when every thread is busy.
 *
 * The first use of the pin by anything else (gpio, blink, /dev/led) releases it until start is called again.
 * @author Érick Radmann
 */
class StatusLed {
public:
    static const u32 PIN = 2;

    /**
     * @brief Takes the LED, lit until the first tick.
     * @author Érick Radmann
     */
    static void start();
    /**
     * @brief Leaves the LED to whoever is using the pin.
     * @author Érick Radmann
     */
    static void release();
    /**
     * @brief Tells whether the LED is showing the state.
     * @return false after release
     * @author Érick Radmann
     */
    static bool isActive();
    /**
     * @brief Updates the LED; called by core 0 at each tick.
     * @param now current tick
     * @author Érick Radmann
     */
    static void tick(u32 now);
    /**
     * @brief Marks the start or the end of a command.
     * @param running true at the start
     * @author Érick Radmann
     */
    static void command(bool running);
    /**
     * @brief Marks the start or the end of an SSH session.
     * @param open true at the start
     * @author Érick Radmann
     */
    static void session(bool open);
    /**
     * @brief Flashes to report an error or a warning.
     * @author Érick Radmann
     */
    static void error();
    /**
     * @brief Flashes forever, without the tick; called when the kernel stops.
     * @author Érick Radmann
     */
    [[noreturn]] static void panic();
};
