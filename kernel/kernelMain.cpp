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

static void idleTaskCore0(void* arg) {
    (void)arg;
    for (;;) {
        Scheduler::yield();
    }
}

static void idleTaskCore1(void* arg) {
    (void)arg;
    for (;;) {
        Scheduler::yield();
    }
}

static void disableFlashbootWatchdog() {
    writeReg32(RTC_CNTL_WDTWPROTECT_REG, RTC_CNTL_WDT_WKEY_VALUE);
    clearRegBits(RTC_CNTL_WDTCONFIG0_REG, RTC_CNTL_WDT_FLASHBOOT_MOD_EN_BIT);
    writeReg32(RTC_CNTL_WDTWPROTECT_REG, 0);
}

extern "C" void kernelBootCore0() {
    UartDriver::putChar('K');
    UartDriver::putChar('\n');
    for (;;);
}

extern "C" void kernelBootCore1() {
    Scheduler::createThread("idle-core1", idleTaskCore1, nullptr, 0, 2048, CORE_APP);
    appCpuReady = true;
    Scheduler::startSchedulingOnThisCore();
}
