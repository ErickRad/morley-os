/**
 * @file i2cTest.cpp
 * @brief Checks the I2C driver on the PC against a simulated device with 256 registers.
 * @author Érick Radmann
 */

#include <cassert>
#include <cstdio>
#include "clockDriver.h"
#include "gpioDriver.h"
#include "i2cDriver.h"

static const u32 DEVICE = 0x3C;
static u32 now;
static bool masterSda = true, masterScl = true, deviceSda = true; /* false = pulls the line low */
static bool stuck;                                               /* something holds SDA low */
static u8 registers[256];

/**
 * @brief Level of the data line: low if anybody pulls it.
 * @return true when high
 * @author Érick Radmann
 */
static bool sda() { return masterSda && deviceSda && !stuck; }

/**
 * @brief Device: follows the lines as the I2C specification says.
 * @author Érick Radmann
 */
struct Device {
    enum { Idle, Address, Register, Data, Send } state = Idle;
    u32 bits = 0, value = 0, reg = 0;
    bool acknowledging = false, masterWantsMore = true;

    /**
     * @brief A message starts: the address comes next.
     * @author Érick Radmann
     */
    void start() { state = Address; bits = value = 0; acknowledging = false; deviceSda = true; }
    /**
     * @brief The message ended.
     * @author Érick Radmann
     */
    void stop() { state = Idle; deviceSda = true; }
    /**
     * @brief The clock went up: takes a bit from the master, or its confirmation.
     * @author Érick Radmann
     */
    void rise() {
        if (state == Idle) return;
        if (acknowledging) {
            if (state == Send) masterWantsMore = !sda();
            return;
        }
        if (state != Send) value = value << 1 | sda();
        bits++;
    }
    /**
     * @brief The clock went down: prepares the next bit, or confirms a byte.
     * @author Érick Radmann
     */
    void fall() {
        if (state == Idle) return;
        if (acknowledging) { /* the confirmation bit has ended */
            acknowledging = false;
            bits = value = 0;
            deviceSda = true;
            if (state == Send && !masterWantsMore) state = Idle;
            if (state == Send) deviceSda = (registers[reg & 255] >> 7 & 1) != 0;
            return;
        }
        if (bits < 8) {
            if (state == Send) deviceSda = (registers[reg & 255] >> (7 - bits) & 1) != 0;
            return;
        }
        acknowledging = true;
        deviceSda = true;
        if (state == Address) {
            if (value >> 1 != DEVICE) { state = Idle; return; }
            state = (value & 1) != 0 ? Send : Register;
            masterWantsMore = true;
            deviceSda = false;
        } else if (state == Register) {
            reg = value;
            state = Data;
            deviceSda = false;
        } else if (state == Data) {
            registers[reg++ & 255] = (u8)value;
            deviceSda = false;
        } else {
            reg++;
        }
    }
} device;

/**
 * @brief Changes a line and tells the device.
 * @param pin SDA or SCL
 * @param high level wanted by the master
 * @author Érick Radmann
 */
static void drive(u32 pin, bool high) {
    if (pin == I2cDriver::SDA) {
        bool before = sda();
        masterSda = high;
        if (masterScl && before && !sda()) device.start();
        if (masterScl && !before && sda()) device.stop();
    } else if (high != masterScl) {
        masterScl = high;
        if (high) device.rise();
        else device.fall();
    }
}
void GpioDriver::write(u32 pin, bool high) { drive(pin, high); }
void GpioDriver::setInput(u32 pin, Pull) { drive(pin, true); }
bool GpioDriver::read(u32 pin) { return pin == I2cDriver::SDA ? sda() : masterScl; }
u32 ClockDriver::micros() { return now++; }
#include "../drivers/i2cDriver.cpp"

/**
 * @brief Runs every check.
 * @return 0; a failed check aborts
 * @author Érick Radmann
 */
int main() {
    for (u32 i = 0; i < 256; i++) registers[i] = (u8)(i * 37 + 11);
    assert(I2cDriver::begin());
    for (u32 address = 3; address < 0x78; address++) assert(I2cDriver::probe(address) == (address == DEVICE));
    u8 data[32];
    for (u32 reg = 0; reg < 256; reg += 7) {
        assert(I2cDriver::readRegisters(DEVICE, reg, data, 32));
        for (u32 i = 0; i < 32; i++) assert(data[i] == registers[(reg + i) & 255]);
        assert(I2cDriver::writeRegister(DEVICE, reg, (u8)~reg) && registers[reg] == (u8)~reg);
        assert(I2cDriver::readRegisters(DEVICE, reg, data, 1) && data[0] == (u8)~reg);
    }
    assert(!I2cDriver::readRegisters(DEVICE + 1, 0, data, 1) && !I2cDriver::writeRegister(DEVICE + 1, 0, 0));
    stuck = true;
    assert(!I2cDriver::begin());
    stuck = false;
    assert(I2cDriver::begin() && I2cDriver::probe(DEVICE));
    puts("i2c: ok");
}
