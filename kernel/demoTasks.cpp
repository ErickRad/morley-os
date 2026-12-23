/**
 * @file demoTasks.cpp
 * @brief Background tasks (documented in demoTasks.h).
 * @author Érick Radmann
 */

#include "demoTasks.h"
#include "gpioDriver.h"
#include "kernelLog.h"
#include "scheduler.h"

void demoProcessingTask(void* arg) {
    u32 iterations = (u32)(uintptr_t)arg;
    volatile u32 accumulator = 0;
    for (u32 i = 0; i < iterations; i++) {
        accumulator = accumulator + i;
    }
    KernelLog::Line("thread") << "computation finished, result=" << accumulator;
}

void spinTask(void*) {
    for (volatile u32 i = 0;; i = i + 1) {
    }
}

void blinkTask(void* arg) {
    u32 pin = (u32)arg & 0xFF;
    for (bool on = true;; on = !on) {
        GpioDriver::write(pin, on);
        Scheduler::sleepTicks((u32)arg >> 8);
    }
}
