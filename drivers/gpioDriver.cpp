/**
 * @file gpioDriver.cpp
 * @brief GPIO driver implementation (API documented in gpioDriver.h).
 * @author Érick Radmann
 */

#include "gpioDriver.h"
#include "hwRegs.h"
#include "statusLed.h"

/* IO_MUX register offset of each GPIO (io_mux_reg.h from ESP-IDF); 0 = do not use */
static const u8 ioMuxOffset[40] = {
    0x44, 0,    0x40, 0,    0x48, 0x6C, 0,    0,    0,    0,
    0,    0,    0x34, 0x38, 0x30, 0x3C, 0x4C, 0x50, 0x70, 0x74,
    0,    0x7C, 0x80, 0x8C, 0,    0x24, 0x28, 0x2C, 0,    0,
    0,    0,    0x1C, 0x20, 0x14, 0x18, 0x04, 0x08, 0x0C, 0x10,
};

#define IO_MUX_PULL_DOWN   (1u << 7)
#define IO_MUX_PULL_UP     (1u << 8)
#define IO_MUX_INPUT_EN    (1u << 9)
#define IO_MUX_DRIVE_20MA  (2u << 10)
#define IO_MUX_FUNC_GPIO   (2u << 12)
#define OUT_SEL_GPIO       (256u | (1u << 10)) /* output and enable come from the GPIO registers */

bool GpioDriver::isUsable(u32 pin) {
    return pin < 40 && ioMuxOffset[pin] != 0;
}

bool GpioDriver::isOutputCapable(u32 pin) {
    return isUsable(pin) && pin < 34;
}

/* shortcut: the other pins use the RTC_IO block pulls, add when needed */
bool GpioDriver::isPullCapable(u32 pin) {
    return pin == 5 || (pin >= 16 && pin <= 23 && isUsable(pin));
}

void GpioDriver::setInput(u32 pin, Pull pull) {
    if (pin == StatusLed::PIN) StatusLed::release();
    writeReg32(pin < 32 ? GPIO_ENABLE_W1TC_REG : GPIO_ENABLE1_W1TC_REG, 1u << (pin & 31));
    u32 mux = IO_MUX_FUNC_GPIO | IO_MUX_DRIVE_20MA | IO_MUX_INPUT_EN;
    if (pull == Pull::Up) mux |= IO_MUX_PULL_UP;
    if (pull == Pull::Down) mux |= IO_MUX_PULL_DOWN;
    writeReg32(DR_REG_IO_MUX_BASE + ioMuxOffset[pin], mux);
}

void GpioDriver::write(u32 pin, bool high) {
    if (pin == StatusLed::PIN) StatusLed::release();
    u32 bit = 1u << (pin & 31);
    /* level before enable, so switching to output makes no pulse */
    if (pin < 32) {
        writeReg32(high ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, bit);
    } else {
        writeReg32(high ? GPIO_OUT1_W1TS_REG : GPIO_OUT1_W1TC_REG, bit);
    }
    writeReg32(GPIO_FUNC_OUT_SEL_CFG_REG(pin), OUT_SEL_GPIO);
    /* INPUT_EN allows reading back the real pin level */
    writeReg32(DR_REG_IO_MUX_BASE + ioMuxOffset[pin],
               IO_MUX_FUNC_GPIO | IO_MUX_DRIVE_20MA | IO_MUX_INPUT_EN);
    writeReg32(pin < 32 ? GPIO_ENABLE_W1TS_REG : GPIO_ENABLE1_W1TS_REG, bit);
}

bool GpioDriver::read(u32 pin) {
    return (readReg32(pin < 32 ? GPIO_IN_REG : GPIO_IN1_REG) >> (pin & 31)) & 1u;
}
