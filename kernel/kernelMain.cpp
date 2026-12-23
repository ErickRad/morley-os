/**
 * @file kernelMain.cpp
 * @brief Inicializacao dos dois nucleos.
 * @author Érick Radmann
 */

#include "kernelTypes.h"
#include "uartDriver.h"
#include "kernelHeap.h"
#include "scheduler.h"
#include "vfs.h"
#include "shell.h"
#include "smpControl.h"
#include "timerDriver.h"
#include "hwRegs.h"

extern "C" {
    extern u8 _heapStart;
    extern u8 _heapEnd;
}

static volatile bool appCpuReady = false;

/**
 * @brief Thread ociosa do core 0; tambem recolhe threads encerradas.
 * @param arg nao usado
 * @author Érick Radmann
 */
static void idleTaskCore0(void* arg) {
    (void)arg;
    for (;;) {
        Scheduler::reapZombies();
        Scheduler::yield();
    }
}

/**
 * @brief Thread ociosa do core 1.
 * @param arg nao usado
 * @author Érick Radmann
 */
static void idleTaskCore1(void* arg) {
    (void)arg;
    for (;;) {
        Scheduler::yield();
    }
}

/**
 * @brief Desliga a protecao de boot do watchdog RTC.
 * @author Érick Radmann
 */
static void disableFlashbootWatchdog() {
    writeReg32(RTC_CNTL_WDTWPROTECT_REG, RTC_CNTL_WDT_WKEY_VALUE);
    clearRegBits(RTC_CNTL_WDTCONFIG0_REG, RTC_CNTL_WDT_FLASHBOOT_MOD_EN_BIT);
    writeReg32(RTC_CNTL_WDTWPROTECT_REG, 0);
}

/**
 * @brief Ponto de entrada em C++ do core 0.
 * @author Érick Radmann
 */
extern "C" void kernelBootCore0() {
    disableFlashbootWatchdog();

    UartDriver::init(115200);
    UartDriver::putStringLine(">>> MORLEY KERNEL");

    u32 heapSize = (u32)(&_heapEnd - &_heapStart);
    kernelHeapInit(&_heapStart, heapSize);

    Scheduler::init();
    Vfs::init();
    Shell::init();

    Scheduler::createThread("idle-core0", idleTaskCore0, nullptr, 0, 2048, CORE_PRO, true);
    Scheduler::createThread("shell", &Shell::runLoop, nullptr, 10, 16384, CORE_PRO, true);

    UartDriver::putStringLine("Waking Core1...");
    SmpControl::wakeAppCpu();

    u32 waitSpins = 0;
    const u32 maxWaitSpins = 20000000u;
    while (!appCpuReady && waitSpins < maxWaitSpins) {
        waitSpins++;
    }
    if (!appCpuReady) {
        UartDriver::putStringLine("WARN: Core1 timeout");
    } else {
        UartDriver::putStringLine("Core1 OK");
    }

    UartDriver::putString("Timer ");
    UartDriver::putU32(KERNEL_TICK_HZ);
    UartDriver::putStringLine("Hz");
    TimerDriver::initPeriodicTick(1000000u / KERNEL_TICK_HZ);

    Scheduler::startSchedulingOnThisCore();
}

/**
 * @brief Ponto de entrada em C++ do core 1.
 * @author Érick Radmann
 */
extern "C" void kernelBootCore1() {
    Scheduler::createThread("idle-core1", idleTaskCore1, nullptr, 0, 2048, CORE_APP, true);
    appCpuReady = true;
    TimerDriver::initPeriodicTickAppCpu(1000000u / KERNEL_TICK_HZ);
    Scheduler::startSchedulingOnThisCore();
}
