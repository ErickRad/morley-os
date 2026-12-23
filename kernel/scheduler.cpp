/**
 * @file scheduler.cpp
 * @brief Scheduler implementation (API documented in scheduler.h).
 * @author Érick Radmann
 */

#include "scheduler.h"
#include "hwRegs.h"
#include "interrupts.h"
#include "kernelHeap.h"
#include "semaphore.h"
#include "uartDriver.h"

#define STACK_FILL       0xA5A5A5A5u /* a new stack holds only this, so the part never used can be measured */
#define AGING_TICKS      10u
#define CYCLES_PER_TICK  (CPU_FREQ_HZ / KERNEL_TICK_HZ)

Thread Scheduler::threadTable[MAX_THREADS];
Spinlock Scheduler::schedulerLock;
volatile u32 Scheduler::globalTickCount = 0;
u32 Scheduler::currentThreadIndex[NUM_CORES] = { (u32)-1, (u32)-1 };

static u32 nextThreadIdCounter = 1;
static u32 turnCounter;
static u32 chargedUntil[NUM_CORES]; /* CCOUNT */
static volatile bool flashBusy;

/**
 * @brief First code of every thread (bootAsm.S).
 * @author Érick Radmann
 */
extern "C" void threadTrampolineAsm();

/**
 * @brief Identifies the current core.
 * @return CORE_PRO or CORE_APP
 * @author Érick Radmann
 */
static inline u32 thisCore() {
    u32 coreId;
    __asm__ volatile("rsr.prid %0; extui %0,%0,13,1" : "=r"(coreId));
    return coreId;
}

/**
 * @brief Reads the cycle counter of this core.
 * @return cycles (wraps to zero every 18 s)
 * @author Érick Radmann
 */
static inline u32 cycleCount() {
    u32 cycles;
    __asm__ volatile("rsr.ccount %0" : "=r"(cycles));
    return cycles;
}

/**
 * @brief Asks a core to choose its thread again, now.
 * @param coreId core: CORE_PRO, CORE_APP or SCHEDULER_ANY_CORE (the current one)
 * @author Érick Radmann
 */
static void poke(u32 coreId) {
    if (coreId == SCHEDULER_ANY_CORE || coreId == thisCore()) {
        __asm__ volatile("wsr.intset %0; rsync" :: "r"(1u << CPU_INTERRUPT_LINE_SOFTWARE));
    } else {
        writeReg32(coreId == CORE_PRO ? DPORT_CPU_INTR_FROM_CPU_0_REG : DPORT_CPU_INTR_FROM_CPU_1_REG, 1);
    }
}

/**
 * @brief Waits until the scheduler hands the core back to a thread that stopped itself.
 * @param self the current thread
 * @author Érick Radmann
 */
static void waitForTurn(const Thread* self) {
    /* the interrupt asked for by poke() switches here; the loop only covers the instructions before it is taken */
    while (*(const volatile ThreadState*)&self->state != ThreadState::Running) {}
}

/**
 * @brief Tells whether a thread only fills the time in which there is nothing to do.
 * @param t thread
 * @return true for the idle threads
 * @author Érick Radmann
 */
static inline bool isIdle(const Thread& t) {
    return t.critical && t.basePriority == 0;
}

void Scheduler::init() {
    for (u32 i = 0; i < MAX_THREADS; i++) {
        threadTable[i].state = ThreadState::Unused;
    }
}

s32 Scheduler::createThread(const char* name, ThreadEntryFunc entry, void* arg,
                             u32 priority, u32 stackSize, u32 pinnedCore,
                             bool critical, bool usesFlash) {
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

    for (u32 at = 0; at + 4 <= stackSize; at += 4) *(u32*)(stack + at) = STACK_FILL;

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
    t.cpuCycles = 0;
    t.critical = critical;
    t.usesFlash = usesFlash;
    t.timeSliceTicksLeft = SCHEDULER_DEFAULT_TIMESLICE_TICKS;
    t.turn = ++turnCounter;
    t.waitingOn = nullptr;
    wakeCoreOf(t);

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

void Scheduler::wakeCoreOf(const Thread& t) {
    u32 coreId = t.assignedCore == SCHEDULER_ANY_CORE ? thisCore() : t.assignedCore;
    if (currentThreadIndex[coreId] != (u32)-1) poke(coreId); /* before that, the first tick starts it */
}

/* The ready thread with the highest effective priority wins; among equals, the
 * one that waits for the longest time. The idle thread only runs when there is
 * no other. */
Thread* Scheduler::selectNextReadyThread(u32 coreId) {
    Thread* best = nullptr;
    Thread* idle = nullptr;
    for (Thread& t : threadTable) {
        bool waits = t.state == ThreadState::Sleeping || (t.state == ThreadState::Blocked && !t.waitsForever);
        if (waits && (s32)(globalTickCount - t.sleepUntilTick) >= 0) {
            t.state = ThreadState::Ready;
            t.waitingOn = nullptr;
            t.turn = ++turnCounter;
        }
        if (t.state != ThreadState::Ready) continue;
        if (t.assignedCore != SCHEDULER_ANY_CORE && t.assignedCore != coreId) continue;
        if (&t == currentThreadOnCore(1 - coreId)) continue; /* its context is not saved yet */
        if (flashBusy && t.usesFlash) continue;
        if (isIdle(t)) {
            idle = &t;
        } else if (best == nullptr || t.effectivePriority > best->effectivePriority ||
                   (t.effectivePriority == best->effectivePriority && (s32)(t.turn - best->turn) < 0)) {
            best = &t;
        }
    }
    return best != nullptr ? best : idle;
}

void Scheduler::onTimerTickFromIsr(u32 coreId) {
    schedulerLock.acquire();
    /* only core 0 advances the global clock, avoiding double counting */
    if (coreId == CORE_PRO && ++globalTickCount % AGING_TICKS == 0) {
        /* aging: a thread that waits becomes more important, so none waits forever */
        for (Thread& t : threadTable) {
            if (t.state == ThreadState::Ready && !isIdle(t) && t.effectivePriority < SCHEDULER_MAX_PRIORITY) {
                t.effectivePriority += SCHEDULER_AGING_STEP;
            }
        }
    }
    Thread* current = currentThreadOnCore(coreId);
    if (current != nullptr && current->timeSliceTicksLeft > 0) current->timeSliceTicksLeft--;
    schedulerLock.release();
}

void Scheduler::switchFromIsr(ThreadContext* interruptedCtx, u32 coreId) {
    schedulerLock.acquire();

    Thread* current = currentThreadOnCore(coreId);
    u32 now = cycleCount();
    if (current != nullptr) {
        current->cpuCycles += now - chargedUntil[coreId];
        while (current->cpuCycles >= CYCLES_PER_TICK) {
            current->cpuCycles -= CYCLES_PER_TICK;
            current->cpuTicks++;
        }
        if (current->state != ThreadState::Running || current->timeSliceTicksLeft == 0) {
            /* it stopped by itself or used its whole slice: back to the end of the line, with its own priority */
            current->effectivePriority = current->basePriority;
            current->timeSliceTicksLeft = SCHEDULER_DEFAULT_TIMESLICE_TICKS;
            current->turn = ++turnCounter;
        }
        if (current->state == ThreadState::Running) current->state = ThreadState::Ready;
    }
    chargedUntil[coreId] = now;

    Thread* next = selectNextReadyThread(coreId); /* never nullptr after boot: the idle thread is always ready */
    if (next != nullptr) next->state = ThreadState::Running;
    if (next == current) {
        schedulerLock.release();
        return;
    }
    if (current != nullptr) {
        if (*(const u32*)current->stackBase != STACK_FILL) {
            UartDriver::setMuted(false);
            UartDriver::putString("\r\nstack overflow in task ");
            UartDriver::putString(current->name);
            kernelPanic(0, interruptedCtx->pc, (u32)current->stackBase);
        }
        /* this ISR still uses the zombie's stack: free it only 2 ticks from now */
        if (current->state == ThreadState::Zombie) current->sleepUntilTick = globalTickCount + 2;
        copyThreadContext(&current->context, interruptedCtx);
    }
    currentThreadIndex[coreId] = next == nullptr ? (u32)-1 : (u32)(next - threadTable);

    /* replaces the ISR scratch with the new thread's context; the assembly
       trampoline restores whatever is there. Inside the lock: the previous thread is
       already Ready and the other core must not take it with an old context. */
    if (next != nullptr) copyThreadContext(interruptedCtx, &next->context);

    schedulerLock.release();
}

void Scheduler::setFlashBusy(bool busy) { flashBusy = busy; }

void Scheduler::yield() {
    sleepTicks(1);
}

void Scheduler::sleepTicks(u32 ticks) {
    Thread* self;
    {
        IrqSafeLockGuard guard(schedulerLock); /* before reading PRID: avoids migrating to the other core */
        self = currentThreadOnCore(thisCore());
        if (self == nullptr) return;
        if (self->state == ThreadState::Running) { /* it may have been killed */
            self->state = ThreadState::Sleeping;
            self->sleepUntilTick = globalTickCount + ticks;
        }
        poke(SCHEDULER_ANY_CORE);
    }
    waitForTurn(self);
}

void Scheduler::exitCurrentThread() {
    {
        IrqSafeLockGuard guard(schedulerLock); /* before reading PRID: avoids migrating to the other core */
        Thread* current = currentThreadOnCore(thisCore());
        if (current != nullptr) current->state = ThreadState::Zombie;
        poke(SCHEDULER_ANY_CORE);
    }

    for (;;) {
        __asm__ volatile("waiti 0");
    }
}

bool Semaphore::take(u32 ticks) {
    Thread* self;
    {
        IrqSafeLockGuard guard(Scheduler::schedulerLock);
        if (count > 0) {
            count--;
            return true;
        }
        self = Scheduler::currentThreadOnCore(thisCore());
        if (ticks == 0 || self == nullptr) return false;
        self->granted = false;
        if (self->state == ThreadState::Running) { /* it may have been killed */
            self->state = ThreadState::Blocked;
            self->waitingOn = this;
            self->waitsForever = ticks == FOREVER;
            self->sleepUntilTick = Scheduler::globalTickCount + ticks;
        }
        poke(SCHEDULER_ANY_CORE);
    }
    waitForTurn(self);
    return self->granted;
}

void Semaphore::give() {
    IrqSafeLockGuard guard(Scheduler::schedulerLock);
    Thread* first = nullptr;
    for (Thread& t : Scheduler::threadTable) {
        if (t.state != ThreadState::Blocked || t.waitingOn != this) continue;
        if (first == nullptr || t.basePriority > first->basePriority ||
            (t.basePriority == first->basePriority && (s32)(t.turn - first->turn) < 0)) first = &t;
    }
    if (first == nullptr) {
        if (count < limit) count++;
        return;
    }
    first->granted = true;
    first->waitingOn = nullptr;
    first->state = ThreadState::Ready;
    first->turn = ++turnCounter;
    Scheduler::wakeCoreOf(*first);
}

u32 Scheduler::unusedStack(const Thread& t) {
    u32 at = 0;
    while (at + 4 <= t.stackSize && *(const u32*)(t.stackBase + at) == STACK_FILL) at += 4;
    return at;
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

Scheduler::Result Scheduler::killThread(u32 threadId, bool force) {
    IrqSafeLockGuard guard(schedulerLock);
    Thread* t = findThread(threadId);
    if (t == nullptr) return Result::NotFound;
    if (t->critical && !force) return Result::Critical;
    t->state = ThreadState::Zombie;
    t->sleepUntilTick = globalTickCount;
    for (u32 coreId = 0; coreId < NUM_CORES; coreId++) {
        if (currentThreadOnCore(coreId) == t) poke(coreId);
    }
    return Result::Ok;
}

Scheduler::Result Scheduler::setPriority(u32 threadId, u32 priority) {
    IrqSafeLockGuard guard(schedulerLock);
    Thread* t = findThread(threadId);
    if (t == nullptr) return Result::NotFound;
    if (t->critical) return Result::Critical;
    t->basePriority = priority > SCHEDULER_MAX_PRIORITY ? SCHEDULER_MAX_PRIORITY : priority;
    t->effectivePriority = t->basePriority;
    wakeCoreOf(*t);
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
