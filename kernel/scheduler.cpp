#include "scheduler.h"
#include "uartDriver.h"
#include "kernelHeap.h"

Thread Scheduler::threadTable[MAX_THREADS];
Spinlock Scheduler::schedulerLock;
volatile u32 Scheduler::globalTickCount = 0;
u32 Scheduler::currentThreadIndex[NUM_CORES] = { (u32)-1, (u32)-1 };
bool Scheduler::schedulerStarted[NUM_CORES] = { false, false };

static u32 nextThreadIdCounter = 1;

extern "C" void threadTrampolineAsm();

void Scheduler::init() {
    for (u32 i = 0; i < MAX_THREADS; i++) {
        threadTable[i].state = ThreadState::Unused;
    }
}

s32 Scheduler::createThread(const char* name, ThreadEntryFunc entry, void* arg,
                             u32 priority, u32 stackSize, u32 pinnedCore) {
    IrqSafeLockGuard guard(schedulerLock);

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

    /* aloca stack estatico a partir do heap do kernel (ver kernelHeap.h) */
    u8* stack = kernelHeapAlloc(stackSize, 16);
    if (stack == nullptr) {
        return -1;
    }

    for (u32 i = 0; i < 16; i++) {
        t.context.a[i] = 0;
    }
    /* a1 = stack pointer inicial (topo, alinhado, com margem de 16 bytes
       reservada conforme convencao Xtensa) */
    u32 stackTop = (u32)(stack + stackSize);
    stackTop &= ~0xFu;
    t.context.a[1] = stackTop - 16;
    /* a0 = endereco de retorno: usamos um trampolim que chama entryFunc(arg)
       e depois chama exitCurrentThread() automaticamente caso a funcao volte */
    t.context.a[0] = (u32)&threadTrampolineAsm;
    /* convencao propria: a2 = entryFunc, a3 = arg (o trampolim le esses dois
       registradores antes de chamar) */
    t.context.a[2] = (u32)entry;
    t.context.a[3] = (u32)arg;
    t.context.sar = 0;
    t.context.ps = 0; /* call0 ABI, interrupcoes habilitadas ao rodar (INTLEVEL=0) */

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

/* Selecao com anti-starvation: escolhe a thread READY (elegivel para este
 * core: assignedCore == coreId OU assignedCore == SCHEDULER_ANY_CORE) com
 * MAIOR effectivePriority; empate resolvido por ordem circular (round robin)
 * a partir da ultima executada, para nao favorecer sempre o menor indice. */
Thread* Scheduler::selectNextReadyThread(u32 coreId) {
    s32 bestIndex = -1;
    u32 bestPriority = 0;

    u32 startFrom = (currentThreadIndex[coreId] == (u32)-1)
                        ? 0
                        : (currentThreadIndex[coreId] + 1) % MAX_THREADS;

    for (u32 offset = 0; offset < MAX_THREADS; offset++) {
        u32 i = (startFrom + offset) % MAX_THREADS;
        Thread& t = threadTable[i];

        if (t.state == ThreadState::Sleeping && t.sleepUntilTick <= globalTickCount) {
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

/* Aging: toda thread Ready que NAO foi escolhida neste tick tem sua
 * effectivePriority incrementada (ate o teto). Isso garante que uma
 * thread de baixa prioridade, mesmo competindo eternamente contra
 * threads de alta prioridade sempre prontas, eventualmente alcanca
 * prioridade alta o bastante para ser escolhida - eliminando starvation
 * estrutural do scheduler puramente por prioridade fixa. */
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
    /* apenas core 0 avanca o relogio global, evitando double-count */
    if (coreId == CORE_PRO) {
        globalTickCount++;
    }

    schedulerLock.acquire();

    Thread* current = currentThreadOnCore(coreId);
    if (current != nullptr && current->state == ThreadState::Running) {
        if (current->timeSliceTicksLeft > 0) {
            current->timeSliceTicksLeft--;
        }
    }

    bool mustSwitch = false;
    if (current == nullptr) {
        mustSwitch = true;
    } else if (current->state != ThreadState::Running) {
        mustSwitch = true; /* foi bloqueada/dormiu/saiu desde a ultima vez */
    } else if (current->timeSliceTicksLeft == 0) {
        mustSwitch = true; /* fatia de tempo esgotada -> preempcao */
    }

    if (!mustSwitch) {
        schedulerLock.release();
        return;
    }

    /* aplica aging a todo mundo ANTES de decidir a proxima, para dar
       chance justa as threads que esperam ha mais tempo */
    applyAgingToAllReady();

    if (current != nullptr && current->state == ThreadState::Running) {
        current->state = ThreadState::Ready;
        current->effectivePriority = current->basePriority; /* reset ao rodar */
    }

    Thread* next = selectNextReadyThread(coreId);

    if (next == nullptr) {
        /* nada para rodar: fica em idle-wait; contexto interrompido
           permanece o mesmo (idle loop de _haltLoop cuida disso) */
        currentThreadIndex[coreId] = (u32)-1;
        schedulerLock.release();
        return;
    }

    next->state = ThreadState::Running;
    next->effectivePriority = next->basePriority;
    next->timeSliceTicksLeft = SCHEDULER_DEFAULT_TIMESLICE_TICKS;

    u32 nextIndex = (u32)(next - threadTable);
    currentThreadIndex[coreId] = nextIndex;

    schedulerLock.release();

    /* copia o contexto interrompido (que veio da pilha scratch da ISR)
       para dentro do slot da thread anterior (se havia uma), e troca
       o proprio scratch pelo contexto da nova thread - assim quando o
       trampolim de ISR fizer o restore, ele restaura a NOVA thread. */
    if (current != nullptr) {
        copyThreadContext(&current->context, interruptedCtx);
    }
    copyThreadContext(interruptedCtx, &next->context);
}

void Scheduler::yield() {
    /* forca fim de fatia de tempo: zera o contador e espera o proximo tick.
       Implementacao simplificada baseada em espera ativa por 1 tick -
       suficiente pois o timer dispara periodicamente e o handler de tick
       fara a troca real de contexto. */
    u32 coreId;
    __asm__ volatile("rsr.prid %0; extui %0,%0,13,1" : "=r"(coreId));
    Thread* current = Scheduler::currentThreadOnCore(coreId);
    if (current != nullptr) {
        current->timeSliceTicksLeft = 0;
    }
    __asm__ volatile("waiti 0");
}

void Scheduler::sleepTicks(u32 ticks) {
    u32 coreId;
    __asm__ volatile("rsr.prid %0; extui %0,%0,13,1" : "=r"(coreId));

    {
        IrqSafeLockGuard guard(schedulerLock);
        Thread* current = currentThreadOnCore(coreId);
        if (current != nullptr) {
            current->state = ThreadState::Sleeping;
            current->sleepUntilTick = globalTickCount + ticks;
            current->timeSliceTicksLeft = 0;
        }
    }

    __asm__ volatile("waiti 0");
}

void Scheduler::exitCurrentThread() {
    u32 coreId;
    __asm__ volatile("rsr.prid %0; extui %0,%0,13,1" : "=r"(coreId));

    {
        IrqSafeLockGuard guard(schedulerLock);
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

void Scheduler::listThreads() {
    UartDriver::putStringLine("ID  NOME              PRIO(base/eff) ESTADO      CORE");
    for (u32 i = 0; i < MAX_THREADS; i++) {
        Thread& t = threadTable[i];
        if (t.state == ThreadState::Unused) continue;

        UartDriver::putU32(t.threadId);
        UartDriver::putString("   ");
        UartDriver::putString(t.name ? t.name : "?");
        UartDriver::putString("  ");
        UartDriver::putU32(t.basePriority);
        UartDriver::putString("/");
        UartDriver::putU32(t.effectivePriority);
        UartDriver::putString("  ");

        switch (t.state) {
            case ThreadState::Ready:    UartDriver::putString("READY   "); break;
            case ThreadState::Running:  UartDriver::putString("RUNNING "); break;
            case ThreadState::Blocked:  UartDriver::putString("BLOCKED "); break;
            case ThreadState::Sleeping: UartDriver::putString("SLEEPING"); break;
            case ThreadState::Zombie:   UartDriver::putString("ZOMBIE  "); break;
            default: break;
        }
        UartDriver::putString("  ");
        if (t.assignedCore == SCHEDULER_ANY_CORE) {
            UartDriver::putString("ANY");
        } else {
            UartDriver::putU32(t.assignedCore);
        }
        UartDriver::putString("\r\n");
    }
}

ATTR_NORETURN void Scheduler::startSchedulingOnThisCore() {
    for (;;) {
        __asm__ volatile("waiti 0");
    }
}

extern "C" void threadExitTrampolineC() {
    Scheduler::exitCurrentThread();
}