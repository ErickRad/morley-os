/**
 * @file timerDriver.h
 * @brief Tick periodico dos dois nucleos.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Driver dos Timer Groups 0 e 1.
 * @author Érick Radmann
 */
class TimerDriver {
public:
    /**
     * @brief Inicia o tick do core 0.
     *
     * Configura Timer Group 0, Timer 0 para gerar interrupcao periodica
     * a cada 'periodMicroseconds' microsegundos, disparando IRQ nivel 1
     * @param periodMicroseconds intervalo entre ticks, em microssegundos
     * @author Érick Radmann
     */
    static void initPeriodicTick(u32 periodMicroseconds);

    /**
     * @brief Inicia o tick do core 1.
     *
     * Configura Timer Group 1, Timer 0 para APP_CPU (Core 1).
     * Deve ser chamado no proprio core 1
     * @param periodMicroseconds intervalo entre ticks, em microssegundos
     * @author Érick Radmann
     */
    static void initPeriodicTickAppCpu(u32 periodMicroseconds);

    /**
     * @brief Confirma a interrupcao e rearma o alarme.
     *
     * Deve ser chamado dentro do handler de interrupcao para limpar o
     * flag e rearmar o alarme. Também alimenta o WDT periodicamente
     * @param coreId nucleo: CORE_PRO (0) ou CORE_APP (1)
     * @author Érick Radmann
     */
    static void acknowledgeAndRearm(u32 coreId);

    /**
     * @brief Alimenta os watchdogs.
     *
     * Alimenta o WDT (RTC e TIMG) - evita reset por timeout
     * @author Érick Radmann
     */
    static void feedWatchdog();
};
