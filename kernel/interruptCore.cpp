/**
 * @file interruptCore.cpp
 * @brief Interrupt dispatch and panic screen.
 * @author Érick Radmann
 */

#include "threadContext.h"
#include "scheduler.h"
#include "statusLed.h"
#include "timerDriver.h"
#include "uartDriver.h"

/* scratch buffers referenced by the assembly trampoline in bootAsm.S */
extern "C" ThreadContext isrScratchCore0;
extern "C" ThreadContext isrScratchCore1;

ThreadContext isrScratchCore0;
ThreadContext isrScratchCore1;

/**
 * @brief Shows the cause of an exception and stops the core, with the LED flashing.
 * @param cause EXCCAUSE
 * @param pc instruction address
 * @param vaddr accessed address
 * @author Érick Radmann
 */
extern "C" void kernelPanic(u32 cause, u32 pc, u32 vaddr) {
    UartDriver::setMuted(false);
    UartDriver::putString("\r\n!!! PANIC cause=");
    UartDriver::putU32(cause);
    UartDriver::putString(" pc=");
    UartDriver::putU32Hex(pc);
    UartDriver::putString(" vaddr=");
    UartDriver::putU32Hex(vaddr);
    UartDriver::putStringLine("");
    StatusLed::panic();
}

/**
 * @brief Identifies the current core.
 * @return CORE_PRO or CORE_APP
 * @author Érick Radmann
 */
static inline u32 getCurrentCoreId() {
    u32 coreId;
    __asm__ volatile("rsr.prid %0; extui %0,%0,13,1" : "=r"(coreId));
    return coreId;
}

/* Called by the assembly trampoline (_level1InterruptVector) with the full
 * context of the interrupted code already saved in interruptedCtx (which
 * points to isrScratchCoreN). Here we decide what to do and, if needed,
 * replace the CONTENTS of the scratch with the next thread's context - the
 * assembly trampoline restores whatever is there at the end, so the thread
 * switch "happens" just by writing over that buffer. */
extern "C" void interruptDispatchLevel1(ThreadContext* interruptedCtx) {
    u32 coreId = getCurrentCoreId();

    /* in this kernel the scheduler timer is the only level 1 IRQ source;
       if you add more sources (UART RX by interrupt, GPIO, etc.), check
       the matching INT_ST register here to identify the origin
       before dispatching. */
    TimerDriver::acknowledgeAndRearm(coreId);
    if (coreId == CORE_PRO) {
        UartDriver::pollReceive();
        StatusLed::tick(Scheduler::currentTick());
    }

    Scheduler::onTimerTickFromIsr(interruptedCtx, coreId);
}
