/**
 * @file hwRegs.h
 * @brief ESP32 register addresses and bits, checked against the ESP-IDF headers.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

#define DR_REG_UART_BASE     0x3FF40000
#define DR_REG_UART1_BASE    0x3FF50000
#define DR_REG_UART2_BASE    0x3FF6E000
#define DR_REG_GPIO_BASE     0x3FF44000
#define DR_REG_TIMG0_BASE    0x3FF5F000
#define DR_REG_TIMG1_BASE    0x3FF60000
#define DR_REG_DPORT_BASE    0x3FF00000
#define DR_REG_RTCCNTL_BASE  0x3FF48000
#define DR_REG_IO_MUX_BASE   0x3FF49000
#define DR_REG_RTCIO_BASE    0x3FF48400
#define DR_REG_SENS_BASE     0x3FF48800
#define DR_REG_LEDC_BASE     0x3FF59000

#define UART_FIFO_REG(base)      ((base) + 0x0000)
#define UART_STATUS_REG(base)    ((base) + 0x001C)
#define UART_CONF0_REG(base)     ((base) + 0x0020)
#define UART_CONF1_REG(base)     ((base) + 0x0024)
#define UART_CLKDIV_REG(base)    ((base) + 0x0014)
#define UART_INT_ENA_REG(base)   ((base) + 0x000C)
#define UART_INT_ST_REG(base)    ((base) + 0x0008)
#define UART_INT_CLR_REG(base)   ((base) + 0x0010)

#define UART_STATUS_TXFIFO_CNT_SHIFT 16
#define UART_STATUS_TXFIFO_CNT_MASK  0xFF
#define UART_STATUS_RXFIFO_CNT_SHIFT 0
#define UART_STATUS_RXFIFO_CNT_MASK  0xFF

#define GPIO_OUT_REG        (DR_REG_GPIO_BASE + 0x0004)
#define GPIO_OUT_W1TS_REG   (DR_REG_GPIO_BASE + 0x0008)
#define GPIO_OUT_W1TC_REG   (DR_REG_GPIO_BASE + 0x000C)
#define GPIO_ENABLE_REG     (DR_REG_GPIO_BASE + 0x0020)
#define GPIO_ENABLE_W1TS_REG (DR_REG_GPIO_BASE + 0x0024)
#define GPIO_IN_REG         (DR_REG_GPIO_BASE + 0x003C)
#define GPIO_OUT1_W1TS_REG  (DR_REG_GPIO_BASE + 0x0014)
#define GPIO_OUT1_W1TC_REG  (DR_REG_GPIO_BASE + 0x0018)
#define GPIO_ENABLE_W1TC_REG (DR_REG_GPIO_BASE + 0x0028)
#define GPIO_ENABLE1_W1TS_REG (DR_REG_GPIO_BASE + 0x0030)
#define GPIO_ENABLE1_W1TC_REG (DR_REG_GPIO_BASE + 0x0034)
#define GPIO_IN1_REG        (DR_REG_GPIO_BASE + 0x0040)
#define GPIO_FUNC_OUT_SEL_CFG_REG(pin) (DR_REG_GPIO_BASE + 0x0530 + 4 * (pin))

#define TIMG_T0CONFIG_REG(base)   ((base) + 0x0000)
#define TIMG_T0LO_REG(base)       ((base) + 0x0004)
#define TIMG_T0HI_REG(base)       ((base) + 0x0008)
#define TIMG_T0UPDATE_REG(base)   ((base) + 0x000C)
#define TIMG_T0ALARMLO_REG(base)  ((base) + 0x0010)
#define TIMG_T0ALARMHI_REG(base)  ((base) + 0x0014)
#define TIMG_T0LOADLO_REG(base)   ((base) + 0x0018)
#define TIMG_T0LOADHI_REG(base)   ((base) + 0x001C)
#define TIMG_T0LOAD_REG(base)     ((base) + 0x0020)
#define TIMG_T1CONFIG_REG(base)   ((base) + 0x0024)
#define TIMG_T1LO_REG(base)       ((base) + 0x0028)
#define TIMG_T1UPDATE_REG(base)   ((base) + 0x0030)
#define TIMG_T1LOADLO_REG(base)   ((base) + 0x003C)
#define TIMG_T1LOADHI_REG(base)   ((base) + 0x0040)
#define TIMG_T1LOAD_REG(base)     ((base) + 0x0044)
#define TIMG_INT_ENA_TIMERS_REG(base) ((base) + 0x0098)
#define TIMG_INT_CLR_TIMERS_REG(base) ((base) + 0x00A4)
#define TIMG_INT_ST_TIMERS_REG(base)  ((base) + 0x00A0)

#define TIMG_T0CONFIG_ENABLE_BIT     (1u << 31)
#define TIMG_T0CONFIG_AUTORELOAD_BIT (1u << 29)
#define TIMG_T0CONFIG_INCREASE_BIT   (1u << 30)
#define TIMG_T0CONFIG_LEVEL_INT_BIT  (1u << 11)
#define TIMG_T0CONFIG_ALARM_EN_BIT   (1u << 10)
#define TIMG_T0CONFIG_DIVIDER_SHIFT  13

/* Interrupt Matrix: routes the peripheral interrupt source TG0_T0_LEVEL
 * to one of the 32 CPU interrupt lines (PRO_CPU). Offset 0x13C
 * confirmed against the ESP32 Technical Reference Manual, table of the
 * Interrupt Matrix (Peripheral Interrupt Source -> PRO_CPU Configuration
 * Register). Bits [4:0] = CPU interrupt line number (0-31).
 *
 * We use line 1 (Level 1, "Level" type, not reserved for any internal
 * core peripheral) - the same default choice as Espressif's own
 * HAL for priority 1 interrupts. Do NOT use
 * line 14: it is the internal Xtensa NMI (not maskable, with its
 * own vector, not implemented in this kernel) - routing the timer to
 * it hangs the chip on the first interrupt.
 */
#define DPORT_PRO_TG_T0_LEVEL_INT_MAP_REG (DR_REG_DPORT_BASE + 0x13C)
#define DPORT_APP_TG1_T0_LEVEL_INT_MAP_REG (DR_REG_DPORT_BASE + 0x260)
#define CPU_INTERRUPT_LINE_TIMER_TICK 1u
#define CPU_INTERRUPT_LINE_OTHER_CORE 2u
#define CPU_INTERRUPT_LINE_WIFI       3u
#define CPU_INTERRUPT_LINE_SOFTWARE   7u /* internal: set with wsr.intset */

#define DPORT_CPU_INTR_FROM_CPU_0_REG (DR_REG_DPORT_BASE + 0x0DC)
#define DPORT_CPU_INTR_FROM_CPU_1_REG (DR_REG_DPORT_BASE + 0x0E0)
#define DPORT_PRO_MAC_INTR_MAP_REG (DR_REG_DPORT_BASE + 0x104)
#define DPORT_APP_MAC_INTR_MAP_REG (DR_REG_DPORT_BASE + 0x218)
#define DPORT_PRO_CPU_INTR_FROM_CPU_0_MAP_REG (DR_REG_DPORT_BASE + 0x164)
#define DPORT_APP_CPU_INTR_FROM_CPU_1_MAP_REG (DR_REG_DPORT_BASE + 0x27C)

#define DPORT_APPCPU_CTRL_A_REG (DR_REG_DPORT_BASE + 0x002C)
#define DPORT_APPCPU_CTRL_B_REG (DR_REG_DPORT_BASE + 0x0030)
#define DPORT_APPCPU_CTRL_C_REG (DR_REG_DPORT_BASE + 0x0034)
#define DPORT_APPCPU_CTRL_D_REG (DR_REG_DPORT_BASE + 0x0038)
#define DPORT_APPCPU_CLKGATE_EN_BIT (1u << 0)
#define DPORT_APPCPU_RUNSTALL_BIT   (1u << 0)
#define DPORT_APPCPU_RESETTING_BIT  (1u << 0)

#define DPORT_PERI_CLK_EN_REG (DR_REG_DPORT_BASE + 0x001C)
#define DPORT_PERI_RST_EN_REG (DR_REG_DPORT_BASE + 0x0020)
#define UART_DATE_REG 0x3FF40078

#define RNG_DATA_REG 0x3FF75144

#define RTC_CNTL_SW_CPU_STALL_REG (DR_REG_RTCCNTL_BASE + 0x00AC)

#define RTC_CNTL_OPTIONS0_REG     (DR_REG_RTCCNTL_BASE + 0x00)
#define RTC_CNTL_SW_SYS_RST_BIT   (1u << 31)
#define RTC_CNTL_STATE0_REG       (DR_REG_RTCCNTL_BASE + 0x18)
#define RTC_CNTL_SLEEP_EN_BIT     (1u << 31)
#define RTC_CNTL_RESET_STATE_REG  (DR_REG_RTCCNTL_BASE + 0x34)
#define RTC_CNTL_WAKEUP_STATE_REG (DR_REG_RTCCNTL_BASE + 0x38)
#define RTC_CNTL_DIG_PWC_REG      (DR_REG_RTCCNTL_BASE + 0x84)
#define RTC_CNTL_DG_WRAP_PD_EN_BIT (1u << 31)
#define RTC_CNTL_WDTCONFIG0_REG   (DR_REG_RTCCNTL_BASE + 0x8C)
#define RTC_CNTL_WDTFEED_REG      (DR_REG_RTCCNTL_BASE + 0xA0)
#define RTC_CNTL_WDTWPROTECT_REG  (DR_REG_RTCCNTL_BASE + 0xA4)
#define RTC_CNTL_WDT_EN_BIT              (1u << 31)
#define RTC_CNTL_WDT_FLASHBOOT_MOD_EN_BIT (1u << 10)
#define RTC_CNTL_WDT_WKEY_VALUE   0x50D83AA1u

#define SENS_SAR_READ_CTRL_REG    (DR_REG_SENS_BASE + 0x00)
#define SENS_SAR1_DATA_INV_BIT    (1u << 28)
#define SENS_SAR1_DIG_FORCE_BIT   (1u << 27)
#define SENS_SAR1_12_BITS         (3u << 16)
#define SENS_SAR_MEAS_WAIT2_REG   (DR_REG_SENS_BASE + 0x0C)
#define SENS_FORCE_XPD_SAR_ON     (3u << 18)
#define SENS_FORCE_XPD_AMP_OFF    (2u << 16)
#define SENS_SAR_MEAS_CTRL_REG    (DR_REG_SENS_BASE + 0x10)
#define SENS_AMP_FSM_BITS         (0xFFFu << 4)
#define SENS_SAR_START_FORCE_REG  (DR_REG_SENS_BASE + 0x2C)
#define SENS_SAR1_WIDTH_12        3u
#define SENS_SAR_ATTEN1_REG       (DR_REG_SENS_BASE + 0x34)
#define SENS_SAR_SLAVE_ADDR3_REG  (DR_REG_SENS_BASE + 0x44)
#define SENS_SAR_TSENS_CTRL_REG   (DR_REG_SENS_BASE + 0x4C)
#define SENS_TSENS_DUMP_OUT_BIT   (1u << 26)
#define SENS_TSENS_POWER_UP_FORCE_BIT (1u << 25)
#define SENS_TSENS_POWER_UP_BIT   (1u << 24)
#define SENS_SAR_MEAS_START1_REG  (DR_REG_SENS_BASE + 0x54)
#define SENS_SAR1_EN_PAD_FORCE_BIT (1u << 31)
#define SENS_MEAS1_START_FORCE_BIT (1u << 18)
#define SENS_MEAS1_START_SAR_BIT  (1u << 17)
#define SENS_MEAS1_DONE_SAR_BIT   (1u << 16)

#define DPORT_PERIP_CLK_EN_REG    (DR_REG_DPORT_BASE + 0xC0)
#define DPORT_PERIP_RST_EN_REG    (DR_REG_DPORT_BASE + 0xC4)
#define DPORT_LEDC_BIT            (1u << 11)

#define EFUSE_BLK0_RDATA1_REG     0x3FF5A004
#define EFUSE_BLK0_RDATA2_REG     0x3FF5A008
#define EFUSE_BLK0_RDATA3_REG     0x3FF5A00C
#define EFUSE_BLK0_RDATA4_REG     0x3FF5A010
#define EFUSE_BLK0_RDATA5_REG     0x3FF5A014
#define APB_CTRL_DATE_REG         0x3FF6607C

#define XTAL_FREQ_HZ 40000000u
/* after ClockDriver::init(); the ROM leaves the chip on the 40 MHz crystal */
#define CPU_FREQ_HZ 240000000u
#define APB_CLK_FREQ_HZ 80000000u
