/**
 * @file spinlock.h
 * @brief Busy-wait locks, safe between the two cores.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"
#include "threadContext.h"

/**
 * @brief Blocks interrupts on the current core.
 * @return previous PS value, for restoreIrqState
 * @author Érick Radmann
 */
extern "C" u32 disableIrqReturnState();
/**
 * @brief Restores the interrupt state.
 * @param psState value returned by disableIrqReturnState
 * @author Érick Radmann
 */
extern "C" void restoreIrqState(u32 psState);

/**
 * @brief Simple busy-wait lock.
 *
 * Simple spinlock based on S32C1I. Use for very short sections
 * (a few instructions) where the order of acquisition does not matter.
 * Do NOT use for scheduler queues (it can starve a core under high
 * contention) - use TicketLock below for that.
 * @author Érick Radmann
 */
class Spinlock {
public:
    /**
     * @brief Creates the lock unlocked.
     * @author Érick Radmann
     */
    Spinlock() : lockWord(0) {}

    /**
     * @brief Acquires the lock, waiting until it is free.
     * @author Érick Radmann
     */
    void acquire() {
        spinlockAcquireAsm(&lockWord);
    }

    /**
     * @brief Tries to acquire once.
     * @return true if acquired
     * @author Érick Radmann
     */
    bool tryAcquire() {
        return spinlockTryAcquireAsm(&lockWord) != 0;
    }

    /**
     * @brief Releases the lock.
     * @author Érick Radmann
     */
    void release() {
        spinlockReleaseAsm(&lockWord);
    }

private:
    volatile u32 lockWord;
};

/**
 * @brief RAII guard for Spinlock.
 *
 * Released at the end of the scope
 * @author Érick Radmann
 */
class SpinlockGuard {
public:
    /**
     * @brief Acquires the lock.
     * @param lockRef lock to acquire
     * @author Érick Radmann
     */
    explicit SpinlockGuard(Spinlock& lockRef) : lock(lockRef) {
        lock.acquire();
    }
    /**
     * @brief Releases the lock.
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
 * @brief RAII guard that also blocks interrupts.
 *
 * Disables and restores interrupts to protect critical sections
 * from IRQs. Heavier than SpinlockGuard, but required
 * when the lock can be taken from ISR context.
 * @author Érick Radmann
 */
class IrqSafeLockGuard {
public:
    /**
     * @brief Blocks interrupts and acquires the lock.
     * @param lockRef lock to acquire
     * @author Érick Radmann
     */
    explicit IrqSafeLockGuard(Spinlock& lockRef) : lock(lockRef) {
        savedPsState = disableIrqReturnState();
        lock.acquire();
    }
    /**
     * @brief Releases the lock and restores interrupts.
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
 * @brief Fair (FIFO) ticket lock.
 *
 * Guarantees FIFO order of acquisition between the cores/threads
 * competing for the lock, removing the structural starvation of the
 * simple spinlock (where an "unlucky" core can lose the race forever
 * to another that retries more often). Each requester
 * takes a number (ticket) and waits for its turn (nowServing == myTicket).
 * @author Érick Radmann
 */
class TicketLock {
public:
    /**
     * @brief Creates the lock unlocked.
     * @author Érick Radmann
     */
    TicketLock() : nextTicket(0), nowServing(0) {}

    /**
     * @brief Takes a ticket and waits for its turn.
     * @author Érick Radmann
     */
    void acquire() {
        u32 myTicket = atomicFetchAddTicket();
        while (nowServing != myTicket) {
            /* busy wait: the callers hold it only for short sections */
        }
    }

    /**
     * @brief Passes the turn to the next ticket.
     * @author Érick Radmann
     */
    void release() {
        nowServing = nowServing + 1;
    }

private:
    /**
     * @brief Takes the next ticket.
     * @return ticket number
     * @author Érick Radmann
     */
    u32 atomicFetchAddTicket() {
        /* atomic increment through a CAS loop (S32C1I), SMP-safe
           between the two physical cores */
        u32 oldVal;
        u32 newVal;
        do {
            oldVal = nextTicket;
            newVal = oldVal + 1;
        } while (!compareAndSwap(&nextTicket, oldVal, newVal));
        return oldVal;
    }

    /**
     * @brief Atomic swap of a word.
     * @param addr word address
     * @param expected expected value
     * @param desired value to store
     * @return true if swapped
     * @author Érick Radmann
     */
    static bool compareAndSwap(volatile u32* addr, u32 expected, u32 desired) {
        return casWordAsm(addr, expected, desired) != 0;
    }

    volatile u32 nextTicket;
    volatile u32 nowServing;
};
