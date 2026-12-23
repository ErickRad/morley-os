/**
 * @file i2cDriver.cpp
 * @brief I2C driver implementation (API documented in i2cDriver.h).
 * @author Érick Radmann
 */

#include "i2cDriver.h"
#include "clockDriver.h"
#include "gpioDriver.h"

#define HALF_BIT_US 5u
#define STRETCH_US  1000u /* how long a device may hold the clock */

/**
 * @brief Waits half a bit.
 * @author Érick Radmann
 */
static void halfBit() {
    u32 start = ClockDriver::micros();
    while (ClockDriver::micros() - start < HALF_BIT_US) {
    }
}

/**
 * @brief Sets a line: low is driven, high is left to the pull-up resistor.
 * @param pin SDA or SCL
 * @param high level
 * @author Érick Radmann
 */
static void setLine(u32 pin, bool high) {
    if (high) GpioDriver::setInput(pin, GpioDriver::Pull::Up);
    else GpioDriver::write(pin, false);
}

/**
 * @brief Releases the clock and waits for the device to do the same.
 * @author Érick Radmann
 */
static void clockHigh() {
    setLine(I2cDriver::SCL, true);
    u32 start = ClockDriver::micros();
    while (!GpioDriver::read(I2cDriver::SCL) && ClockDriver::micros() - start < STRETCH_US) {
    }
    halfBit();
}

/**
 * @brief Marks the start of a message; also works in the middle of one.
 * @author Érick Radmann
 */
static void sendStart() {
    setLine(I2cDriver::SDA, true);
    halfBit();
    clockHigh();
    setLine(I2cDriver::SDA, false);
    halfBit();
    setLine(I2cDriver::SCL, false);
}

/**
 * @brief Marks the end of a message.
 * @author Érick Radmann
 */
static void sendStop() {
    setLine(I2cDriver::SDA, false);
    halfBit();
    clockHigh();
    setLine(I2cDriver::SDA, true);
    halfBit();
}

/**
 * @brief Transfers one bit.
 * @param bit level sent; true to receive
 * @return level of the line
 * @author Érick Radmann
 */
static bool transferBit(bool bit) {
    setLine(I2cDriver::SDA, bit);
    halfBit();
    clockHigh();
    bool level = GpioDriver::read(I2cDriver::SDA);
    setLine(I2cDriver::SCL, false);
    return level;
}

/**
 * @brief Sends a byte.
 * @param value byte
 * @return true if the device confirmed it
 * @author Érick Radmann
 */
static bool sendByte(u32 value) {
    for (u32 bit = 8; bit > 0; bit--) transferBit((value >> (bit - 1) & 1) != 0);
    return !transferBit(true);
}

bool I2cDriver::begin() {
    setLine(SDA, true);
    setLine(SCL, true);
    halfBit();
    /* a device interrupted in the middle of a byte lets go after some clocks */
    for (u32 i = 0; i < 9 && !GpioDriver::read(SDA); i++) transferBit(true);
    sendStop();
    return GpioDriver::read(SDA) && GpioDriver::read(SCL);
}

bool I2cDriver::probe(u32 address) {
    sendStart();
    bool found = sendByte(address << 1);
    sendStop();
    return found;
}

bool I2cDriver::readRegisters(u32 address, u32 reg, u8* data, u32 count) {
    sendStart();
    bool ok = sendByte(address << 1) && sendByte(reg);
    if (ok) {
        sendStart();
        ok = sendByte(address << 1 | 1);
    }
    for (u32 i = 0; ok && i < count; i++) {
        u32 value = 0;
        for (u32 bit = 0; bit < 8; bit++) value = value << 1 | transferBit(true);
        data[i] = (u8)value;
        transferBit(i + 1 == count); /* low asks for one more */
    }
    sendStop();
    return ok;
}

bool I2cDriver::writeRegister(u32 address, u32 reg, u8 value) {
    sendStart();
    bool ok = sendByte(address << 1) && sendByte(reg) && sendByte(value);
    sendStop();
    return ok;
}
