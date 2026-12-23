/**
 * @file mutex.h
 * @brief Fair (FIFO) ticket mutex.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"
#include "spinlock.h"

/**
 * @brief Ticket mutex.
 *
 * Based on a ticket lock, so no thread starves
 * - Threads take a "ticket" (sequential number)
 * - They wait for their turn in order (FIFO)
 * - Better under high contention, with less aggressive busy waiting
 * @author Érick Radmann
 */
class Mutex {
public:
    /**
     * @brief Creates the mutex unlocked.
     * @author Érick Radmann
     */
    Mutex() : nextTicket(0), nowServing(0), ownerThreadId(0) {}

    /**
     * @brief Acquires the mutex, waiting for its turn.
     *
     * Waits while another thread owns it
     * @param threadId thread id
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
     * @brief Tries to acquire without waiting.
     *
     * Never blocks
     * @param threadId thread id
     * @return true if acquired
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
     * @brief Releases the mutex to the next ticket.
     *
     * Increments the serving number
     * @author Érick Radmann
     */
    void release() {
        ownerThreadId = 0;
        nowServing = nowServing + 1;
    }

    /**
     * @brief Tells whether the mutex is busy.
     *
     * Counts both the owner and waiting threads
     * @return true if there is an owner or a queue
     * @author Érick Radmann
     */
    bool isLocked() const {
        return nextTicket != nowServing;
    }

private:
    /**
     * @brief Takes the next ticket.
     *
     * Atomic increment of the next ticket through CAS
     * @return ticket number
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
     * @brief Atomic swap of a ticket.
     * @param addr word address
     * @param expected expected value
     * @param desired value to store
     * @return true if the word held the expected value
     * @author Érick Radmann
     */
    static bool compareAndSwapTicket(volatile u32* addr, u32 expected, u32 desired) {
        return casWordAsm(addr, expected, desired) != 0;
    }

    volatile u32 nextTicket;     /* Next ticket to hand out */
    volatile u32 nowServing;     /* Ticket being served */
    volatile u32 ownerThreadId;  /* Id of the thread that owns the mutex */
};

/**
 * @brief RAII guard: acquires in the constructor and releases in the destructor.
 *
 * Releases the mutex on every way out of the scope
 * @author Érick Radmann
 */
class MutexGuard {
public:
    /**
     * @brief Acquires the mutex.
     * @param mutexRef mutex to acquire
     * @param threadId thread id
     * @author Érick Radmann
     */
    explicit MutexGuard(Mutex& mutexRef, u32 threadId = 0) 
        : mutex(mutexRef), acquired(false) {
        mutex.acquire(threadId);
        acquired = true;
    }

    /**
     * @brief Releases the mutex, if still the owner.
     * @author Érick Radmann
     */
    ~MutexGuard() {
        if (acquired) {
            mutex.release();
        }
    }

    /* Copying disabled */
    MutexGuard(const MutexGuard&) = delete;
    MutexGuard& operator=(const MutexGuard&) = delete;

    /**
     * @brief Transfers ownership to another guard.
     *
     * Moving allowed
     * @param other source guard, which no longer releases the mutex
     * @author Érick Radmann
     */
    MutexGuard(MutexGuard&& other) noexcept : mutex(other.mutex), acquired(other.acquired) {
        other.acquired = false;
    }

private:
    Mutex& mutex;
    bool acquired;
};
