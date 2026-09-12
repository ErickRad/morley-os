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

#define UART_FIFO_REG(base)      ((base) + 0x0000)
#define UART_STATUS_REG(base)    ((base) + 0x001C)
#define UART_CONF0_REG(base)     ((base) + 0x0020)
#define UART_CONF1_REG(base)     ((base) + 0x0024)
#define UART_CLKDIV_REG(base)    ((base) + 0x0014)
#define UART_INT_ENA_REG(base)   ((base) + 0x0014 + 0x000C)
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

#define TIMG_T0CONFIG_REG(base)   ((base) + 0x0000)
#define TIMG_T0LO_REG(base)       ((base) + 0x0004)
#define TIMG_T0HI_REG(base)       ((base) + 0x0008)
#define TIMG_T0UPDATE_REG(base)   ((base) + 0x000C)
#define TIMG_T0ALARMLO_REG(base)  ((base) + 0x0010)
#define TIMG_T0ALARMHI_REG(base)  ((base) + 0x0014)
#define TIMG_T0LOADLO_REG(base)   ((base) + 0x0018)
#define TIMG_T0LOADHI_REG(base)   ((base) + 0x001C)
#define TIMG_T0LOAD_REG(base)     ((base) + 0x0020)
#define TIMG_INT_ENA_TIMERS_REG(base) ((base) + 0x0098)
#define TIMG_INT_CLR_TIMERS_REG(base) ((base) + 0x00A4)
#define TIMG_INT_ST_TIMERS_REG(base)  ((base) + 0x009C)

#define TIMG_T0CONFIG_ENABLE_BIT     (1u << 31)
#define TIMG_T0CONFIG_AUTORELOAD_BIT (1u << 29)
#define TIMG_T0CONFIG_INCREASE_BIT   (1u << 30)
#define TIMG_T0CONFIG_LEVEL_INT_BIT  (1u << 27)
#define TIMG_T0CONFIG_ALARM_EN_BIT   (1u << 10)
#define TIMG_T0CONFIG_DIVIDER_SHIFT  13

/* Interrupt Matrix: roteia a fonte de interrupcao periferica TG0_T0_LEVEL
 * para uma das 32 linhas de interrupcao da CPU (PRO_CPU). Offset 0x13C
 * confirmado contra o ESP32 Technical Reference Manual, tabela do
 * Interrupt Matrix (Peripheral Interrupt Source -> PRO_CPU Configuration
 * Register). Bits [4:0] = numero da linha de interrupcao da CPU (0-31).
 *
 * Usamos a linha 1 (Level 1, tipo "Level", nao reservada para nenhum
 * periferico interno do core) - mesma escolha usada por padrao pelo
 * proprio HAL da Espressif para interrupcoes de prioridade 1. NAO use
 * a linha 14: essa linha e a NMI interna do Xtensa (nao mascaravel,
 * vetor proprio, nao implementado neste kernel) - roteando o timer pra
 * ela o timer trava o chip na primeira interrupcao.
 */
#define DPORT_PRO_TG_T0_LEVEL_INT_MAP_REG (DR_REG_DPORT_BASE + 0x13C)
#define CPU_INTERRUPT_LINE_TIMER_TICK 1u

#define DPORT_APPCPU_CTRL_A_REG (DR_REG_DPORT_BASE + 0x03A0)
#define DPORT_APPCPU_CTRL_B_REG (DR_REG_DPORT_BASE + 0x03A4)
#define DPORT_APPCPU_CTRL_C_REG (DR_REG_DPORT_BASE + 0x03A8)
#define DPORT_APPCPU_CTRL_D_REG (DR_REG_DPORT_BASE + 0x03AC)
#define DPORT_APPCPU_CLKGATE_EN_BIT (1u << 0)
#define DPORT_APPCPU_RUNSTALL_BIT   (1u << 0)
#define DPORT_APPCPU_RESETTING_BIT  (1u << 0)

#define RTC_CNTL_SW_CPU_STALL_REG (DR_REG_RTCCNTL_BASE + 0x00AC)

#define RTC_CNTL_WDTCONFIG0_REG   (DR_REG_RTCCNTL_BASE + 0x8C)
#define RTC_CNTL_WDTFEED_REG      (DR_REG_RTCCNTL_BASE + 0xA0)
#define RTC_CNTL_WDTWPROTECT_REG  (DR_REG_RTCCNTL_BASE + 0xA4)
#define RTC_CNTL_WDT_EN_BIT              (1u << 31)
#define RTC_CNTL_WDT_FLASHBOOT_MOD_EN_BIT (1u << 10)
#define RTC_CNTL_WDT_WKEY_VALUE   0x50D83AA1u

#define XTAL_FREQ_HZ 40000000u
#define APB_CLK_FREQ_HZ 80000000u