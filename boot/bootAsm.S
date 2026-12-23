/**
 * @file bootAsm.S
 * @brief Boot, exception vectors, context switch and locks (Xtensa LX6, CALL0 ABI).
 * @author Érick Radmann
 */

.section .iram.entry, "ax"
.align 4

.global _resetVector
.type _resetVector, @function

/**
 * @brief First kernel instruction on both cores.
 * @author Érick Radmann
 */
_resetVector:
    j _bootStart
    
    .section .iram.text.boot, "ax"
    .align 4

rtcWdtKey:
    .word 0x50D83AA1

rtcWdtProtect:
    .word 0x3FF480A4

rtcWdtFeed:
    .word 0x3FF480A0

rtcWdtConfig0:
    .word 0x3FF4808C

timgWdtProtect:
    .word 0x3FF5F064

timgWdtFeed:
    .word 0x3FF5F060

timgWdtConfig0:
    .word 0x3FF5F048

litVectorsStart:
    .word _vectorsStart

litBssStart:
    .word _bssStart

litBssEnd:
    .word _bssEnd

litBssClearedFlag:
    .word _bssClearedFlag

litCore0StackTop:
    .word _core0StackTop

litCore1StackTop:
    .word _core1StackTop


_bootStart:
    /* Disable RTC WDT */
    l32r a2, rtcWdtKey
    l32r a3, rtcWdtProtect
    memw
    s32i a2, a3, 0
    memw

    l32r a3, rtcWdtConfig0
    movi a2, 0
    memw
    s32i a2, a3, 0
    memw

    l32r a3, rtcWdtProtect
    movi a2, 0
    memw
    s32i a2, a3, 0
    memw

    /* Disable TG0 WDT */
    l32r a2, rtcWdtKey
    l32r a3, timgWdtProtect
    memw
    s32i a2, a3, 0
    memw

    l32r a3, timgWdtConfig0
    movi a2, 0
    memw
    s32i a2, a3, 0
    memw

    l32r a3, timgWdtProtect
    movi a2, 0
    memw
    s32i a2, a3, 0
    memw

    rsr.prid a3
    extui a3, a3, 13, 1
    bnez a3, _core1Entry

_core0Entry:
    l32r a1, litCore0StackTop
    j _sharedInit

_core1Entry:
    l32r a1, litCore1StackTop
    j _sharedInit


_sharedInit:
    movi a0, 0
    wsr.intenable a0
    rsync

    movi a0, 0
    wsr.ps a0
    rsync

    l32r a0, litVectorsStart
    wsr.vecbase a0
    rsync

    movi a0, 1           /* coprocessor 0: FPU on, for every thread */
    wsr.cpenable a0
    rsync

    rsr.prid a3
    extui a3, a3, 13, 1
    bnez a3, _core1Entry_Init

    /* Core 0: clear BSS and signal */
    l32r a2, litBssStart
    l32r a4, litBssEnd

_core0ClearBss:
    bgeu a2, a4, _core0ClearBssDone

    movi a5, 0
    s32i a5, a2, 0

    addi a2, a2, 4
    j _core0ClearBss

_core0ClearBssDone:
    l32r a2, litBssClearedFlag
    movi a3, 1
    memw
    s32i a3, a2, 0
    memw

    call0 kernelBootCore0

_core0Halt:
    waiti 0
    j _core0Halt

_core1Entry_Init:
    /* Core 1: wait for BSS to be cleared */
    l32r a2, litBssClearedFlag

_core1WaitBssLoop:
    l32i a3, a2, 0
    beqz a3, _core1WaitBssLoop

    call0 kernelBootCore1

_core1Halt:
    waiti 0
    j _core1Halt
    .section .bss.bootSync, "aw"
    .align 4
    .global _bssClearedFlag
    .type _bssClearedFlag, @object

_bssClearedFlag:
    .space 4


/* -------------------------------------------------------------------------- */
/* Exception vectors                                                          */
/*                                                                            */
/* ESP32 offsets (xtensa/config/core-isa.h, XCHAL_*_VECOFS). PS.UM=0 in this */
/* kernel, so exceptions and level 1 IRQs arrive at the Kernel Vector (0x300). */
/* -------------------------------------------------------------------------- */

    .section .iram.vectors, "ax"
    .align 1024

    .global _vectorsStart
    .type _vectorsStart, @object

_vectorsStart:

    /* Window overflow/underflow for 4, 8 and 12 registers, as defined by the
       windowed ABI. Only used inside windowedCallAsm: the kernel has PS.WOE=0. */
    .org 0x000
    s32e a0, a5, -16
    s32e a1, a5, -12
    s32e a2, a5, -8
    s32e a3, a5, -4
    rfwo
    .org 0x040
    l32e a0, a5, -16
    l32e a1, a5, -12
    l32e a2, a5, -8
    l32e a3, a5, -4
    rfwu
    .org 0x080
    s32e a0, a9, -16
    l32e a0, a1, -12
    s32e a1, a9, -12
    s32e a2, a9, -8
    s32e a3, a9, -4
    s32e a4, a0, -32
    s32e a5, a0, -28
    s32e a6, a0, -24
    s32e a7, a0, -20
    rfwo
    .org 0x0C0
    l32e a0, a9, -16
    l32e a1, a9, -12
    l32e a2, a9, -8
    l32e a7, a1, -12
    l32e a3, a9, -4
    l32e a4, a7, -32
    l32e a5, a7, -28
    l32e a6, a7, -24
    l32e a7, a7, -20
    rfwu
    .org 0x100
    s32e a0, a13, -16
    l32e a0, a1, -12
    s32e a1, a13, -12
    s32e a2, a13, -8
    s32e a3, a13, -4
    s32e a4, a0, -48
    s32e a5, a0, -44
    s32e a6, a0, -40
    s32e a7, a0, -36
    s32e a8, a0, -32
    s32e a9, a0, -28
    s32e a10, a0, -24
    s32e a11, a0, -20
    rfwo
    .org 0x140
    l32e a0, a13, -16
    l32e a1, a13, -12
    l32e a2, a13, -8
    l32e a11, a1, -12
    l32e a3, a13, -4
    l32e a4, a11, -48
    l32e a5, a11, -44
    l32e a6, a11, -40
    l32e a7, a11, -36
    l32e a8, a11, -32
    l32e a9, a11, -28
    l32e a10, a11, -24
    l32e a11, a11, -20
    rfwu
    .org 0x180
    j _haltTrap          /* level 2 */
    .org 0x1C0
    j _haltTrap          /* level 3 */
    .org 0x200
    j _haltTrap          /* level 4 */
    .org 0x240
    j _haltTrap          /* level 5 */
    .org 0x280
    j _haltTrap          /* debug */
    .org 0x2C0
    j _haltTrap          /* NMI */

    .org 0x300
    .global _kernelExceptionVector
    .type _kernelExceptionVector, @function
_kernelExceptionVector:
    wsr.excsave1 a0
    j _exceptionEntry

    .org 0x340
    .global _userExceptionVector
    .type _userExceptionVector, @function
_userExceptionVector:
    wsr.excsave1 a0
    j _exceptionEntry

    .org 0x3C0
    j _haltTrap          /* double exception */

_haltTrap:
    j _haltTrap

    .align 4
    _vectorsEnd = .


/* -------------------------------------------------------------------------- */
/* Level 1 interrupt handler (reached from the exception vector)      */
/* -------------------------------------------------------------------------- */

    .section .iram.text.boot, "ax"
    .align 4

    .type _exceptionEntry, @function

/**
 * @brief Common exception entry; separates level 1 IRQs from real errors.
 * @author Érick Radmann
 */
_exceptionEntry:
    /* the original a0 is in EXCSAVE1 */
    rsr.exccause a0
    beqi a0, 4, _level1InterruptHandler

    /* real exception: show cause/PC/address and stop */
    mov a2, a0
    rsr.epc1 a3
    rsr.excvaddr a4
    movi a0, 3
    wsr.ps a0
    rsync
    call0 kernelPanic

    .align 4
    .global _level1InterruptHandler
    .type _level1InterruptHandler, @function

/**
 * @brief Saves the context, calls interruptDispatchLevel1 and restores the chosen context.
 * @author Érick Radmann
 */
_level1InterruptHandler:
    /* scratch buffer of the current core */
    rsr.prid a0
    extui a0, a0, 13, 1
    bnez a0, 1f

    movi a0, isrScratchCore0
    j 2f

1:
    movi a0, isrScratchCore1

2:
    s32i a1, a0, 4
    s32i a2, a0, 8
    s32i a3, a0, 12
    s32i a4, a0, 16
    s32i a5, a0, 20
    s32i a6, a0, 24
    s32i a7, a0, 28
    s32i a8, a0, 32
    s32i a9, a0, 36
    s32i a10, a0, 40
    s32i a11, a0, 44
    s32i a12, a0, 48
    s32i a13, a0, 52
    s32i a14, a0, 56
    s32i a15, a0, 60

    rsr.excsave1 a2
    s32i a2, a0, 0
    rsr.sar a2
    s32i a2, a0, 64
    rsr.ps a2
    s32i a2, a0, 68
    rsr.epc1 a2
    s32i a2, a0, 72
    rsr.lbeg a2
    s32i a2, a0, 76
    rsr.lend a2
    s32i a2, a0, 80
    rsr.lcount a2
    s32i a2, a0, 84
    rsr.scompare1 a2
    s32i a2, a0, 88
    rsr.acclo a2
    s32i a2, a0, 92
    rsr.acchi a2
    s32i a2, a0, 96
    ssi f0, a0, 100
    ssi f1, a0, 104
    ssi f2, a0, 108
    ssi f3, a0, 112
    ssi f4, a0, 116
    ssi f5, a0, 120
    ssi f6, a0, 124
    ssi f7, a0, 128
    ssi f8, a0, 132
    ssi f9, a0, 136
    ssi f10, a0, 140
    ssi f11, a0, 144
    ssi f12, a0, 148
    ssi f13, a0, 152
    ssi f14, a0, 156
    ssi f15, a0, 160

    /* a task inside the radio library (PS.WOE=1) also has registers in the
       other windows: touching each one makes the overflow vectors above put
       it on the stack of the task, and rotw comes back to where it started.
       a0-a3 always belong to the current window, so they can be used here */
    l32i a2, a0, 68
    extui a2, a2, 18, 1
    beqz a2, 5f
    movi a2, 1
    slli a2, a2, 18
    addi a2, a2, 3       /* WOE=1, INTLEVEL=3, EXCM=0 */
    wsr.ps a2
    rsync
    and a12, a12, a12
    rotw 3
    and a12, a12, a12
    rotw 3
    and a12, a12, a12
    rotw 3
    and a12, a12, a12
    rotw 3
    and a12, a12, a12
    rotw 4
5:
    /* INTLEVEL=3, EXCM=0: with EXCM=1 the hardware loops GCC generates
       in the C code would not jump back to their start */
    movi a2, 3
    wsr.ps a2
    rsync

    mov a2, a0           /* CALL0 ABI: first argument in a2 */
    addi a1, a1, -32     /* the 16 bytes below the stack pointer hold registers of the windowed code */
    call0 interruptDispatchLevel1

    rsr.prid a0
    extui a0, a0, 13, 1
    bnez a0, 3f

    movi a0, isrScratchCore0
    j 4f

3:
    movi a0, isrScratchCore1

4:
    /* PS first: EXCM=1 masks IRQs until the rfe */
    l32i a2, a0, 68
    wsr.ps a2
    rsync

    l32i a2, a0, 64
    wsr.sar a2
    l32i a2, a0, 72
    wsr.epc1 a2
    l32i a2, a0, 76
    wsr.lbeg a2
    l32i a2, a0, 80
    wsr.lend a2
    l32i a2, a0, 84
    wsr.lcount a2
    l32i a2, a0, 88
    wsr.scompare1 a2
    l32i a2, a0, 92
    wsr.acclo a2
    l32i a2, a0, 96
    wsr.acchi a2
    lsi f0, a0, 100
    lsi f1, a0, 104
    lsi f2, a0, 108
    lsi f3, a0, 112
    lsi f4, a0, 116
    lsi f5, a0, 120
    lsi f6, a0, 124
    lsi f7, a0, 128
    lsi f8, a0, 132
    lsi f9, a0, 136
    lsi f10, a0, 140
    lsi f11, a0, 144
    lsi f12, a0, 148
    lsi f13, a0, 152
    lsi f14, a0, 156
    lsi f15, a0, 160
    isync

    l32i a1, a0, 4
    l32i a3, a0, 12
    l32i a4, a0, 16
    l32i a5, a0, 20
    l32i a6, a0, 24
    l32i a7, a0, 28
    l32i a8, a0, 32
    l32i a9, a0, 36
    l32i a10, a0, 40
    l32i a11, a0, 44
    l32i a12, a0, 48
    l32i a13, a0, 52
    l32i a14, a0, 56
    l32i a15, a0, 60

    l32i a2, a0, 8
    l32i a0, a0, 0

    rfe


/* -------------------------------------------------------------------------- */
/* Context switching                                                          */
/* -------------------------------------------------------------------------- */

    .align 4

    .global windowedCallAsm
    .type windowedCallAsm, @function

/**
 * @brief Calls a function built for the windowed ABI, with interrupts blocked on this core.
 * @param function a2
 * @param argument a3
 * @return a2: value returned by the function
 * @author Érick Radmann
 */
windowedCallAsm:
    movi a4, 5
    j _windowedCall

    .align 4
    .global windowedRunAsm
    .type windowedRunAsm, @function

/**
 * @brief Calls a function built for the windowed ABI, which can be interrupted and wait for semaphores.
 * @param function a2
 * @param argument a3
 * @return a2: value returned by the function
 * @author Érick Radmann
 */
windowedRunAsm:
    movi a4, 0

_windowedCall:           /* a4 = INTLEVEL during the function */
    addi a1, a1, -64
    s32i a0, a1, 32
    s32i a12, a1, 36
    s32i a13, a1, 40
    s32i a14, a1, 44
    s32i a15, a1, 48

    rsil a7, 5
    addi a8, a1, 32      /* a4-a7 of this frame may be spilled at a1+0..15 */
    addi a9, a1, -12     /* where the overflow vector looks for our caller's stack */
    s32i a8, a9, 0

    rsr.windowbase a8    /* only the current window is live */
    ssl a8
    movi a9, 1
    sll a9, a9
    wsr.windowstart a9
    rsync
    movi a8, 0x40020     /* PS: WOE=1, UM=1 */
    or a8, a8, a4
    wsr.ps a8
    rsync

    mov a10, a3
    callx8 a2

    wsr.ps a7
    rsync
    mov a2, a10
    l32i a0, a1, 32
    l32i a12, a1, 36
    l32i a13, a1, 40
    l32i a14, a1, 44
    l32i a15, a1, 48
    addi a1, a1, 64
    ret

    .align 4
    .global windowedCallOnStackAsm
    .type windowedCallOnStackAsm, @function

/**
 * @brief Same as windowedCallAsm, using another stack: for interrupts, which may find a thread with a small one.
 * @param function a2
 * @param argument a3
 * @param stackTop a4, multiple of 16
 * @return a2: value returned by the function
 * @author Érick Radmann
 */
windowedCallOnStackAsm:
    addi a4, a4, -32
    s32i a0, a4, 0
    s32i a1, a4, 4
    mov a1, a4
    call0 windowedCallAsm
    l32i a0, a1, 0
    l32i a1, a1, 4
    ret

    .align 4

    .global contextSwitchAsm
    .type contextSwitchAsm, @function

/**
 * @brief Cooperative context switch (unused today).
 * @param saveTo a2
 * @param restoreFrom a3
 * @author Érick Radmann
 */
contextSwitchAsm:
    /*
     * CALL0 ABI:
     * a2 = saveTo
     * a3 = restoreFrom
     */
    mov a5, a2
    mov a6, a3

    s32i a0,  a5, 0
    s32i a1,  a5, 4
    s32i a2,  a5, 8
    s32i a3,  a5, 12
    s32i a4,  a5, 16
    s32i a5,  a5, 20
    s32i a6,  a5, 24
    s32i a7,  a5, 28
    s32i a8,  a5, 32
    s32i a9,  a5, 36
    s32i a10, a5, 40
    s32i a11, a5, 44
    s32i a12, a5, 48
    s32i a13, a5, 52
    s32i a14, a5, 56
    s32i a15, a5, 60

    rsr.sar a4
    s32i a4, a5, 64

    rsr.ps a4
    s32i a4, a5, 68


    l32i a4, a6, 68
    wsr.ps a4

    l32i a4, a6, 64
    wsr.sar a4
    rsync

    l32i a0,  a6, 0
    l32i a1,  a6, 4
    l32i a2,  a6, 8
    l32i a3,  a6, 12
    l32i a7,  a6, 28
    l32i a8,  a6, 32
    l32i a9,  a6, 36
    l32i a10, a6, 40
    l32i a11, a6, 44
    l32i a12, a6, 48
    l32i a13, a6, 52
    l32i a14, a6, 56
    l32i a15, a6, 60
    l32i a4,  a6, 16
    l32i a5,  a6, 20
    l32i a6,  a6, 24

    ret


/* -------------------------------------------------------------------------- */
/* Spinlocks                                                                  */
/* -------------------------------------------------------------------------- */

    .align 4

    .global spinlockAcquireAsm
    .type spinlockAcquireAsm, @function

/**
 * @brief Acquires a lock by busy waiting.
 * @param lock a2
 * @author Érick Radmann
 */
spinlockAcquireAsm:
_spinRetry:
    movi a4, 0
    wsr.scompare1 a4

    movi a3, 1
    s32c1i a3, a2, 0

    bnez a3, _spinRetry
    ret


    .align 4

    .global spinlockTryAcquireAsm
    .type spinlockTryAcquireAsm, @function

/**
 * @brief Tries to acquire a lock once.
 * @param lock a2
 * @return a2: 1 if acquired, 0 if not
 * @author Érick Radmann
 */
spinlockTryAcquireAsm:
    movi a4, 0
    wsr.scompare1 a4

    movi a3, 1
    s32c1i a3, a2, 0

    movi a2, 1
    bnez a3, _tryFailed

    ret

_tryFailed:
    movi a2, 0
    ret


    .align 4

    .global spinlockReleaseAsm
    .type spinlockReleaseAsm, @function

/**
 * @brief Releases a lock.
 * @param lock a2
 * @author Érick Radmann
 */
spinlockReleaseAsm:
    movi a3, 0
    memw
    s32i a3, a2, 0
    ret


/* -------------------------------------------------------------------------- */
/* Compare and swap                                                           */
/* -------------------------------------------------------------------------- */

    .align 4

    .global casWordAsm
    .type casWordAsm, @function

/**
 * @brief Atomic compare and swap.
 * @param addr a2
 * @param expected a3
 * @param desired a4
 * @return a2: 1 if swapped, 0 if not
 * @author Érick Radmann
 */
casWordAsm:
    wsr.scompare1 a3
    s32c1i a4, a2, 0

    beq a4, a3, _casSuccess

    movi a2, 0
    ret

_casSuccess:
    movi a2, 1
    ret

    .align 4

/* -------------------------------------------------------------------------- */
/* IRQ state save/restore for IrqSafeLockGuard                                */
/* -------------------------------------------------------------------------- */

    .align 4

    .global disableIrqReturnState
    .type disableIrqReturnState, @function

/**
 * @brief Blocks interrupts (INTLEVEL=15).
 * @return a2: previous PS
 * @author Érick Radmann
 */
disableIrqReturnState:
    /* saves PS (processor state) and disables interrupts
       by setting INTLEVEL=15 (low 4 bits to 1111) */
    rsr.ps a2
    movi a3, 0xFFFFFFF0
    and a3, a2, a3
    movi a4, 15
    or a3, a3, a4
    wsr.ps a3
    rsync
    ret


    .align 4

    .global restoreIrqState
    .type restoreIrqState, @function

/**
 * @brief Restores PS.
 * @param psState a2
 * @author Érick Radmann
 */
restoreIrqState:
    /* restores PS from a2 */
    wsr.ps a2
    rsync
    ret


    .align 4

    .global threadTrampolineAsm
    .type threadTrampolineAsm, @function

/**
 * @brief Calls the thread function and ends the thread if it returns.
 * @param entry a2
 * @param arg a3
 * @author Érick Radmann
 */
threadTrampolineAsm:
    mov a10, a2
    mov a11, a3

    mov a2, a11
    callx0 a10

    call0 threadExitTrampolineC

_threadExitLoop:
    waiti 0
    j _threadExitLoop
