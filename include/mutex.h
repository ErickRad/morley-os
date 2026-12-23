/**
 * @file mutex.h
 * @brief Mutex justo (FIFO) por tickets.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"
#include "spinlock.h"

/**
 * @brief Mutex por tickets.
 *
 * Mutex baseado em TicketLock para garantir anti-starvation
 * - Threads adquirem um "ticket" (número sequencial)
 * - Aguardam sua vez de forma justa (FIFO)
 * - Ideal para contentions mais altas, sem busy-wait tão agressivo
 * @author Érick Radmann
 */
class Mutex {
public:
    /**
     * @brief Cria o mutex livre.
     * @author Érick Radmann
     */
    Mutex() : nextTicket(0), nowServing(0), ownerThreadId(0) {}

    /**
     * @brief Adquire o mutex, esperando a vez.
     *
     * Adquire o mutex - espera sua vez se outro thread possui
     * @param threadId id da thread
     * @author Érick Radmann
     */
    void acquire(u32 threadId = 0) {
        u32 myTicket = atomicFetchAddTicket();
        while (nowServing != myTicket) {
            __asm__ volatile("nop");
        }
        ownerThreadId = threadId;
    }

    /**
     * @brief Tenta adquirir sem esperar.
     *
     * Tenta adquirir sem bloquear - retorna true se sucesso
     * @param threadId id da thread
     * @return true se conseguiu
     * @author Érick Radmann
     */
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

    /**
     * @brief Libera o mutex para o proximo ticket.
     *
     * Libera o mutex - incrementa o número de atendimento
     * @author Érick Radmann
     */
    void release() {
        ownerThreadId = 0;
        nowServing = nowServing + 1;
    }

    /**
     * @brief Informa se o mutex esta ocupado.
     *
     * Retorna true se o mutex está disponível
     * @return true se ha dono ou fila
     * @author Érick Radmann
     */
    bool isLocked() const {
        return nextTicket != nowServing;
    }

private:
    /**
     * @brief Retira o proximo ticket.
     *
     * Incremento atômico do próximo ticket via CAS
     * @return numero do ticket
     * @author Érick Radmann
     */
    u32 atomicFetchAddTicket() {
        u32 oldVal;
        u32 newVal;
        do {
            oldVal = nextTicket;
            newVal = oldVal + 1;
        } while (!compareAndSwapTicket(&nextTicket, oldVal, newVal));
        return oldVal;
    }

    /**
     * @brief Troca atomica de um ticket.
     * @param addr endereco da palavra
     * @param expected valor esperado
     * @param desired valor a gravar
     * @return true se o valor era o esperado
     * @author Érick Radmann
     */
    static bool compareAndSwapTicket(volatile u32* addr, u32 expected, u32 desired) {
        return casWordAsm(addr, expected, desired) != 0;
    }

    volatile u32 nextTicket;     /* Próximo ticket a ser distribuído */
    volatile u32 nowServing;     /* Ticket sendo atendido */
    volatile u32 ownerThreadId;  /* ID da thread que possui o mutex */
};

/**
 * @brief Guarda RAII: adquire no construtor e libera no destrutor.
 *
 * Guard RAII para Mutex - garante liberação mesmo com exceção
 * @author Érick Radmann
 */
class MutexGuard {
public:
    /**
     * @brief Adquire o mutex.
     * @param mutexRef mutex a adquirir
     * @param threadId id da thread
     * @author Érick Radmann
     */
    explicit MutexGuard(Mutex& mutexRef, u32 threadId = 0) 
        : mutex(mutexRef), acquired(false) {
        mutex.acquire(threadId);
        acquired = true;
    }

    /**
     * @brief Libera o mutex, se ainda for o dono.
     * @author Érick Radmann
     */
    ~MutexGuard() {
        if (acquired) {
            mutex.release();
        }
    }

    /* Desabilita cópia */
    MutexGuard(const MutexGuard&) = delete;
    MutexGuard& operator=(const MutexGuard&) = delete;

    /**
     * @brief Transfere a posse para outra guarda.
     *
     * Move permitido
     * @param other guarda de origem, que deixa de liberar o mutex
     * @author Érick Radmann
     */
    MutexGuard(MutexGuard&& other) noexcept : mutex(other.mutex), acquired(other.acquired) {
        other.acquired = false;
    }

private:
    Mutex& mutex;
    bool acquired;
};
