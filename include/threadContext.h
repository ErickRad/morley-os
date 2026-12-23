/**
 * @file threadContext.h
 * @brief Contexto salvo de uma thread e rotinas em assembly.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Registradores salvos na troca de contexto.
 *
 * Layout EXATO esperado por contextSwitchAsm e pelo trampolim de ISR
 * em bootAsm.S. Qualquer mudanca aqui exige atualizar o assembly.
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
};

static_assert(sizeof(ThreadContext) == 100, "ThreadContext deve ter 100 bytes (bootAsm.S depende disso)");

/**
 * @brief Copia um contexto inteiro.
 *
 * copia manual (sem depender de memcpy/libc, que nao existe neste
 * ambiente freestanding) - usada no lugar de 'dst = *src' para structs
 * ThreadContext, ja que a atribuicao de struct pelo compilador pode ser
 * expandida para uma chamada de memcpy() que nao temos como linkar.
 * @param dst destino
 * @param src origem
 * @author Érick Radmann
 */
static inline void copyThreadContext(ThreadContext* dst, const ThreadContext* src) {
    for (u32 i = 0; i < sizeof(ThreadContext) / sizeof(u32); i++) {
        ((u32*)dst)[i] = ((const u32*)src)[i];
    }
}

extern "C" {
    /**
     * @brief Troca cooperativa de contexto (sem uso hoje).
     *
     * implementadas em bootAsm.S
     * @param saveTo onde salvar o contexto atual
     * @param restoreFrom contexto a restaurar
     * @author Érick Radmann
     */
    void contextSwitchAsm(ThreadContext* saveTo, ThreadContext* restoreFrom);
    /**
     * @brief Adquire um lock por espera ativa.
     * @param lock endereco da palavra do lock
     * @author Érick Radmann
     */
    void spinlockAcquireAsm(volatile u32* lock);
    /**
     * @brief Tenta adquirir um lock uma unica vez.
     * @param lock endereco da palavra do lock
     * @return 1 se conseguiu, 0 se estava ocupado
     * @author Érick Radmann
     */
    u32  spinlockTryAcquireAsm(volatile u32* lock);
    /**
     * @brief Libera um lock.
     * @param lock endereco da palavra do lock
     * @author Érick Radmann
     */
    void spinlockReleaseAsm(volatile u32* lock);
    /**
     * @brief Compara e troca, de forma atomica (S32C1I).
     * @param addr endereco da palavra
     * @param expected valor esperado
     * @param desired valor a gravar
     * @return 1 se trocou, 0 se o valor era outro
     * @author Érick Radmann
     */
    u32  casWordAsm(volatile u32* addr, u32 expected, u32 desired);

    /* scratch buffers de ISR (um por core), referenciados pelo assembly
       do trampolim de interrupcao nivel 1. Definidos em interruptCore.cpp */
    extern ThreadContext isrScratchCore0;
    extern ThreadContext isrScratchCore1;

    /**
     * @brief Trata a interrupcao de nivel 1.
     *
     * chamado pelo trampolim de ISR em bootAsm.S
     * @param interruptedCtx contexto interrompido; trocar o conteudo troca de thread
     * @author Érick Radmann
     */
    void interruptDispatchLevel1(ThreadContext* interruptedCtx);
}
