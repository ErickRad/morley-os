#pragma once

#include "kernelTypes.h"

/* Layout EXATO esperado por contextSwitchAsm e pelo trampolim de ISR
 * em bootAsm.S. Qualquer mudanca aqui exige atualizar o assembly. */
struct ThreadContext {
    u32 a[16];   /* offset 0..60  -> a0..a15 */
    u32 sar;     /* offset 64 */
    u32 ps;      /* offset 68 */
};

static_assert(sizeof(ThreadContext) == 72, "ThreadContext deve ter 72 bytes (bootAsm.S depende disso)");

/* copia manual (sem depender de memcpy/libc, que nao existe neste
   ambiente freestanding) - usada no lugar de 'dst = *src' para structs
   ThreadContext, ja que a atribuicao de struct pelo compilador pode ser
   expandida para uma chamada de memcpy() que nao temos como linkar. */
static inline void copyThreadContext(ThreadContext* dst, const ThreadContext* src) {
    for (u32 i = 0; i < 16; i++) {
        dst->a[i] = src->a[i];
    }
    dst->sar = src->sar;
    dst->ps = src->ps;
}

extern "C" {
    /* implementadas em bootAsm.S */
    void contextSwitchAsm(ThreadContext* saveTo, ThreadContext* restoreFrom);
    void spinlockAcquireAsm(volatile u32* lock);
    u32  spinlockTryAcquireAsm(volatile u32* lock);
    void spinlockReleaseAsm(volatile u32* lock);
    u32  casWordAsm(volatile u32* addr, u32 expected, u32 desired);

    /* scratch buffers de ISR (um por core), referenciados pelo assembly
       do trampolim de interrupcao nivel 1. Definidos em interruptCore.cpp */
    extern ThreadContext isrScratchCore0;
    extern ThreadContext isrScratchCore1;

    /* chamado pelo trampolim de ISR em bootAsm.S */
    void interruptDispatchLevel1(ThreadContext* interruptedCtx);
}
