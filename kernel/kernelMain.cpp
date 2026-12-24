/**
 * @file kernelMain.cpp
 * @brief Startup of both cores.
 * @author Érick Radmann
 */

#include "kernelTypes.h"
#include "bluetoothController.h"
#include "uartDriver.h"
#include "kernelHeap.h"
#include "scheduler.h"
#include "vfs.h"
#include "shell.h"
#include "programs.h"
#include "smpControl.h"
#include "statusLed.h"
#include "timerDriver.h"
#include "hwRegs.h"
#include "interrupts.h"
#include "clockDriver.h"
#include "flashDriver.h"
#include "kernelLog.h"
#include "persist.h"
#include "random.h"

using Log = KernelLog::Line;

extern "C" {
    extern u8 _heapStart;
    extern u8 _heapEnd;
    extern u8 _upperHeapStart, _upperHeapEnd, _thirdHeapStart, _thirdHeapEnd, _fourthHeapStart, _fourthHeapEnd;
    extern u8 _core0StackBottom, _core0StackTop, _core1StackBottom, _core1StackTop;
    extern u8 _iramStart, _iramEnd, _rodataStart, _bssEnd;
}

static volatile bool appCpuReady = false;

/**
 * @brief Core 0 idle thread; also collects finished threads.
 * @param arg unused
 * @author Érick Radmann
 */
static void idleTaskCore0(void* arg) {
    (void)arg;
    kernelHeapAdd(&_core0StackBottom, (u32)(&_core0StackTop - &_core0StackBottom)); /* only the boot used it */
    for (;;) {
        Scheduler::reapZombies();
        __asm__ volatile("waiti 0");
    }
}

/**
 * @brief Core 1 idle thread.
 * @param arg unused
 * @author Érick Radmann
 */
static void idleTaskCore1(void* arg) {
    (void)arg;
    kernelHeapAdd(&_core1StackBottom, (u32)(&_core1StackTop - &_core1StackBottom)); /* only the boot used it */
    for (;;) {
        __asm__ volatile("waiti 0");
    }
}

/**
 * @brief Turns off the RTC watchdog boot protection.
 * @author Érick Radmann
 */
static void disableFlashbootWatchdog() {
    writeReg32(RTC_CNTL_WDTWPROTECT_REG, RTC_CNTL_WDT_WKEY_VALUE);
    clearRegBits(RTC_CNTL_WDTCONFIG0_REG, RTC_CNTL_WDT_FLASHBOOT_MOD_EN_BIT);
    writeReg32(RTC_CNTL_WDTWPROTECT_REG, 0);
}

/**
 * @brief C++ entry point of core 0.
 * @author Érick Radmann
 */
extern "C" void kernelBootCore0() {
    disableFlashbootWatchdog();
    Interrupts::init();
    StatusLed::start();
    UartDriver::waitTransmitDone();
    ClockDriver::init();
    UartDriver::init(115200);

    u32 coreId;
    __asm__ volatile("rsr.prid %0" : "=r"(coreId));
    u32 cpuKhz = ClockDriver::measureCpuKhz();
    UartDriver::putString("\r\n");
    Log("morley") << "Morley OS " MORLEY_VERSION " (built " __DATE__ " " __TIME__ ", gcc " __VERSION__ ")";
    Log("cpu") << "ESP32 Xtensa LX6, 2 cores, FPU enabled";
    Log("clock") << "PLL locked, CPU " << cpuKhz / 1000 << "." << cpuKhz % 1000 / 100 << " MHz, APB "
                 << APB_CLK_FREQ_HZ / 1000000u << " MHz";
    Log("uart0") << "console at 115200 baud, 8N1";

    u32 heapSize = (u32)(&_heapEnd - &_heapStart);
    kernelHeapInit(&_heapStart, heapSize);
    kernelHeapAvoid(BluetoothController::places, 3);
    Log("memory") << "kernel " << (u32)(&_bssEnd - &_rodataStart) / 1024 << " KB data, "
                  << (u32)(&_iramEnd - &_iramStart) / 1024 << " KB code, heap "
                  << (heapSize + (u32)(&_upperHeapEnd - &_upperHeapStart) + (u32)(&_thirdHeapEnd - &_thirdHeapStart) +
                      (u32)(&_fourthHeapEnd - &_fourthHeapStart) + (u32)(&_core1StackTop - &_core0StackBottom)) / 1024 << " KB";

    Scheduler::init();
    Log("sched") << "preemptive, " << MAX_THREADS << " slots, " << SCHEDULER_DEFAULT_TIMESLICE_TICKS << " ms time slice";
    bool hasFlash = FlashDriver::init();
    if (!Programs::map()) {
        KernelLog::Line("flash", KernelLog::Level::Error) << "the programs do not match this kernel, run make flash";
        StatusLed::panic();
    }
    Log("flash") << FlashDriver::sizeBytes() / 1048576u << " MB SPI flash, dual output at 40 MHz";
    Log("flash") << Programs::sizeBytes() / 1024 << " KB of programs, run from flash";
    Vfs::init();
    u32 noise[8];
    Random::noise((u8*)noise);
    __stack_chk_guard = noise[0]; /* no function that checks it is running yet */
    Shell::init();
    Log("vfs") << "root mounted, " << Vfs::usedNodes() << " nodes";
    if (!hasFlash) KernelLog::Line("flash", KernelLog::Level::Error) << "unknown chip, files will not persist";
    else if (Persist::load()) Log("flash") << "saved files restored, " << Vfs::usedNodes() << " nodes";
    else Log("flash") << "no saved files";

    bool threadsOk = Scheduler::createThread("idle-core0", idleTaskCore0, nullptr, 0, 1024, CORE_PRO, true) > 0;
    threadsOk = Scheduler::createThread("shell", &Shell::runLoop, nullptr, 10, 10240, CORE_PRO, true) > 0 && threadsOk;
    if (!threadsOk) KernelLog::Line("sched", KernelLog::Level::Error) << "could not create the system threads";

    SmpControl::wakeAppCpu();
    u32 start = ClockDriver::micros();
    while (!appCpuReady && ClockDriver::micros() - start < 1000000u) {
    }
    /* only now: the ROM uses the start of this memory while it starts core 1 */
    kernelHeapAdd(&_thirdHeapStart, (u32)(&_thirdHeapEnd - &_thirdHeapStart));
    kernelHeapAdd(&_upperHeapStart, (u32)(&_upperHeapEnd - &_upperHeapStart));
    kernelHeapAdd(&_fourthHeapStart, (u32)(&_fourthHeapEnd - &_fourthHeapStart));
    if (appCpuReady) Log("smp") << "core 1 online";
    else KernelLog::Line("smp", KernelLog::Level::Warning) << "core 1 did not start, continuing on one core";

    Log("timer") << KERNEL_TICK_HZ << " Hz tick on each core";
    Log("morley") << "boot complete, starting shell";
    /* last step: the first tick leaves this code for good */
    TimerDriver::initPeriodicTick(1000000u / KERNEL_TICK_HZ);

    Scheduler::startSchedulingOnThisCore();
}

/**
 * @brief C++ entry point of core 1.
 * @author Érick Radmann
 */
extern "C" void kernelBootCore1() {
    Scheduler::createThread("idle-core1", idleTaskCore1, nullptr, 0, 1024, CORE_APP, true);
    appCpuReady = true;
    TimerDriver::initPeriodicTickAppCpu(1000000u / KERNEL_TICK_HZ);
    Scheduler::startSchedulingOnThisCore();
}
