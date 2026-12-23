/**
 * @file clockDriver.cpp
 * @brief Clock driver implementation (API documented in clockDriver.h).
 * @author Érick Radmann
 */

#include "clockDriver.h"
#include "hwRegs.h"

/* Sequence and values from ESP-IDF v5.1 (rtc_clk.c and clk_tree_ll.h). */
#define DPORT_CPU_PER_CONF_REG   (DR_REG_DPORT_BASE + 0x03C)
#define CPU_PERIOD_240MHZ        2u
#define SYSCON_SYSCLK_CONF_REG   0x3FF66000
#define SYSCON_PLL_TICK_CONF_REG 0x3FF66008
#define EFUSE_BLK0_RDATA5_REG    0x3FF5A014
#define RTC_CNTL_CLK_CONF_REG    (DR_REG_RTCCNTL_BASE + 0x70)
#define RTC_CNTL_VOLTAGE_REG     (DR_REG_RTCCNTL_BASE + 0x7C)
#define SOC_CLK_SEL_MASK         (3u << 27)
#define SOC_CLK_SEL_PLL          (1u << 27)
#define DIG_DBIAS_WAK_SHIFT      11
#define PLL_POWER_DOWN_BITS      ((1u << 6) | (1u << 8) | (1u << 10) | (1u << 18))

/* Internal bus of the analog blocks. The ROM routine that drives it uses the
 * windowed ABI, so it is reproduced here (rom_chip_i2c_writeReg). */
#define ANALOG_BUS_PLL_HOST_REG  0x6000E010
#define ANALOG_BUS_WRITE         (1u << 24)
#define ANALOG_BUS_BUSY          (1u << 25)
#define ANALOG_BLOCK_PLL         0x66u

/**
 * @brief Reads the CPU cycle counter.
 * @return cycles; wraps
 * @author Érick Radmann
 */
static inline u32 cycles() {
    u32 count;
    __asm__ volatile("rsr.ccount %0" : "=r"(count));
    return count;
}

/**
 * @brief Busy-waits.
 * @param count CPU cycles to wait
 * @author Érick Radmann
 */
static void waitCycles(u32 count) {
    u32 start = cycles();
    while (cycles() - start < count) {
    }
}

/**
 * @brief Writes a PLL register through the analog bus.
 * @param reg register number
 * @param value byte to write
 * @author Érick Radmann
 */
static void writePll(u32 reg, u32 value) {
    writeReg32(ANALOG_BUS_PLL_HOST_REG, ANALOG_BLOCK_PLL | reg << 8 | value << 16 | ANALOG_BUS_WRITE);
    while (readReg32(ANALOG_BUS_PLL_HOST_REG) & ANALOG_BUS_BUSY) {
    }
}

void ClockDriver::init() {
    /* run from the crystal while the PLL changes */
    clearRegBits(RTC_CNTL_CLK_CONF_REG, SOC_CLK_SEL_MASK);
    waitCycles(400);

    clearRegBits(RTC_CNTL_OPTIONS0_REG, PLL_POWER_DOWN_BITS);
    writePll(0, 0x18);
    writePll(1, 0x20);
    writePll(4, 0x9a);
    writePll(10, 0x00);
    writePll(12, 0x00);

    /* 240 MHz needs a higher core voltage; the exact level is calibrated per chip in eFuse */
    u32 level = 7 - ((readReg32(EFUSE_BLK0_RDATA5_REG) >> 22) & 3);
    u32 voltage = readReg32(RTC_CNTL_VOLTAGE_REG) & ~(7u << DIG_DBIAS_WAK_SHIFT);
    writeReg32(RTC_CNTL_VOLTAGE_REG, voltage | level << DIG_DBIAS_WAK_SHIFT);
    waitCycles(40 * 10);

    /* 480 MHz from a 40 MHz crystal */
    writePll(11, 0xc3);
    writePll(9, 0x74);
    writePll(2, 0);
    writePll(3, 28);
    writePll(5, (3u << 6) | 6u);
    waitCycles(40 * 100); /* PLL lock time */

    writeReg32(DPORT_CPU_PER_CONF_REG, CPU_PERIOD_240MHZ);
    clearRegBits(SYSCON_SYSCLK_CONF_REG, 0x3FF);
    writeReg32(SYSCON_PLL_TICK_CONF_REG, APB_CLK_FREQ_HZ / 1000000u - 1);
    setRegBits(RTC_CNTL_CLK_CONF_REG, SOC_CLK_SEL_PLL);
    waitCycles(240 * 10);

    /* Timer Group 0, timer 1: free-running microsecond counter */
    writeReg32(TIMG_T1CONFIG_REG(DR_REG_TIMG0_BASE), 0);
    writeReg32(TIMG_T1LOADLO_REG(DR_REG_TIMG0_BASE), 0);
    writeReg32(TIMG_T1LOADHI_REG(DR_REG_TIMG0_BASE), 0);
    writeReg32(TIMG_T1LOAD_REG(DR_REG_TIMG0_BASE), 1);
    writeReg32(TIMG_T1CONFIG_REG(DR_REG_TIMG0_BASE),
               TIMG_T0CONFIG_ENABLE_BIT | TIMG_T0CONFIG_INCREASE_BIT |
               (APB_CLK_FREQ_HZ / 1000000u) << TIMG_T0CONFIG_DIVIDER_SHIFT);
}

u32 ClockDriver::micros() {
    writeReg32(TIMG_T1UPDATE_REG(DR_REG_TIMG0_BASE), 1);
    waitCycles(24); /* the latched value takes a few APB cycles */
    return readReg32(TIMG_T1LO_REG(DR_REG_TIMG0_BASE));
}

u32 ClockDriver::measureCpuKhz() {
    u32 startMicros = micros();
    u32 startCycles = cycles();
    waitCycles(CPU_FREQ_HZ / 1000);
    u32 endMicros = micros();
    u32 endCycles = cycles();
    return (endCycles - startCycles) * 10 / ((endMicros - startMicros) / 100);
}
