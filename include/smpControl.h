#pragma once

#include "kernelTypes.h"

class SmpControl {
public:
    /* libera o APP_CPU (core 1) para comecar a executar a partir do
       _resetVector, da mesma forma que o ROM bootloader fez com o
       PRO_CPU. Deve ser chamado apenas pelo core 0, uma unica vez. */
    static void wakeAppCpu();
};
