/**
 * @file spinlock.h
 * @brief Locks de espera ativa, seguros entre os dois nucleos.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"
#include "threadContext.h"

/**
 * @brief Bloqueia interrupcoes no nucleo atual.
 * @return valor anterior de PS, para restoreIrqState
 * @author Érick Radmann
 */
extern "C" u32 disableIrqReturnState();
/**
 * @brief Restaura o estado de interrupcoes.
 * @param psState valor devolvido por disableIrqReturnState
 * @author Érick Radmann
 */
extern "C" void restoreIrqState(u32 psState);

/**
 * @brief Lock simples por espera ativa.
 *
 * Spinlock simples baseado em S32C1I. Usar para secoes muito curtas
 * (poucas instrucoes) onde a ordem de quem pega o lock nao importa.
 * NAO usar para filas do scheduler (pode causar starvation sob alta
 * contencao) - para isso usar TicketLock abaixo.
 * @author Érick Radmann
 */
class Spinlock {
public:
    /**
     * @brief Cria o lock livre.
     * @author Érick Radmann
     */
    Spinlock() : lockWord(0) {}

    /**
     * @brief Adquire o lock, esperando ate ficar livre.
     * @author Érick Radmann
     */
    void acquire() {
        spinlockAcquireAsm(&lockWord);
    }

    /**
     * @brief Tenta adquirir uma vez.
     * @return true se conseguiu
     * @author Érick Radmann
     */
    bool tryAcquire() {
        return spinlockTryAcquireAsm(&lockWord) != 0;
    }

    /**
     * @brief Libera o lock.
     * @author Érick Radmann
     */
    void release() {
        spinlockReleaseAsm(&lockWord);
    }

private:
    volatile u32 lockWord;
};

/**
 * @brief Guarda RAII para Spinlock.
 *
 * Guarda RAII para Spinlock
 * @author Érick Radmann
 */
class SpinlockGuard {
public:
    /**
     * @brief Adquire o lock.
     * @param lockRef lock a adquirir
     * @author Érick Radmann
     */
    explicit SpinlockGuard(Spinlock& lockRef) : lock(lockRef) {
        lock.acquire();
    }
    /**
     * @brief Libera o lock.
     * @author Érick Radmann
     */
    ~SpinlockGuard() {
        lock.release();
    }
    SpinlockGuard(const SpinlockGuard&) = delete;
    SpinlockGuard& operator=(const SpinlockGuard&) = delete;

private:
    Spinlock& lock;
};

/**
 * @brief Guarda RAII que tambem bloqueia interrupcoes.
 *
 * Guard com desabilitar/restaurar interrupts para proteger secoes
 * criticas contra IRQ. Mais pesado que SpinlockGuard mas necessario
 * quando o lock pode ser acessado de contextos ISR.
 * @author Érick Radmann
 */
class IrqSafeLockGuard {
public:
    /**
     * @brief Bloqueia interrupcoes e adquire o lock.
     * @param lockRef lock a adquirir
     * @author Érick Radmann
     */
    explicit IrqSafeLockGuard(Spinlock& lockRef) : lock(lockRef) {
        savedPsState = disableIrqReturnState();
        lock.acquire();
    }
    /**
     * @brief Libera o lock e restaura as interrupcoes.
     * @author Érick Radmann
     */
    ~IrqSafeLockGuard() {
        lock.release();
        restoreIrqState(savedPsState);
    }
    IrqSafeLockGuard(const IrqSafeLockGuard&) = delete;
    IrqSafeLockGuard& operator=(const IrqSafeLockGuard&) = delete;

private:
    Spinlock& lock;
    u32 savedPsState;
};

/**
 * @brief Lock justo (FIFO) por tickets.
 *
 * Ticket lock: garante ordem FIFO de aquisicao entre os cores/threads
 * que disputam o lock, eliminando starvation estrutural do spinlock
 * simples (onde um core "azarado" pode perder a corrida indefinidamente
 * contra outro que fica re-tentando com mais frequencia). Cada solicitante
 * tira um numero (ticket) e espera sua vez (nowServing == meuTicket).
 * @author Érick Radmann
 */
class TicketLock {
public:
    /**
     * @brief Cria o lock livre.
     * @author Érick Radmann
     */
    TicketLock() : nextTicket(0), nowServing(0) {}

    /**
     * @brief Retira um ticket e espera a vez.
     * @author Érick Radmann
     */
    void acquire() {
        u32 myTicket = atomicFetchAddTicket();
        while (nowServing != myTicket) {
            /* espera ativa; em kernel real cederia a CPU aqui via yield */
        }
    }

    /**
     * @brief Passa a vez ao proximo ticket.
     * @author Érick Radmann
     */
    void release() {
        nowServing = nowServing + 1;
    }

private:
    /**
     * @brief Retira o proximo ticket.
     * @return numero do ticket
     * @author Érick Radmann
     */
    u32 atomicFetchAddTicket() {
        /* incremento atomico via loop de CAS (S32C1I) para ser SMP-safe
           entre os dois cores fisicos */
        u32 oldVal;
        u32 newVal;
        do {
            oldVal = nextTicket;
            newVal = oldVal + 1;
        } while (!compareAndSwap(&nextTicket, oldVal, newVal));
        return oldVal;
    }

    /**
     * @brief Troca atomica de uma palavra.
     * @param addr endereco da palavra
     * @param expected valor esperado
     * @param desired valor a gravar
     * @return true se trocou
     * @author Érick Radmann
     */
    static bool compareAndSwap(volatile u32* addr, u32 expected, u32 desired) {
        return casWordAsm(addr, expected, desired) != 0;
    }

    volatile u32 nextTicket;
    volatile u32 nowServing;
};
