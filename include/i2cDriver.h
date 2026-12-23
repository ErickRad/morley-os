/**
 * @file i2cDriver.h
 * @brief I2C bus master.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief I2C at up to 100 kHz, made by software on the usual pins of the board.
 *
 * Uses the internal pull-up resistors, enough for short wires.
 * @author Érick Radmann
 */
class I2cDriver {
public:
    static const u32 SDA = 21, SCL = 22;

    /**
     * @brief Prepares the pins.
     * @return false if something holds a line low
     * @author Érick Radmann
     */
    static bool begin();

    /**
     * @brief Tells whether a device answers.
     * @param address device, 7 bits
     * @return true if it does
     * @author Érick Radmann
     */
    static bool probe(u32 address);

    /**
     * @brief Reads consecutive registers.
     * @param address device, 7 bits
     * @param reg first register
     * @param data receives the bytes
     * @param count number of bytes, at least 1
     * @return false if the device did not answer
     * @author Érick Radmann
     */
    static bool readRegisters(u32 address, u32 reg, u8* data, u32 count);

    /**
     * @brief Writes a register.
     * @param address device, 7 bits
     * @param reg register
     * @param value byte
     * @return false if the device did not answer
     * @author Érick Radmann
     */
    static bool writeRegister(u32 address, u32 reg, u8 value);
};
