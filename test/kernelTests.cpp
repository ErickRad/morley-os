/**
 * @file kernelTests.cpp
 * @brief Internal kernel tests (not part of the build yet).
 * @author Érick Radmann
 */

#include "kernelHeap.h"
#include "scheduler.h"
#include "spinlock.h"
#include "mutex.h"
#include "uartDriver.h"

/**
 * @brief Tests allocating and freeing memory.
 *
 * Heap allocation test
 * @return true if it passed
 * @author Érick Radmann
 */
static bool testHeapAllocation() {
    // Allocate a small block
    u8* ptr1 = kernelHeapAlloc(64, 4);
    if (ptr1 == nullptr) return false;
    
    // Allocate a second block
    u8* ptr2 = kernelHeapAlloc(128, 4);
    if (ptr2 == nullptr) return false;
    
    // Free the first
    kernelHeapFree(ptr1);
    
    // Allocate a new block (should reuse the space)
    u8* ptr3 = kernelHeapAlloc(32, 4);
    if (ptr3 == nullptr) return false;
    
    kernelHeapFree(ptr2);
    kernelHeapFree(ptr3);
    
    return true;
}

/**
 * @brief Tests acquiring and releasing a spinlock.
 *
 * Spinlock test
 * @return true if it passed
 * @author Érick Radmann
 */
static bool testSpinlock() {
    static Spinlock lock;
    
    {
        SpinlockGuard guard(lock);
        // Protected critical section
        volatile u32 value = 42;
        if (value != 42) return false;
    }
    
    return true;
}

/**
 * @brief Tests exclusive ownership of the mutex.
 *
 * Mutex test
 * @return true if it passed
 * @author Érick Radmann
 */
static bool testMutex() {
    static Mutex mtx;
    
    if (!mtx.tryAcquire(1)) return false;
    
    // Must not be able to acquire it again
    if (mtx.tryAcquire(2)) return false;
    
    mtx.release();
    
    // Now it must succeed
    if (!mtx.tryAcquire(2)) return false;
    mtx.release();
    
    return true;
}

/**
 * @brief Tests creating a thread.
 *
 * Scheduler test
 * @return true if it passed
 * @author Érick Radmann
 */
static bool testScheduler() {
    Scheduler::init();
    
    // Try to create an invalid thread
    s32 tid = Scheduler::createThread("test", nullptr, nullptr, 0, 0, CORE_PRO);
    if (tid < 0) return false;
    
    return true;
}

/**
 * @brief Runs every test and shows the result on the UART.
 *
 * Test runner
 * @author Érick Radmann
 */
void kernelRunTests() {
    UartDriver::putStringLine("=== Kernel Unit Tests ===");
    
    if (testHeapAllocation()) {
        UartDriver::putStringLine("[PASS] Heap Allocation");
    } else {
        UartDriver::putStringLine("[FAIL] Heap Allocation");
    }
    
    if (testSpinlock()) {
        UartDriver::putStringLine("[PASS] Spinlock");
    } else {
        UartDriver::putStringLine("[FAIL] Spinlock");
    }
    
    if (testMutex()) {
        UartDriver::putStringLine("[PASS] Mutex");
    } else {
        UartDriver::putStringLine("[FAIL] Mutex");
    }
    
    if (testScheduler()) {
        UartDriver::putStringLine("[PASS] Scheduler");
    } else {
        UartDriver::putStringLine("[FAIL] Scheduler");
    }
    
    UartDriver::putStringLine("=== Tests Complete ===");
}
