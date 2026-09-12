#pragma once

#include "kernelTypes.h"
#include "threadContext.h"
#include "spinlock.h"

enum class ThreadState : u32 {
    Unused = 0,
    Ready,
    Running,
    Blocked,
    Sleeping,
    Zombie
};

typedef void (*ThreadEntryFunc)(void* arg);

struct Thread {
    ThreadContext context;
    ThreadState state;
    u32 basePriority;      /* 0 (menor) a 31 (maior), fixada na criacao */
    u32 effectivePriority;  /* sobe com aging enquanto Ready sem rodar */
    u32 sleepUntilTick;
    u32 assignedCore;       /* CORE_PRO, CORE_APP, ou 0xFFFFFFFF = qualquer */
    u32 threadId;
    const char* name;
    u8* stackBase;
    u32 stackSize;
    ThreadEntryFunc entryFunc;
    void* entryArg;
    u32 timeSliceTicksLeft;
};

/* Politica anti-starvation: a cada tick em que uma thread READY nao roda,
 * sua effectivePriority sobe em AGING_STEP ate um teto, garantindo que
 * eventualmente ela sera escolhida mesmo com threads de prioridade alta
 * sempre ocupadas. Ao rodar, effectivePriority volta para basePriority. */
#define SCHEDULER_AGING_STEP 1
#define SCHEDULER_MAX_PRIORITY 31
#define SCHEDULER_DEFAULT_TIMESLICE_TICKS 10
#define SCHEDULER_ANY_CORE 0xFFFFFFFFu

class Scheduler {
public:
    static void init();

    /* cria uma nova thread; retorna threadId ou -1 se sem slots livres */
    static s32 createThread(const char* name, ThreadEntryFunc entry, void* arg,
                             u32 priority, u32 stackSize, u32 pinnedCore);

    /* chamado pelo boot de cada core apos init do hardware local, nunca retorna */
    static ATTR_NORETURN void startSchedulingOnThisCore();

    /* chamado do handler de timer tick (interruptDispatchLevel1) */
    static void onTimerTickFromIsr(ThreadContext* interruptedCtx, u32 coreId);

    /* API cooperativa, chamada pela propria thread */
    static void yield();
    static void sleepTicks(u32 ticks);
    static void exitCurrentThread();

    static Thread* currentThreadOnCore(u32 coreId);
    static u32 currentTick();

    static void listThreads(); /* usado pelo comando 'ps' do shell */

private:
    static void pickNextAndSwitch(ThreadContext* interruptedCtx, u32 coreId);
    static Thread* selectNextReadyThread(u32 coreId);
    static void applyAgingToAllReady();

    static Thread threadTable[MAX_THREADS];
    static Spinlock schedulerLock;
    static volatile u32 globalTickCount;
    static u32 currentThreadIndex[NUM_CORES];
    static bool schedulerStarted[NUM_CORES];
};

/* wrapper de linkagem C, chamado por threadTrampolineAsm (bootAsm.S) quando
   a funcao de entrada de uma thread retorna sem chamar exit explicitamente.
   Repassa para Scheduler::exitCurrentThread(). Nome diferente de proposito
   para nao colidir com o metodo estatico da classe (que tem name mangling
   C++ normal e nao pode ser chamado diretamente do assembly por nome). */
extern "C" void threadExitTrampolineC();
