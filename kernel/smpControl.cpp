/**
 * @file smpControl.cpp
 * @brief Sequencia que liga o core 1.
 * @author Érick Radmann
 */

#include "smpControl.h"
#include "hwRegs.h"

/* Sequencia baseada em components/esp32/cpu_start.c do ESP-IDF oficial
 * (start_cpu0_default -> bloco "Enable clock and reset APP CPU"):
 *
 *   DPORT_SET_PERI_REG_MASK(DPORT_APPCPU_CTRL_B_REG, DPORT_APPCPU_CLKGATE_EN);
 *   DPORT_CLEAR_PERI_REG_MASK(DPORT_APPCPU_CTRL_C_REG, DPORT_APPCPU_RUNSTALL);
 *   DPORT_SET_PERI_REG_MASK(DPORT_APPCPU_CTRL_A_REG, DPORT_APPCPU_RESETTING);
 *   DPORT_CLEAR_PERI_REG_MASK(DPORT_APPCPU_CTRL_A_REG, DPORT_APPCPU_RESETTING);
 *   ets_set_appcpu_boot_addr((uint32_t)call_start_cpu1);
 *
 * A funcao ROM ets_set_appcpu_boot_addr() e documentada como apenas
 * escrevendo o endereco em DPORT_APPCPU_CTRL_D_REG (registrador dedicado
 * a esse proposito - "APPCPU_CTRL_REG_D" na doc oficial da Espressif),
 * entao escrevemos diretamente ali para nao depender de chamar uma
 * funcao dentro da ROM (o que exigiria confirmar o endereco exato dela,
 * que muda entre revisoes de chip/ROM). Isso evita uma dependencia
 * fragil e mantem o boot 100% dentro do nosso proprio codigo. */

/* endereco de entrada do APP_CPU = mesmo _resetVector usado pelo PRO_CPU;
   a deteccao de core dentro dele (via PRID) direciona corretamente para
   _core1Entry. Declarado em escopo de arquivo (nao dentro da funcao)
   porque este compilador nao aceita 'extern "C"' dentro do corpo de uma
   funcao-membro estatica de classe. */
extern "C" void _resetVector();

void SmpControl::wakeAppCpu() {
    setRegBits(DPORT_APPCPU_CTRL_B_REG, DPORT_APPCPU_CLKGATE_EN_BIT);
    clearRegBits(DPORT_APPCPU_CTRL_C_REG, DPORT_APPCPU_RUNSTALL_BIT);
    setRegBits(DPORT_APPCPU_CTRL_A_REG, DPORT_APPCPU_RESETTING_BIT);
    clearRegBits(DPORT_APPCPU_CTRL_A_REG, DPORT_APPCPU_RESETTING_BIT);

    /* depois do reset, como no ESP-IDF: a ROM do core 1 espera este endereco */
    writeReg32(DPORT_APPCPU_CTRL_D_REG, (u32)&_resetVector);
}
