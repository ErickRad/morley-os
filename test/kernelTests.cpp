/**
 * @file kernelTests.cpp
 * @brief Testes internos do kernel (ainda fora do build).
 * @author Érick Radmann
 */

#include "kernelHeap.h"
#include "scheduler.h"
#include "spinlock.h"
#include "mutex.h"
#include "uartDriver.h"

/**
 * @brief Testa reserva e liberacao de memoria.
 *
 * Teste de Heap Allocation
 * @return true se passou
 * @author Érick Radmann
 */
static bool testHeapAllocation() {
    // Aloc pequeno bloco
    u8* ptr1 = kernelHeapAlloc(64, 4);
    if (ptr1 == nullptr) return false;
    
    // Aloc segundo bloco
    u8* ptr2 = kernelHeapAlloc(128, 4);
    if (ptr2 == nullptr) return false;
    
    // Liberar primeiro
    kernelHeapFree(ptr1);
    
    // Aloc novo bloco (deve reusar espaço)
    u8* ptr3 = kernelHeapAlloc(32, 4);
    if (ptr3 == nullptr) return false;
    
    kernelHeapFree(ptr2);
    kernelHeapFree(ptr3);
    
    return true;
}

/**
 * @brief Testa adquirir e liberar um spinlock.
 *
 * Teste de Spinlock
 * @return true se passou
 * @author Érick Radmann
 */
static bool testSpinlock() {
    static Spinlock lock;
    
    {
        SpinlockGuard guard(lock);
        // Seção crítica protegida
        volatile u32 value = 42;
        if (value != 42) return false;
    }
    
    return true;
}

/**
 * @brief Testa posse exclusiva do mutex.
 *
 * Teste de Mutex
 * @return true se passou
 * @author Érick Radmann
 */
static bool testMutex() {
    static Mutex mtx;
    
    if (!mtx.tryAcquire(1)) return false;
    
    // Sem esperar que possa adquirir novamente
    if (mtx.tryAcquire(2)) return false;
    
    mtx.release();
    
    // Agora deve conseguir
    if (!mtx.tryAcquire(2)) return false;
    mtx.release();
    
    return true;
}

/**
 * @brief Testa a criacao de uma thread.
 *
 * Teste de Scheduler
 * @return true se passou
 * @author Érick Radmann
 */
static bool testScheduler() {
    Scheduler::init();
    
    // Tentar criar uma thread inválida
    s32 tid = Scheduler::createThread("test", nullptr, nullptr, 0, 0, CORE_PRO);
    if (tid < 0) return false;
    
    return true;
}

/**
 * @brief Roda todos os testes e mostra o resultado na UART.
 *
 * Runner de testes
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
