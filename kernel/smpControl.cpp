/**
 * @file smpControl.cpp
 * @brief Sequence that turns on core 1.
 * @author Érick Radmann
 */

#include "smpControl.h"
#include "hwRegs.h"

/* Sequence based on components/esp32/cpu_start.c from the official ESP-IDF
 * (start_cpu0_default -> "Enable clock and reset APP CPU" block):
 *
 *   DPORT_SET_PERI_REG_MASK(DPORT_APPCPU_CTRL_B_REG, DPORT_APPCPU_CLKGATE_EN);
 *   DPORT_CLEAR_PERI_REG_MASK(DPORT_APPCPU_CTRL_C_REG, DPORT_APPCPU_RUNSTALL);
 *   DPORT_SET_PERI_REG_MASK(DPORT_APPCPU_CTRL_A_REG, DPORT_APPCPU_RESETTING);
 *   DPORT_CLEAR_PERI_REG_MASK(DPORT_APPCPU_CTRL_A_REG, DPORT_APPCPU_RESETTING);
 *   ets_set_appcpu_boot_addr((uint32_t)call_start_cpu1);
 *
 * The ROM function ets_set_appcpu_boot_addr() is documented as only
 * writing the address to DPORT_APPCPU_CTRL_D_REG (a register dedicated
 * to that purpose - "APPCPU_CTRL_REG_D" in Espressif's documentation),
 * so we write there directly instead of depending on a call to a
 * function inside the ROM (which would require its exact address,
 * and that changes between chip/ROM revisions). This avoids a fragile
 * dependency and keeps the boot 100% inside our own code. */

/* APP_CPU entry address = the same _resetVector used by the PRO_CPU;
   the core detection inside it (through PRID) leads to
   _core1Entry. Declared at file scope (not inside the function)
   because this compiler does not accept 'extern "C"' inside the body of a
   static class member function. */
extern "C" void _resetVector();

void SmpControl::wakeAppCpu() {
    setRegBits(DPORT_APPCPU_CTRL_B_REG, DPORT_APPCPU_CLKGATE_EN_BIT);
    clearRegBits(DPORT_APPCPU_CTRL_C_REG, DPORT_APPCPU_RUNSTALL_BIT);
    setRegBits(DPORT_APPCPU_CTRL_A_REG, DPORT_APPCPU_RESETTING_BIT);
    clearRegBits(DPORT_APPCPU_CTRL_A_REG, DPORT_APPCPU_RESETTING_BIT);

    /* after the reset, as in ESP-IDF: the core 1 ROM waits for this address */
    writeReg32(DPORT_APPCPU_CTRL_D_REG, (u32)&_resetVector);
}
