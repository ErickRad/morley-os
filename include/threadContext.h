/**
 * @file threadContext.h
 * @brief Saved thread context and assembly routines.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Registers saved on a context switch.
 *
 * EXACT layout expected by contextSwitchAsm and the ISR trampoline
 * in bootAsm.S. Any change here requires updating the assembly.
 * @author Érick Radmann
 */
struct ThreadContext {
    u32 a[16];   /* offset 0..60  -> a0..a15 */
    u32 sar;     /* offset 64 */
    u32 ps;      /* offset 68 */
    u32 pc;      /* offset 72 (EPC1) */
    u32 lbeg;    /* offset 76 */
    u32 lend;    /* offset 80 */
    u32 lcount;  /* offset 84 */
    u32 scompare1; /* offset 88 */
    u32 acclo;   /* offset 92 */
    u32 acchi;   /* offset 96 */
    u32 f[16];   /* offset 100 -> f0..f15 (FPU) */
};

static_assert(sizeof(ThreadContext) == 164, "ThreadContext deve ter 164 bytes (bootAsm.S depende disso)");

/**
 * @brief Copies a whole context.
 *
 * manual copy, used instead of 'dst = *src' for ThreadContext
 * structs: the compiler may turn a struct assignment into a
 * memcpy() call, and this runs inside the interrupt handler, where
 * a plain word-by-word loop keeps the cost predictable.
 * @param dst destination
 * @param src source
 * @author Érick Radmann
 */
static inline void copyThreadContext(ThreadContext* dst, const ThreadContext* src) {
    for (u32 i = 0; i < sizeof(ThreadContext) / sizeof(u32); i++) {
        ((u32*)dst)[i] = ((const u32*)src)[i];
    }
}

extern "C" {
    /**
     * @brief Cooperative context switch (unused today).
     *
     * implemented in bootAsm.S
     * @param saveTo where to save the current context
     * @param restoreFrom context to restore
     * @author Érick Radmann
     */
    void contextSwitchAsm(ThreadContext* saveTo, ThreadContext* restoreFrom);
    /**
     * @brief Acquires a lock by busy waiting.
     * @param lock address of the lock word
     * @author Érick Radmann
     */
    void spinlockAcquireAsm(volatile u32* lock);
    /**
     * @brief Tries to acquire a lock a single time.
     * @param lock address of the lock word
     * @return 1 if acquired, 0 if it was busy
     * @author Érick Radmann
     */
    u32  spinlockTryAcquireAsm(volatile u32* lock);
    /**
     * @brief Releases a lock.
     * @param lock address of the lock word
     * @author Érick Radmann
     */
    void spinlockReleaseAsm(volatile u32* lock);
    /**
     * @brief Atomic compare and swap (S32C1I).
     * @param addr word address
     * @param expected expected value
     * @param desired value to store
     * @return 1 if swapped, 0 if the value was different
     * @author Érick Radmann
     */
    u32  casWordAsm(volatile u32* addr, u32 expected, u32 desired);

    /**
     * @brief Calls a function built for the windowed ABI, with interrupts blocked on this core.
     * @param function address of the function
     * @param argument its first argument
     * @return value returned by the function
     * @author Érick Radmann
     */
    s32  windowedCallAsm(u32 function, u32 argument);

    /**
     * @brief Calls a function built for the windowed ABI, which can be interrupted and wait for semaphores.
     * @param function address of the function
     * @param argument its first argument
     * @return value returned by the function
     * @author Érick Radmann
     */
    s32  windowedRunAsm(u32 function, u32 argument);

    /**
     * @brief Same as windowedCallAsm, using another stack: for interrupts, which may find a thread with a small one.
     * @param function address of the function
     * @param argument its first argument
     * @param stackTop end of the stack, multiple of 16
     * @return value returned by the function
     * @author Érick Radmann
     */
    s32  windowedCallOnStackAsm(u32 function, u32 argument, u32 stackTop);

    /* ISR scratch buffers (one per core), referenced by the assembly of
       the level 1 interrupt trampoline. Defined in interruptCore.cpp */
    extern ThreadContext isrScratchCore0;
    extern ThreadContext isrScratchCore1;

    /**
     * @brief Handles the level 1 interrupt.
     *
     * called by the ISR trampoline in bootAsm.S
     * @param interruptedCtx interrupted context; replacing its contents switches threads
     * @author Érick Radmann
     */
    void interruptDispatchLevel1(ThreadContext* interruptedCtx);
}
