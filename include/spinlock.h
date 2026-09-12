#pragma once

#include "kernelTypes.h"
#include "threadContext.h"

extern "C" u32 disableIrqReturnState();
extern "C" void restoreIrqState(u32 psState);

/* Spinlock simples baseado em S32C1I. Usar para secoes muito curtas
 * (poucas instrucoes) onde a ordem de quem pega o lock nao importa.
 * NAO usar para filas do scheduler (pode causar starvation sob alta
 * contencao) - para isso usar TicketLock abaixo. */
class Spinlock {
public:
    Spinlock() : lockWord(0) {}

    void acquire() {
        spinlockAcquireAsm(&lockWord);
    }

    bool tryAcquire() {
        return spinlockTryAcquireAsm(&lockWord) != 0;
    }

    void release() {
        spinlockReleaseAsm(&lockWord);
    }

private:
    volatile u32 lockWord;
};

/* Guarda RAII para Spinlock */
class SpinlockGuard {
public:
    explicit SpinlockGuard(Spinlock& lockRef) : lock(lockRef) {
        lock.acquire();
    }
    ~SpinlockGuard() {
        lock.release();
    }
    SpinlockGuard(const SpinlockGuard&) = delete;
    SpinlockGuard& operator=(const SpinlockGuard&) = delete;

private:
    Spinlock& lock;
};

/* Guard com desabilitar/restaurar interrupts para proteger secoes
 * criticas contra IRQ. Mais pesado que SpinlockGuard mas necessario
 * quando o lock pode ser acessado de contextos ISR. */
class IrqSafeLockGuard {
public:
    explicit IrqSafeLockGuard(Spinlock& lockRef) : lock(lockRef) {
        savedPsState = disableIrqReturnState();
        lock.acquire();
    }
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

/* Ticket lock: garante ordem FIFO de aquisicao entre os cores/threads
 * que disputam o lock, eliminando starvation estrutural do spinlock
 * simples (onde um core "azarado" pode perder a corrida indefinidamente
 * contra outro que fica re-tentando com mais frequencia). Cada solicitante
 * tira um numero (ticket) e espera sua vez (nowServing == meuTicket). */
class TicketLock {
public:
    TicketLock() : nextTicket(0), nowServing(0) {}

    void acquire() {
        u32 myTicket = atomicFetchAddTicket();
        while (nowServing != myTicket) {
            /* espera ativa; em kernel real cederia a CPU aqui via yield */
        }
    }

    void release() {
        nowServing = nowServing + 1;
    }

private:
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

    static bool compareAndSwap(volatile u32* addr, u32 expected, u32 desired) {
        return casWordAsm(addr, expected, desired) != 0;
    }

    volatile u32 nextTicket;
    volatile u32 nowServing;
};
