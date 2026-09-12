#include "timerDriver.h"
#include "hwRegs.h"

#define TIMG0_TICK_DIVIDER 80  /* APB (80MHz) / divider = microseconds */
#define TIMG1_TICK_DIVIDER 80

/* Watchdog feed period: ~60 segundos */
#define WDT_FEED_PERIOD_TICKS 60000u  /* 60 segundos @ 1000Hz */

static volatile u32 wdtFeedCounter = 0;

/* Endereços dos watchdogs - ver bootAsm.S */
#define RTC_WDT_KEY    0x50D83AA1u
#define RTC_WDT_PROT   0x3FF480A4
#define RTC_WDT_FEED   0x3FF480A0
#define TIMG_WDT_PROT  0x3FF5F064
#define TIMG_WDT_FEED  0x3FF5F060

void TimerDriver::initPeriodicTick(u32 periodMicroseconds) {
    u32 base = DR_REG_TIMG0_BASE;

    /* Desabilitar o timer antes de reconfigurar */
    writeReg32(TIMG_T0CONFIG_REG(base), 0);
    
    /* Reset do contador */
    writeReg32(TIMG_T0LOADLO_REG(base), 0);
    writeReg32(TIMG_T0LOADHI_REG(base), 0);
    writeReg32(TIMG_T0LOAD_REG(base), 1);

    /* Configurar alarme: período em microsegundos */
    writeReg32(TIMG_T0ALARMLO_REG(base), periodMicroseconds);
    writeReg32(TIMG_T0ALARMHI_REG(base), 0);

    /* Configurar timer */
    u32 config = TIMG_T0CONFIG_ENABLE_BIT
               | TIMG_T0CONFIG_AUTORELOAD_BIT
               | TIMG_T0CONFIG_INCREASE_BIT
               | TIMG_T0CONFIG_LEVEL_INT_BIT
               | TIMG_T0CONFIG_ALARM_EN_BIT
               | (TIMG0_TICK_DIVIDER << TIMG_T0CONFIG_DIVIDER_SHIFT);

    writeReg32(TIMG_T0CONFIG_REG(base), config);

    /* Habilitar interrupção do timer */
    writeReg32(TIMG_INT_ENA_TIMERS_REG(base), 0x1);
    
    /* Mapear interrupção para linha 1 da CPU PRO */
    writeReg32(DPORT_PRO_TG_T0_LEVEL_INT_MAP_REG, CPU_INTERRUPT_LINE_TIMER_TICK);

    /* Habilitar interrupção de nível 1 */
    u32 currentIntEnable;
    __asm__ volatile("rsr.intenable %0" : "=r"(currentIntEnable));
    currentIntEnable |= (1u << 1);
    __asm__ volatile("wsr.intenable %0; rsync" :: "r"(currentIntEnable));
}

void TimerDriver::acknowledgeAndRearm() {
    u32 base = DR_REG_TIMG0_BASE;
    
    /* Limpar flag de interrupção */
    writeReg32(TIMG_INT_CLR_TIMERS_REG(base), 0x1);
    
    /* Rearmar o alarme */
    setRegBits(TIMG_T0CONFIG_REG(base), TIMG_T0CONFIG_ALARM_EN_BIT);
    
    /* Feed do WDT periodicamente */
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
