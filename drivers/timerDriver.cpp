/**
 * @file timerDriver.cpp
 * @brief Tick implementation (API documented in timerDriver.h).
 * @author Érick Radmann
 */

#include "timerDriver.h"
#include "hwRegs.h"
#include "interrupts.h"

#define TIMG_TICK_DIVIDER (APB_CLK_FREQ_HZ / 1000000u)  /* 1 count = 1 us */

/* Watchdog feed period: about 60 seconds */
#define WDT_FEED_PERIOD_TICKS 60000u  /* 60 seconds at 1000 Hz */

static volatile u32 wdtFeedCounter = 0;

/* Watchdog addresses - see bootAsm.S */
#define RTC_WDT_KEY    0x50D83AA1u
#define RTC_WDT_PROT   0x3FF480A4
#define RTC_WDT_FEED   0x3FF480A0
#define TIMG_WDT_PROT  0x3FF5F064
#define TIMG_WDT_FEED  0x3FF5F060

/**
 * @brief Configures a timer and enables its interrupt on the current core.
 *
 * Must run on the core that will receive the tick: INTENABLE is per core
 * @param base peripheral base address
 * @param intMapReg interrupt matrix register
 * @param periodMicroseconds interval between ticks, in microseconds
 * @author Érick Radmann
 */
static void startTick(u32 base, u32 intMapReg, u32 periodMicroseconds) {
    /* Disable the timer before reconfiguring it */
    writeReg32(TIMG_T0CONFIG_REG(base), 0);
    
    /* Reset the counter */
    writeReg32(TIMG_T0LOADLO_REG(base), 0);
    writeReg32(TIMG_T0LOADHI_REG(base), 0);
    writeReg32(TIMG_T0LOAD_REG(base), 1);

    /* Set the alarm: period in microseconds */
    writeReg32(TIMG_T0ALARMLO_REG(base), periodMicroseconds);
    writeReg32(TIMG_T0ALARMHI_REG(base), 0);

    /* Configure the timer */
    u32 config = TIMG_T0CONFIG_ENABLE_BIT
               | TIMG_T0CONFIG_AUTORELOAD_BIT
               | TIMG_T0CONFIG_INCREASE_BIT
               | TIMG_T0CONFIG_LEVEL_INT_BIT
               | TIMG_T0CONFIG_ALARM_EN_BIT
               | (TIMG_TICK_DIVIDER << TIMG_T0CONFIG_DIVIDER_SHIFT);

    writeReg32(TIMG_T0CONFIG_REG(base), config);

    /* Enable the timer interrupt */
    writeReg32(TIMG_INT_ENA_TIMERS_REG(base), 0x1);
    
    /* Map the interrupt to CPU line 1 */
    writeReg32(intMapReg, CPU_INTERRUPT_LINE_TIMER_TICK);

    Interrupts::enable(CPU_INTERRUPT_LINE_OTHER_CORE);
    Interrupts::enable(CPU_INTERRUPT_LINE_SOFTWARE);
    Interrupts::enable(CPU_INTERRUPT_LINE_TIMER_TICK);
}

void TimerDriver::initPeriodicTick(u32 periodMicroseconds) {
    writeReg32(DPORT_PRO_CPU_INTR_FROM_CPU_0_MAP_REG, CPU_INTERRUPT_LINE_OTHER_CORE);
    startTick(DR_REG_TIMG0_BASE, DPORT_PRO_TG_T0_LEVEL_INT_MAP_REG, periodMicroseconds);
}

void TimerDriver::initPeriodicTickAppCpu(u32 periodMicroseconds) {
    writeReg32(DPORT_APP_CPU_INTR_FROM_CPU_1_MAP_REG, CPU_INTERRUPT_LINE_OTHER_CORE);
    startTick(DR_REG_TIMG1_BASE, DPORT_APP_TG1_T0_LEVEL_INT_MAP_REG, periodMicroseconds);
}

void TimerDriver::acknowledgeAndRearm(u32 coreId) {
    u32 base = (coreId == CORE_PRO) ? DR_REG_TIMG0_BASE : DR_REG_TIMG1_BASE;
    
    /* Clear the interrupt flag */
    writeReg32(TIMG_INT_CLR_TIMERS_REG(base), 0x1);
    
    /* Rearm the alarm */
    setRegBits(TIMG_T0CONFIG_REG(base), TIMG_T0CONFIG_ALARM_EN_BIT);
    
    /* Feed the WDT periodically */
    wdtFeedCounter++;
    if (wdtFeedCounter >= WDT_FEED_PERIOD_TICKS) {
        feedWatchdog();
        wdtFeedCounter = 0;
    }
}

void TimerDriver::feedWatchdog() {
    /* RTC WDT feed */
    writeReg32(RTC_WDT_PROT, RTC_WDT_KEY);
    writeReg32(RTC_WDT_FEED, 1);
    writeReg32(RTC_WDT_PROT, 0);
    
    /* TG0 WDT feed */
    writeReg32(TIMG_WDT_PROT, RTC_WDT_KEY);
    writeReg32(TIMG_WDT_FEED, 1);
    writeReg32(TIMG_WDT_PROT, 0);
}
