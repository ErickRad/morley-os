#pragma once

#include "kernelTypes.h"

class TimerDriver {
public:
    /* Configura Timer Group 0, Timer 0 para gerar interrupcao periodica
       a cada 'periodMicroseconds' microsegundos, disparando IRQ nivel 1 */
    static void initPeriodicTick(u32 periodMicroseconds);

    /* Configura Timer Group 1, Timer 0 para APP_CPU (Core 1)
       TODO: confirmar offset do registrador de mapeamento no TRM */
    static void initPeriodicTickAppCpu(u32 periodMicroseconds);

    /* Deve ser chamado dentro do handler de interrupcao para limpar o
       flag e rearmar o alarme. Também alimenta o WDT periodicamente */
    static void acknowledgeAndRearm();

    /* Alimenta o WDT (RTC e TIMG) - evita reset por timeout */
    static void feedWatchdog();
};
