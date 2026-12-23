/**
 * @file mutex.h
 * @brief Lock for long sections: who waits sleeps, unlike with a Spinlock.
 * @author Érick Radmann
 */

#pragma once

#include "semaphore.h"

/**
 * @brief Mutual exclusion between threads (never from an interrupt handler).
 *
 * shortcut: the owner does not inherit the priority of who waits; add it if a high priority thread waits too long
 * @author Érick Radmann
 */
class Mutex {
public:
    /**
     * @brief Waits for the lock and takes it.
     * @author Érick Radmann
     */
    void acquire() { free.take(); }
    /**
     * @brief Takes the lock if nobody has it.
     * @return true if taken
     * @author Érick Radmann
     */
    bool tryAcquire() { return free.take(0); }
    /**
     * @brief Releases the lock.
     * @author Érick Radmann
     */
    void release() { free.give(); }

private:
    Semaphore free{1};
};

/**
 * @brief Holds a Mutex until the end of the scope.
 * @author Érick Radmann
 */
class MutexGuard {
public:
    /**
     * @brief Waits for the lock.
     * @param mutexRef lock
     * @author Érick Radmann
     */
    explicit MutexGuard(Mutex& mutexRef) : mutex(mutexRef) { mutex.acquire(); }
    /**
     * @brief Releases the lock.
     * @author Érick Radmann
     */
    ~MutexGuard() { mutex.release(); }
    MutexGuard(const MutexGuard&) = delete;
    MutexGuard& operator=(const MutexGuard&) = delete;

private:
    Mutex& mutex;
};
