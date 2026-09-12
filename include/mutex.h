#pragma once

#include "kernelTypes.h"
#include "spinlock.h"

/* Mutex baseado em TicketLock para garantir anti-starvation
   - Threads adquirem um "ticket" (número sequencial)
   - Aguardam sua vez de forma justa (FIFO)
   - Ideal para contentions mais altas, sem busy-wait tão agressivo */
class Mutex {
public:
    Mutex() : nextTicket(0), nowServing(0), ownerThreadId(0) {}

    /* Adquire o mutex - espera sua vez se outro thread possui */
    void acquire(u32 threadId = 0) {
        u32 myTicket = atomicFetchAddTicket();
        while (nowServing != myTicket) {
            __asm__ volatile("nop");
        }
        ownerThreadId = threadId;
    }

    /* Tenta adquirir sem bloquear - retorna true se sucesso */
    bool tryAcquire(u32 threadId = 0) {
        if (nextTicket == nowServing) {
            u32 expected = nextTicket;
            u32 desired = nextTicket + 1;
            if (compareAndSwapTicket(&nextTicket, expected, desired)) {
                ownerThreadId = threadId;
                return true;
            }
        }
        return false;
    }

    /* Libera o mutex - incrementa o número de atendimento */
    void release() {
        ownerThreadId = 0;
        nowServing = nowServing + 1;
    }

    /* Retorna true se o mutex está disponível */
    bool isLocked() const {
        return nextTicket != nowServing;
    }

private:
    /* Incremento atômico do próximo ticket via CAS */
    u32 atomicFetchAddTicket() {
        u32 oldVal;
        u32 newVal;
        do {
            oldVal = nextTicket;
            newVal = oldVal + 1;
        } while (!compareAndSwapTicket(&nextTicket, oldVal, newVal));
        return oldVal;
    }

    static bool compareAndSwapTicket(volatile u32* addr, u32 expected, u32 desired) {
        return casWordAsm(addr, expected, desired) != 0;
    }

    volatile u32 nextTicket;     /* Próximo ticket a ser distribuído */
    volatile u32 nowServing;     /* Ticket sendo atendido */
    volatile u32 ownerThreadId;  /* ID da thread que possui o mutex */
};

/* Guard RAII para Mutex - garante liberação mesmo com exceção */
class MutexGuard {
public:
    explicit MutexGuard(Mutex& mutexRef, u32 threadId = 0) 
        : mutex(mutexRef), acquired(false) {
        mutex.acquire(threadId);
        acquired = true;
    }

    ~MutexGuard() {
        if (acquired) {
            mutex.release();
        }
    }

    /* Desabilita cópia */
    MutexGuard(const MutexGuard&) = delete;
    MutexGuard& operator=(const MutexGuard&) = delete;

    /* Move permitido */
    MutexGuard(MutexGuard&& other) noexcept : mutex(other.mutex), acquired(other.acquired) {
        other.acquired = false;
    }

private:
    Mutex& mutex;
    bool acquired;
};
