/**
 * @file scheduler.cpp
 * @brief Scheduler implementation (API documented in scheduler.h).
 * @author Érick Radmann
 */

#include "scheduler.h"
#include "kernelHeap.h"

Thread Scheduler::threadTable[MAX_THREADS];
Spinlock Scheduler::schedulerLock;
volatile u32 Scheduler::globalTickCount = 0;
u32 Scheduler::currentThreadIndex[NUM_CORES] = { (u32)-1, (u32)-1 };
bool Scheduler::schedulerStarted[NUM_CORES] = { false, false };

static u32 nextThreadIdCounter = 1;

/**
 * @brief First code of every thread (bootAsm.S).
 * @author Érick Radmann
 */
extern "C" void threadTrampolineAsm();

void Scheduler::init() {
    for (u32 i = 0; i < MAX_THREADS; i++) {
        threadTable[i].state = ThreadState::Unused;
    }
}

s32 Scheduler::createThread(const char* name, ThreadEntryFunc entry, void* arg,
                             u32 priority, u32 stackSize, u32 pinnedCore,
                             bool critical) {
    IrqSafeLockGuard guard(schedulerLock);
    reapZombiesLocked();

    s32 freeSlot = -1;
    for (u32 i = 0; i < MAX_THREADS; i++) {
        if (threadTable[i].state == ThreadState::Unused) {
            freeSlot = (s32)i;
            break;
        }
    }
    if (freeSlot < 0) {
        return -1;
    }

    Thread& t = threadTable[freeSlot];

    /* allocates the stack from the kernel heap (see kernelHeap.h) */
    u8* stack = kernelHeapAlloc(stackSize, 16);
    if (stack == nullptr) {
        return -1;
    }

    for (u32 i = 0; i < sizeof(ThreadContext) / sizeof(u32); i++) {
        ((u32*)&t.context)[i] = 0;
    }
    /* a1 = initial stack pointer (top, aligned, with a 16-byte margin
       reserved by the Xtensa convention) */
    u32 stackTop = (u32)(stack + stackSize);
    stackTop &= ~0xFu;
    t.context.a[1] = stackTop - 16;
    /* the thread starts in the trampoline, which calls entryFunc(arg) and then
       exitCurrentThread() if the function returns */
    t.context.pc = (u32)&threadTrampolineAsm;
    /* our own convention: a2 = entryFunc, a3 = arg (the trampoline reads these two
       registers before the call) */
    t.context.a[2] = (u32)entry;
    t.context.a[3] = (u32)arg;
    t.context.ps = 0x10; /* EXCM=1 until the rfe, which clears it; INTLEVEL=0 */

    t.state = ThreadState::Ready;
    t.basePriority = priority > SCHEDULER_MAX_PRIORITY ? SCHEDULER_MAX_PRIORITY : priority;
    t.effectivePriority = t.basePriority;
    t.sleepUntilTick = 0;
    t.assignedCore = pinnedCore;
    t.threadId = nextThreadIdCounter++;
    t.name = name;
    t.stackBase = stack;
    t.stackSize = stackSize;
    t.entryFunc = entry;
    t.entryArg = arg;
    t.cpuTicks = 0;
    t.critical = critical;
    t.timeSliceTicksLeft = SCHEDULER_DEFAULT_TIMESLICE_TICKS;

    return (s32)t.threadId;
}

Thread* Scheduler::currentThreadOnCore(u32 coreId) {
    u32 idx = currentThreadIndex[coreId];
    if (idx == (u32)-1) return nullptr;
    return &threadTable[idx];
}

u32 Scheduler::currentTick() {
    return globalTickCount;
}

/* Selection with anti-starvation: picks the READY thread (eligible for this
 * core: assignedCore == coreId OR assignedCore == SCHEDULER_ANY_CORE) with the
 * HIGHEST effectivePriority; ties are broken in circular order (round robin)
 * starting after the last one run, so the lowest index is not always favoured. */
Thread* Scheduler::selectNextReadyThread(u32 coreId) {
    s32 bestIndex = -1;
    u32 bestPriority = 0;

    u32 startFrom = (currentThreadIndex[coreId] == (u32)-1)
                        ? 0
                        : (currentThreadIndex[coreId] + 1) % MAX_THREADS;

    for (u32 offset = 0; offset < MAX_THREADS; offset++) {
        u32 i = (startFrom + offset) % MAX_THREADS;
        Thread& t = threadTable[i];

        if (t.state == ThreadState::Sleeping && (s32)(globalTickCount - t.sleepUntilTick) >= 0) {
            t.state = ThreadState::Ready;
        }

        if (t.state != ThreadState::Ready) continue;
        if (t.assignedCore != SCHEDULER_ANY_CORE && t.assignedCore != coreId) continue;

        if (bestIndex < 0 || t.effectivePriority > bestPriority) {
            bestIndex = (s32)i;
            bestPriority = t.effectivePriority;
        }
    }

    if (bestIndex < 0) return nullptr;
    return &threadTable[bestIndex];
}

/* Aging: every Ready thread that was NOT chosen on this tick has its
 * effectivePriority raised (up to the ceiling). This guarantees that a
 * low priority thread, even competing forever against
 * high priority threads that are always ready, eventually reaches a
 * priority high enough to be chosen - removing the structural
 * starvation of a purely fixed-priority scheduler. */
void Scheduler::applyAgingToAllReady() {
    for (u32 i = 0; i < MAX_THREADS; i++) {
        Thread& t = threadTable[i];
        if (t.state == ThreadState::Ready) {
            if (t.effectivePriority < SCHEDULER_MAX_PRIORITY) {
                t.effectivePriority += SCHEDULER_AGING_STEP;
            }
        }
    }
}

void Scheduler::onTimerTickFromIsr(ThreadContext* interruptedCtx, u32 coreId) {
    /* only core 0 advances the global clock, avoiding double counting */
    if (coreId == CORE_PRO) {
        globalTickCount++;
    }

    schedulerLock.acquire();

    Thread* current = currentThreadOnCore(coreId);
    if (current != nullptr && current->state == ThreadState::Running) {
        current->cpuTicks++;
        if (current->timeSliceTicksLeft > 0) {
            current->timeSliceTicksLeft--;
        }
    } else {
        /* the thread went to sleep and the core was stopped since then: that time was idle */
        for (Thread& t : threadTable) {
            if (t.critical && t.basePriority == 0 && t.assignedCore == coreId && t.state == ThreadState::Ready) t.cpuTicks++;
        }
    }

    bool mustSwitch = false;
    if (current == nullptr) {
        mustSwitch = true;
    } else if (current->state != ThreadState::Running) {
        mustSwitch = true; /* it blocked, slept or exited since last time */
    } else if (current->timeSliceTicksLeft == 0) {
        mustSwitch = true; /* time slice used up -> preemption */
    }

    if (!mustSwitch) {
        schedulerLock.release();
        return;
    }

    /* ages everyone BEFORE picking the next one, to give a
       fair chance to the threads that have waited longest */
    applyAgingToAllReady();

    if (current != nullptr && current->state == ThreadState::Running) {
        current->state = ThreadState::Ready;
        current->effectivePriority = current->basePriority; /* reset when it runs */
    }

    Thread* next = selectNextReadyThread(coreId);

    if (next == nullptr) {
        /* nothing to run: stay idle; the interrupted context
           stays the same (the idle loop in _haltLoop takes care of it) */
        currentThreadIndex[coreId] = (u32)-1;
        schedulerLock.release();
        return;
    }

    next->state = ThreadState::Running;
    next->effectivePriority = next->basePriority;
    next->timeSliceTicksLeft = SCHEDULER_DEFAULT_TIMESLICE_TICKS;

    u32 nextIndex = (u32)(next - threadTable);
    currentThreadIndex[coreId] = nextIndex;

    /* replaces the ISR scratch with the new thread's context; the assembly
       trampoline restores whatever is there. Inside the lock: the previous thread is
       already Ready and the other core must not take it with an old context. */
    if (current != nullptr) {
        /* this ISR still uses the zombie's stack: free it only 2 ticks from now */
        if (current->state == ThreadState::Zombie) current->sleepUntilTick = globalTickCount + 2;
        copyThreadContext(&current->context, interruptedCtx);
    }
    copyThreadContext(interruptedCtx, &next->context);

    schedulerLock.release();
}

void Scheduler::yield() {
    /* forces the end of the time slice: clears the counter and waits for the next tick.
       Simplified implementation based on busy waiting for 1 tick -
       enough because the timer fires periodically and the tick handler
       does the real context switch. */
    u32 coreId;
    __asm__ volatile("rsr.prid %0; extui %0,%0,13,1" : "=r"(coreId));
    Thread* current = Scheduler::currentThreadOnCore(coreId);
    if (current != nullptr) {
        current->timeSliceTicksLeft = 0;
    }
    __asm__ volatile("waiti 0");
}

void Scheduler::sleepTicks(u32 ticks) {
    {
        IrqSafeLockGuard guard(schedulerLock); /* before reading PRID: avoids migrating to the other core */
        u32 coreId;
        __asm__ volatile("rsr.prid %0; extui %0,%0,13,1" : "=r"(coreId));
        Thread* current = currentThreadOnCore(coreId);
        if (current != nullptr && current->state == ThreadState::Running) { /* it may have been killed */
            current->state = ThreadState::Sleeping;
            current->sleepUntilTick = globalTickCount + ticks;
            current->timeSliceTicksLeft = 0;
        }
    }

    __asm__ volatile("waiti 0");
}

void Scheduler::exitCurrentThread() {
    {
        IrqSafeLockGuard guard(schedulerLock); /* before reading PRID: avoids migrating to the other core */
        u32 coreId;
        __asm__ volatile("rsr.prid %0; extui %0,%0,13,1" : "=r"(coreId));
        Thread* current = currentThreadOnCore(coreId);
        if (current != nullptr) {
            current->state = ThreadState::Zombie;
            current->timeSliceTicksLeft = 0;
        }
    }

    for (;;) {
        __asm__ volatile("waiti 0");
    }
}

Thread* Scheduler::findThread(u32 threadId) {
    for (u32 i = 0; i < MAX_THREADS; i++) {
        Thread& t = threadTable[i];
        if (t.threadId == threadId && t.state != ThreadState::Unused && t.state != ThreadState::Zombie) {
            return &t;
        }
    }
    return nullptr;
}

void Scheduler::reapZombiesLocked() {
    for (u32 i = 0; i < MAX_THREADS; i++) {
        Thread& t = threadTable[i];
        if (t.state != ThreadState::Zombie) continue;
        if (i == currentThreadIndex[CORE_PRO] || i == currentThreadIndex[CORE_APP]) continue;
        if ((s32)(globalTickCount - t.sleepUntilTick) < 0) continue;
        kernelHeapFree(t.stackBase);
        t.state = ThreadState::Unused;
    }
}

void Scheduler::reapZombies() {
    IrqSafeLockGuard guard(schedulerLock);
    reapZombiesLocked();
}

bool Scheduler::snapshotThread(u32 slot, Thread* out) {
    IrqSafeLockGuard guard(schedulerLock);
    if (slot >= MAX_THREADS || threadTable[slot].state == ThreadState::Unused) return false;
    *out = threadTable[slot];
    return true;
}

Scheduler::Result Scheduler::killThread(u32 threadId) {
    IrqSafeLockGuard guard(schedulerLock);
    Thread* t = findThread(threadId);
    if (t == nullptr) return Result::NotFound;
    if (t->critical) return Result::Critical;
    /* if it is running on the other core, it leaves the CPU on that core's next tick */
    t->state = ThreadState::Zombie;
    t->sleepUntilTick = globalTickCount;
    return Result::Ok;
}

Scheduler::Result Scheduler::setPriority(u32 threadId, u32 priority) {
    IrqSafeLockGuard guard(schedulerLock);
    Thread* t = findThread(threadId);
    if (t == nullptr) return Result::NotFound;
    if (t->critical) return Result::Critical;
    t->basePriority = priority > SCHEDULER_MAX_PRIORITY ? SCHEDULER_MAX_PRIORITY : priority;
    t->effectivePriority = t->basePriority;
    return Result::Ok;
}

ATTR_NORETURN void Scheduler::startSchedulingOnThisCore() {
    for (;;) {
        __asm__ volatile("waiti 0");
    }
}

extern "C" void threadExitTrampolineC() {
    Scheduler::exitCurrentThread();
}
