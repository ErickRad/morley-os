/**
 * @file interruptCore.cpp
 * @brief Interrupt dispatch and panic screen.
 * @author Érick Radmann
 */

#include "interrupts.h"
#include "hwRegs.h"
#include "threadContext.h"
#include "scheduler.h"
#include "statusLed.h"
#include "spinlock.h"
#include "timerDriver.h"
#include "uartDriver.h"

/* scratch buffers referenced by the assembly trampoline in bootAsm.S */
extern "C" ThreadContext isrScratchCore0;
extern "C" ThreadContext isrScratchCore1;

ThreadContext isrScratchCore0;
ThreadContext isrScratchCore1;

#define INTERRUPT_SOURCES       69u
#define LINE_WITHOUT_PERIPHERAL 6u /* belongs to a timer inside the processor */

static struct {
    InterruptHandler function;
    void* arg;
} handlers[32];
static volatile u32 raised[NUM_CORES]; /* lines asked for by raise() */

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

void Interrupts::init() {
    for (u32 source = 0; source < INTERRUPT_SOURCES; source++) {
        writeReg32(DPORT_PRO_MAC_INTR_MAP_REG + 4 * source, LINE_WITHOUT_PERIPHERAL);
        writeReg32(DPORT_APP_MAC_INTR_MAP_REG + 4 * source, LINE_WITHOUT_PERIPHERAL);
    }
}

void Interrupts::enable(u32 line) {
    u32 state = disableIrqReturnState();
    u32 enabled;
    __asm__ volatile("rsr.intenable %0" : "=r"(enabled));
    __asm__ volatile("wsr.intenable %0; rsync" :: "r"(enabled | 1u << line));
    restoreIrqState(state);
}

void Interrupts::disable(u32 line) {
    u32 state = disableIrqReturnState();
    u32 enabled;
    __asm__ volatile("rsr.intenable %0" : "=r"(enabled));
    __asm__ volatile("wsr.intenable %0; rsync" :: "r"(enabled & ~(1u << line)));
    restoreIrqState(state);
}

void Interrupts::attach(u32 line, InterruptHandler handler, void* arg) {
    handlers[line].arg = arg;
    handlers[line].function = handler;
}

void Interrupts::raise(u32 line) {
    u32 state = disableIrqReturnState();
    u32 coreId = getCurrentCoreId();
    raised[coreId] = raised[coreId] | 1u << line;
    __asm__ volatile("wsr.intset %0; rsync" :: "r"(1u << CPU_INTERRUPT_LINE_SOFTWARE));
    restoreIrqState(state);
}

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

u32 __stack_chk_guard;

/**
 * @brief Called by a function that finds that value changed: some buffer of it was overrun.
 * @author Érick Radmann
 */
extern "C" void __stack_chk_fail() {
    disableIrqReturnState();
    UartDriver::setMuted(false);
    UartDriver::putString("\r\nbuffer overrun");
    kernelPanic(0, (u32)__builtin_return_address(0), 0);
}

/* Called by the assembly trampoline (_level1InterruptVector) with the full
 * context of the interrupted code already saved in interruptedCtx (which
 * points to isrScratchCoreN). Here we decide what to do and, if needed,
 * replace the CONTENTS of the scratch with the next thread's context - the
 * assembly trampoline restores whatever is there at the end, so the thread
 * switch "happens" just by writing over that buffer. */
extern "C" void interruptDispatchLevel1(ThreadContext* interruptedCtx) {
    u32 coreId = getCurrentCoreId();

    u32 pending, enabled;
    __asm__ volatile("rsr.interrupt %0; rsr.intenable %1" : "=r"(pending), "=r"(enabled));
    pending &= enabled;

    if ((pending & 1u << CPU_INTERRUPT_LINE_TIMER_TICK) != 0) {
        TimerDriver::acknowledgeAndRearm(coreId);
        if (coreId == CORE_PRO) {
            UartDriver::pollReceive();
            StatusLed::tick(Scheduler::currentTick());
        }
        Scheduler::onTimerTickFromIsr(coreId);
    }
    if ((pending & 1u << CPU_INTERRUPT_LINE_OTHER_CORE) != 0) {
        writeReg32(coreId == CORE_PRO ? DPORT_CPU_INTR_FROM_CPU_0_REG : DPORT_CPU_INTR_FROM_CPU_1_REG, 0);
    }
    if ((pending & 1u << CPU_INTERRUPT_LINE_SOFTWARE) != 0) {
        __asm__ volatile("wsr.intclear %0; rsync" :: "r"(1u << CPU_INTERRUPT_LINE_SOFTWARE));
    }
    pending &= ~(1u << CPU_INTERRUPT_LINE_TIMER_TICK | 1u << CPU_INTERRUPT_LINE_OTHER_CORE | 1u << CPU_INTERRUPT_LINE_SOFTWARE);
    /* no other interrupt can come between these two lines: they all have the level being served */
    pending |= raised[coreId];
    raised[coreId] = 0;
    for (u32 line = 0; pending != 0; line++, pending >>= 1) {
        if ((pending & 1) == 0) continue;
        if (handlers[line].function != nullptr) handlers[line].function(handlers[line].arg);
        else Interrupts::disable(line); /* nobody can make it stop asking */
    }

    Scheduler::switchFromIsr(interruptedCtx, coreId);
}
