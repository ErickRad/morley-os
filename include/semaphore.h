/**
 * @file semaphore.h
 * @brief Counters that threads can wait for without using the processor.
 * @author Érick Radmann
 */

#pragma once

#include "scheduler.h"

/**
 * @brief Counting semaphore; the implementation is in scheduler.cpp.
 * @author Érick Radmann
 */
class Semaphore {
public:
    static constexpr u32 FOREVER = 0xFFFFFFFFu;

    /**
     * @brief Creates the semaphore.
     * @param initial starting count
     * @param limit highest count; give() beyond it is ignored
     * @author Érick Radmann
     */
    constexpr explicit Semaphore(u32 initial = 0, u32 limit = 1) : count(initial), limit(limit) {}

    /**
     * @brief Waits for the count to be above zero and takes one.
     *
     * Interrupt handlers may only use it with zero ticks
     * @param ticks time limit in ticks (1 ms), 0 to not wait, or FOREVER
     * @return false if the time ended first
     * @author Érick Radmann
     */
    bool take(u32 ticks = FOREVER);

    /**
     * @brief Adds one, or hands it to the waiting thread with the highest priority, which runs at once.
     *
     * May be called by interrupt handlers and by both cores
     * @author Érick Radmann
     */
    void give();

private:
    volatile u32 count;
    u32 limit;
};
