/**
 * @file hardwareCommands.cpp
 * @brief Commands for the hardware: analog inputs, PWM, I2C, temperature and chip identification.
 * @author Érick Radmann
 */

#include "clockDriver.h"
#include "commands.h"
#include "flashDriver.h"
#include "gpioDriver.h"
#include "hardware.h"
#include "hwRegs.h"
#include "i2cDriver.h"
#include "mutex.h"
#include "shellCore.h"

/**
 * @brief Waits without giving up the processor.
 * @param us microseconds
 * @author Érick Radmann
 */
static void waitMicros(u32 us) {
    u32 start = ClockDriver::micros();
    while (ClockDriver::micros() - start < us) {
    }
}

static Mutex hardware; /* the web page and a command may measure at the same time */

/* --------------------------------------------------------- analog inputs */

/**
 * @brief Where the pad of an analog input is configured.
 * @author Érick Radmann
 */
struct AnalogPad {
    u8 pin;
    u8 offset;   /* register, from DR_REG_RTCIO_BASE */
    u8 mux;      /* bit that gives the pad to the analog side */
    u8 function; /* first of the two function bits */
    u8 input;    /* bit of the digital input */
};

/* in the order of the converter channels (rtc_io_reg.h from ESP-IDF); 37 and 38 are not on the board */
static const AnalogPad analogPads[8] = {
    { 36, 0x7C, 27, 22, 19 }, { 37, 0x7C, 26, 17, 14 }, { 38, 0x7C, 25, 12, 9 },  { 39, 0x7C, 24, 7, 4 },
    { 32, 0x8C, 17, 9, 5 },   { 33, 0x8C, 18, 15, 11 }, { 34, 0x80, 29, 26, 23 }, { 35, 0x80, 28, 21, 18 },
};

/**
 * @brief Measures an analog input, from 0 to about 3.1 V.
 *
 * Only converter 1 is used, because the radio needs the other one.
 * @param channel position in analogPads
 * @return average of 16 measurements, 0 to 4095
 * @author Érick Radmann
 */
static u32 readAnalog(u32 channel) {
    const AnalogPad& pad = analogPads[channel];
    u32 padReg = DR_REG_RTCIO_BASE + pad.offset, padBefore = readReg32(padReg);
    writeReg32(padReg, (padBefore & ~(3u << pad.function | 1u << pad.input)) | 1u << pad.mux);
    u32 powerBefore = readReg32(SENS_SAR_MEAS_WAIT2_REG);
    /* converter always powered, hall sensor amplifier off */
    writeReg32(SENS_SAR_MEAS_WAIT2_REG, (powerBefore & ~(0xFu << 16)) | SENS_FORCE_XPD_SAR_ON | SENS_FORCE_XPD_AMP_OFF);
    clearRegBits(SENS_SAR_MEAS_CTRL_REG, SENS_AMP_FSM_BITS);
    setRegBits(SENS_SAR_READ_CTRL_REG, SENS_SAR1_DATA_INV_BIT | SENS_SAR1_12_BITS);
    clearRegBits(SENS_SAR_READ_CTRL_REG, SENS_SAR1_DIG_FORCE_BIT);
    setRegBits(SENS_SAR_START_FORCE_REG, SENS_SAR1_WIDTH_12);
    setRegBits(SENS_SAR_ATTEN1_REG, 3u << (2 * channel)); /* widest range */
    waitMicros(20);

    u32 start = SENS_SAR1_EN_PAD_FORCE_BIT | 1u << (19 + channel) | SENS_MEAS1_START_FORCE_BIT;
    u32 sum = 0;
    for (u32 i = 0; i < 16; i++) {
        writeReg32(SENS_SAR_MEAS_START1_REG, start);
        writeReg32(SENS_SAR_MEAS_START1_REG, start | SENS_MEAS1_START_SAR_BIT);
        u32 began = ClockDriver::micros();
        while ((readReg32(SENS_SAR_MEAS_START1_REG) & SENS_MEAS1_DONE_SAR_BIT) == 0 && ClockDriver::micros() - began < 1000) {
        }
        sum += readReg32(SENS_SAR_MEAS_START1_REG) & 0xFFF;
    }
    writeReg32(SENS_SAR_MEAS_WAIT2_REG, powerBefore);
    writeReg32(padReg, padBefore);
    return sum / 16;
}

/**
 * @brief Turns a measurement into a voltage, with the reference measured at the factory.
 *
 * shortcut: a straight line, about 5% off above 2.6 V where the converter bends; use Espressif's table if that matters
 * @param raw measurement
 * @return millivolts
 * @author Érick Radmann
 */
static u32 toMillivolts(u32 raw) {
    u32 code = readReg32(EFUSE_BLK0_RDATA4_REG) >> 8 & 0x1F; /* steps of 7 mV around 1.1 V, sign in the upper bit */
    u32 reference = (code & 0x10) != 0 ? 1100 - 7 * (code & 0xF) : 1100 + 7 * code;
    return (reference * 196602u / 4096 * raw >> 16) + 142;
}

bool readAnalogPin(u32 pin, u32* raw, u32* millivolts) {
    for (u32 channel = 0; channel < 8; channel++) {
        if (analogPads[channel].pin != pin || pin == 37 || pin == 38) continue;
        MutexGuard guard(hardware);
        *raw = readAnalog(channel);
        *millivolts = *raw == 0 ? 0 : toMillivolts(*raw);
        return true;
    }
    return false;
}

/**
 * @brief adc command: voltage of one analog pin, or of all of them.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdAdc(u32 argc, char* argv[]) {
    u32 wanted = 0;
    if (argc > 1 && !parseU32(argv[1], &wanted)) return fail("adc", "analog pins: 32 to 36 and 39");
    bool found = false;
    for (const AnalogPad& pad : analogPads) {
        u32 raw, millivolts;
        if ((argc > 1 && pad.pin != wanted) || !readAnalogPin(pad.pin, &raw, &millivolts)) continue;
        found = true;
        out("GPIO");
        outU32(pad.pin);
        outAligned(raw, 7);
        outAligned(millivolts, 7);
        outLine(raw == 4095 ? " mV or more" : " mV");
    }
    if (!found) fail("adc", "analog pins: 32 to 36 and 39");
}

/* ------------------------------------------------------------------- PWM */

#define PWM_CHANNELS 4u /* one timer each, so every pin has its own frequency */
#define PWM_CONF0_REG(channel)  (DR_REG_LEDC_BASE + 0x14 * (channel))
#define PWM_HPOINT_REG(channel) (PWM_CONF0_REG(channel) + 0x04)
#define PWM_DUTY_REG(channel)   (PWM_CONF0_REG(channel) + 0x08)
#define PWM_CONF1_REG(channel)  (PWM_CONF0_REG(channel) + 0x0C)
#define PWM_TIMER_REG(channel)  (DR_REG_LEDC_BASE + 0x140 + 8 * (channel))
#define PWM_OUTPUT_ON_BIT    (1u << 2)
#define PWM_DUTY_START_BIT   (1u << 31)
#define PWM_DUTY_INCREASE_BIT (1u << 30)
#define PWM_TIMER_APB_BIT    (1u << 25)
#define PWM_TIMER_RESET_BIT  (1u << 24)
#define PWM_SIGNAL           71u
#define PWM_ENABLE_FROM_GPIO (1u << 10)
#define PWM_MAX_HZ           312500u

/**
 * @brief PWM channel connected to a pin.
 * @param pin GPIO number
 * @return channel, or PWM_CHANNELS if it has none
 * @author Érick Radmann
 */
static u32 pwmChannel(u32 pin) {
    u32 signal = (readReg32(GPIO_FUNC_OUT_SEL_CFG_REG(pin)) & 0x1FF) - PWM_SIGNAL;
    return signal < PWM_CHANNELS ? signal : PWM_CHANNELS;
}

const char* setPwm(u32 pin, u32 hertz, u32 permille) {
    MutexGuard guard(hardware);
    u32 channel = pwmChannel(pin);
    if (channel == PWM_CHANNELS) {
        bool busy[PWM_CHANNELS + 1] = {};
        for (u32 other = 0; other < 34; other++) {
            if (GpioDriver::isOutputCapable(other)) busy[pwmChannel(other)] = true;
        }
        for (channel = 0; channel < PWM_CHANNELS && busy[channel]; channel++) {
        }
        if (channel == PWM_CHANNELS) return "4 pins at most; turn one off first";
    }
    if ((readReg32(DPORT_PERIP_CLK_EN_REG) & DPORT_LEDC_BIT) == 0) {
        setRegBits(DPORT_PERIP_CLK_EN_REG, DPORT_LEDC_BIT);
        clearRegBits(DPORT_PERIP_RST_EN_REG, DPORT_LEDC_BIT);
    }
    /* the finest resolution whose divider (with 8 fraction bits) still fits */
    u32 bits = 20;
    while ((APB_CLK_FREQ_HZ >> (bits - 8)) / hertz < 256) bits--;
    u32 timer = (APB_CLK_FREQ_HZ >> (bits - 8)) / hertz << 5 | bits | PWM_TIMER_APB_BIT;
    writeReg32(PWM_TIMER_REG(channel), timer | PWM_TIMER_RESET_BIT);
    writeReg32(PWM_TIMER_REG(channel), timer);
    writeReg32(PWM_HPOINT_REG(channel), 0);
    writeReg32(PWM_DUTY_REG(channel), ((1u << bits) * permille / 1000) << 4);
    writeReg32(PWM_CONF0_REG(channel), channel | PWM_OUTPUT_ON_BIT);
    writeReg32(PWM_CONF1_REG(channel), PWM_DUTY_START_BIT | PWM_DUTY_INCREASE_BIT | 1u << 20 | 1u << 10);
    if (pwmChannel(pin) != channel) GpioDriver::write(pin, false); /* makes it an output */
    writeReg32(GPIO_FUNC_OUT_SEL_CFG_REG(pin), (PWM_SIGNAL + channel) | PWM_ENABLE_FROM_GPIO);
    return nullptr;
}

/**
 * @brief pwm command: square wave on a pin, for LED brightness, buzzers and servos.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdPwm(u32 argc, char* argv[]) {
    if (argc == 1) {
        for (u32 pin = 0; pin < 34; pin++) {
            if (!GpioDriver::isOutputCapable(pin) || pwmChannel(pin) == PWM_CHANNELS) continue;
            outField("GPIO", pin, "");
        }
        return;
    }
    u32 pin, hertz, permille = 0;
    if (!parsePin("pwm", argv[1], true, &pin)) return;
    if (argc == 3 && strEqual(argv[2], "off")) return GpioDriver::write(pin, false);
    /* percentage with up to one decimal, such as 7.5 for a servo */
    char number[8] = {};
    u32 digits = 0;
    bool valid = argc == 4 && parseU32(argv[2], &hertz) && hertz > 0 && hertz <= PWM_MAX_HZ && strLength(argv[3]) < 6;
    if (valid) {
        const char* p = argv[3];
        while (*p != '\0' && *p != '.') number[digits++] = *p++;
        number[digits++] = *p == '.' ? p[1] : '0';
        valid = parseU32(number, &permille) && permille <= 1000 && (*p == '\0' || p[2] == '\0');
    }
    if (!valid) return fail("usage", "pwm <pin> <1-312500 Hz> <0-100 %>, or pwm <pin> off");

    const char* problem = setPwm(pin, hertz, permille);
    if (problem != nullptr) fail("pwm", problem);
}

/* ------------------------------------------------------------------- I2C */

/**
 * @brief Prepares the bus.
 * @param cmd command name, used in the error message
 * @return false if it is stuck (the error was already shown)
 * @author Érick Radmann
 */
static bool beginI2c(const char* cmd) {
    if (I2cDriver::begin()) return true;
    fail(cmd, "the bus is stuck: check SDA (GPIO 21) and SCL (GPIO 22)");
    return false;
}

/**
 * @brief Parses a device address and a register.
 * @param cmd command name, used in the error message
 * @param argv command arguments
 * @param address receives the device
 * @param reg receives the register
 * @return false if invalid (the error was already shown)
 * @author Érick Radmann
 */
static bool parseDevice(const char* cmd, char* argv[], u32* address, u32* reg) {
    if (parseU32(argv[1], address) && *address >= 0x03 && *address <= 0x77 && parseU32(argv[2], reg) && *reg <= 0xFF) return true;
    fail(cmd, "device from 0x03 to 0x77, register from 0 to 0xff");
    return false;
}

/**
 * @brief i2cdetect command: devices on the bus.
 * @author Érick Radmann
 */
void cmdI2cDetect(u32, char*[]) {
    if (!beginI2c("i2cdetect")) return;
    outLine("     0  1  2  3  4  5  6  7  8  9  a  b  c  d  e  f");
    for (u32 row = 0; row < 0x80; row += 16) {
        outHex(row, 2);
        outChar(':');
        for (u32 address = row; address < row + 16; address++) {
            outChar(' ');
            if (address < 0x03 || address > 0x77) out("  ");
            else if (I2cDriver::probe(address)) outHex(address, 2);
            else out("--");
        }
        outChar('\n');
    }
}

/**
 * @brief i2cget command: reads registers of a device.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdI2cGet(u32 argc, char* argv[]) {
    u32 address, reg, count = 1;
    if (!parseDevice("i2cget", argv, &address, &reg)) return;
    if (argc > 3 && (!parseU32(argv[3], &count) || count == 0 || count > 32)) return fail("i2cget", "invalid count (1-32)");
    u8 data[32];
    if (!beginI2c("i2cget")) return;
    if (!I2cDriver::readRegisters(address, reg, data, count)) return fail("i2cget", "the device did not answer");
    for (u32 i = 0; i < count; i++) {
        out(i == 0 ? "0x" : " 0x");
        outHex(data[i], 2);
    }
    outChar('\n');
}

/**
 * @brief i2cset command: writes a register of a device.
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdI2cSet(u32, char* argv[]) {
    u32 address, reg, value;
    if (!parseDevice("i2cset", argv, &address, &reg)) return;
    if (!parseU32(argv[3], &value) || value > 0xFF) return fail("i2cset", "invalid value (0-0xff)");
    if (!beginI2c("i2cset")) return;
    if (!I2cDriver::writeRegister(address, reg, (u8)value)) fail("i2cset", "the device did not answer");
}

/* ------------------------------------------------------------------ chip */

s32 chipTemperature() {
    MutexGuard guard(hardware);
    u32 powerBefore = readReg32(SENS_SAR_MEAS_WAIT2_REG);
    setRegBits(SENS_SAR_MEAS_WAIT2_REG, SENS_FORCE_XPD_SAR_ON);
    u32 control = readReg32(SENS_SAR_TSENS_CTRL_REG) & ~(0xFFu << 16 | SENS_TSENS_POWER_UP_BIT | SENS_TSENS_DUMP_OUT_BIT);
    control |= 10u << 16 | SENS_TSENS_POWER_UP_FORCE_BIT; /* clock divider */
    writeReg32(SENS_SAR_TSENS_CTRL_REG, control);
    writeReg32(SENS_SAR_TSENS_CTRL_REG, control | SENS_TSENS_POWER_UP_BIT);
    waitMicros(100);
    writeReg32(SENS_SAR_TSENS_CTRL_REG, control | SENS_TSENS_POWER_UP_BIT | SENS_TSENS_DUMP_OUT_BIT);
    waitMicros(5);
    u32 fahrenheit = readReg32(SENS_SAR_SLAVE_ADDR3_REG) >> 22 & 0xFF;
    writeReg32(SENS_SAR_TSENS_CTRL_REG, control);
    writeReg32(SENS_SAR_MEAS_WAIT2_REG, powerBefore);
    /* chips without the sensor always answer 128 */
    return fahrenheit == 128 || fahrenheit < 32 ? -1 : (s32)(fahrenheit - 32) * 5 / 9;
}

/**
 * @brief sensors command: temperature inside the chip.
 * @author Érick Radmann
 */
void cmdSensors(u32, char*[]) {
    s32 celsius = chipTemperature();
    if (celsius < 0) return fail("sensors", "this chip has no working temperature sensor");
    outField("Chip temperature: ", (u32)celsius, " C (not calibrated, can be 10 C off)");
}

/**
 * @brief Why the board started.
 * @return text
 * @author Érick Radmann
 */
static const char* resetCause() {
    switch (readReg32(RTC_CNTL_RESET_STATE_REG) & 0x3F) {
        case 0x01: return "power on or EN button";
        case 0x03: case 0x0C: return "software (reboot)";
        case 0x05: return "woke up from sleep";
        case 0x07: case 0x08: case 0x09: case 0x0B: case 0x0D: case 0x10: return "watchdog";
        case 0x0F: return "low supply voltage";
        default: return "unknown";
    }
}

/**
 * @brief lshw command: identifies the hardware.
 * @author Érick Radmann
 */
void cmdLshw(u32, char*[]) {
    bool rev1 = (readReg32(EFUSE_BLK0_RDATA3_REG) >> 15 & 1) != 0;
    bool rev2 = (readReg32(EFUSE_BLK0_RDATA5_REG) >> 20 & 1) != 0;
    bool rev3 = readReg32(APB_CTRL_DATE_REG) >> 31 != 0;
    outField("Chip:       ESP32, revision ", !rev1 ? 0 : !rev2 ? 1 : !rev3 ? 2 : 3, "");
    outField("Cores:      ", NUM_CORES, "");
    outField("Clock:      ", CPU_FREQ_HZ / 1000000u, " MHz");
    outLine("RAM:        520 KB");
    outField("Flash:      ", FlashDriver::sizeBytes() / 1048576u, " MB");
    out("Address:    "); /* stored from the last byte to the first */
    u32 low = readReg32(EFUSE_BLK0_RDATA1_REG), high = readReg32(EFUSE_BLK0_RDATA2_REG);
    for (u32 i = 6; i > 0; i--) {
        outHex((i > 4 ? high >> 8 * (i - 5) : low >> 8 * (i - 1)) & 0xFF, 2);
        if (i > 1) outChar(':');
    }
    out("\nRadio:      Wi-Fi 2.4 GHz\nLast start: ");
    outLine(resetCause());
    outLine("Pins:       analog 32-36 and 39 (adc), I2C 21 and 22 (i2cdetect), LED 2 (led)");
}
