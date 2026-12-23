/**
 * @file smpControl.h
 * @brief Controle do segundo nucleo.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Liga o APP_CPU.
 * @author Érick Radmann
 */
class SmpControl {
public:
    /**
     * @brief Acorda o core 1.
     *
     * libera o APP_CPU (core 1) para comecar a executar a partir do
     * _resetVector, da mesma forma que o ROM bootloader fez com o
     * PRO_CPU. Deve ser chamado apenas pelo core 0, uma unica vez.
     * @author Érick Radmann
     */
    static void wakeAppCpu();
};
