/**
 * @file gpioDriver.h
 * @brief GPIO driver.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Digital reads and writes of the pins.
 * @author Érick Radmann
 */
class GpioDriver {
public:
    /**
     * @brief Internal input resistor.
     * @author Érick Radmann
     */
    enum class Pull { None, Up, Down };

    /**
     * @brief Tells whether the pin can be used.
     *
     * false for pins that do not exist, flash pins (6-11) and UART0 pins (1 and 3)
     * @param pin GPIO number
     * @return true if it can
     * @author Érick Radmann
     */
    static bool isUsable(u32 pin);
    /**
     * @brief Tells whether the pin can be an output.
     * @param pin GPIO number
     * @return true if it can
     * @author Érick Radmann
     */
    static bool isOutputCapable(u32 pin); /* 34-39 are input only */
    /**
     * @brief Tells whether this driver controls the pin's pull resistor.
     * @param pin GPIO number
     * @return true if it does
     * @author Érick Radmann
     */
    static bool isPullCapable(u32 pin);

    /**
     * @brief Configures the pin as an input.
     * @param pin GPIO number
     * @param pull internal resistor
     * @author Érick Radmann
     */
    static void setInput(u32 pin, Pull pull);
    /**
     * @brief Sets the pin level.
     * @param pin GPIO number
     * @param high true for high level
     * @author Érick Radmann
     */
    static void write(u32 pin, bool high); /* configures the pin as an output */
    /**
     * @brief Reads the pin level.
     * @param pin GPIO number
     * @return true when high
     * @author Érick Radmann
     */
    static bool read(u32 pin);
};
