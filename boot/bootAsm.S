/**
 * @file bootAsm.S
 * @brief Boot, vetores de excecao, troca de contexto e locks (Xtensa LX6, ABI CALL0).
 * @author Érick Radmann
 */

.section .iram.entry, "ax"
.align 4

.global _resetVector
.type _resetVector, @function

/**
 * @brief Primeira instrucao do kernel nos dois nucleos.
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

    movi a2, 0x3FF40000
    movi a3, 0x58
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
/* Offsets do ESP32 (xtensa/config/core-isa.h, XCHAL_*_VECOFS). PS.UM=0 neste */
/* kernel, entao excecoes e IRQs de nivel 1 chegam pelo Kernel Vector (0x300). */
/* -------------------------------------------------------------------------- */

    .section .iram.vectors, "ax"
    .align 1024

    .global _vectorsStart
    .type _vectorsStart, @object

_vectorsStart:

    .org 0x000
    j _haltTrap          /* window vectors: PS.WOE=0, nunca usados */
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
/* Level 1 interrupt handler (chamado a partir do User Exception Vector)      */
/* -------------------------------------------------------------------------- */

    .section .iram.text.boot, "ax"
    .align 4

    .type _exceptionEntry, @function

/**
 * @brief Entrada comum das excecoes; separa IRQ de nivel 1 de erro real.
 * @author Érick Radmann
 */
_exceptionEntry:
    /* a0 original esta em EXCSAVE1 */
    rsr.exccause a0
    beqi a0, 4, _level1InterruptHandler

    /* excecao real: mostra causa/PC/endereco e para */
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
 * @brief Salva o contexto, chama interruptDispatchLevel1 e restaura o contexto escolhido.
 * @author Érick Radmann
 */
_level1InterruptHandler:
    /* scratch buffer do core atual */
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

    /* INTLEVEL=3, EXCM=0: com EXCM=1 os loops de hardware que o GCC gera
       no codigo C nao voltariam ao inicio */
    movi a2, 3
    wsr.ps a2
    rsync

    mov a2, a0           /* CALL0 ABI: primeiro argumento em a2 */
    call0 interruptDispatchLevel1

    rsr.prid a0
    extui a0, a0, 13, 1
    bnez a0, 3f

    movi a0, isrScratchCore0
    j 4f

3:
    movi a0, isrScratchCore1

4:
    /* PS primeiro: EXCM=1 mascara IRQs ate o rfe */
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

    .global contextSwitchAsm
    .type contextSwitchAsm, @function

/**
 * @brief Troca cooperativa de contexto (sem uso hoje).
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
 * @brief Adquire um lock por espera ativa.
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
 * @brief Tenta adquirir um lock uma vez.
 * @param lock a2
 * @return a2: 1 se conseguiu, 0 se nao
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
 * @brief Libera um lock.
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
 * @brief Compara e troca, de forma atomica.
 * @param addr a2
 * @param expected a3
 * @param desired a4
 * @return a2: 1 se trocou, 0 se nao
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
 * @brief Bloqueia interrupcoes (INTLEVEL=15).
 * @return a2: PS anterior
 * @author Érick Radmann
 */
disableIrqReturnState:
    /* salva PS (processor state) e desabilita interrupts de nivel 1-3
       fixando INTLEVEL=15 (4 bits inferiores a 1111) */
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
 * @brief Restaura PS.
 * @param psState a2
 * @author Érick Radmann
 */
restoreIrqState:
    /* restaura PS a partir de a2 */
    wsr.ps a2
    rsync
    ret


    .align 4

    .global threadTrampolineAsm
    .type threadTrampolineAsm, @function

/**
 * @brief Chama a funcao da thread e a encerra se ela retornar.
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
