/**
 * @file scheduler.h
 * @brief Scheduler preemptivo com prioridades e aging, para dois nucleos.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"
#include "threadContext.h"
#include "spinlock.h"

/**
 * @brief Estados possiveis de uma thread.
 * @author Érick Radmann
 */
enum class ThreadState : u32 {
    Unused = 0,
    Ready,
    Running,
    Blocked,
    Sleeping,
    Zombie
};

/**
 * @brief Funcao de entrada de uma thread; recebe o argumento dado na criacao.
 * @author Érick Radmann
 */
typedef void (*ThreadEntryFunc)(void* arg);

/**
 * @brief Entrada da tabela de threads.
 * @author Érick Radmann
 */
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
    u32 cpuTicks;           /* ticks em que estava rodando */
    bool critical;          /* idle/shell: kill recusado */
};

/* Politica anti-starvation: a cada tick em que uma thread READY nao roda,
 * sua effectivePriority sobe em AGING_STEP ate um teto, garantindo que
 * eventualmente ela sera escolhida mesmo com threads de prioridade alta
 * sempre ocupadas. Ao rodar, effectivePriority volta para basePriority. */
#define SCHEDULER_AGING_STEP 1
#define SCHEDULER_MAX_PRIORITY 31
#define SCHEDULER_DEFAULT_TIMESLICE_TICKS 10
#define SCHEDULER_ANY_CORE 0xFFFFFFFFu

/**
 * @brief Cria, escolhe, troca e encerra threads.
 * @author Érick Radmann
 */
class Scheduler {
public:
    /**
     * @brief Esvazia a tabela de threads.
     * @author Érick Radmann
     */
    static void init();

    /**
     * @brief Cria uma thread pronta para rodar.
     *
     * cria uma nova thread; retorna threadId ou -1 se sem slots livres
     * @param name nome mostrado no ps (nao e copiado)
     * @param entry funcao de entrada
     * @param arg argumento entregue a entry
     * @param priority prioridade de 0 (menor) a 31 (maior)
     * @param stackSize tamanho da stack em bytes
     * @param pinnedCore CORE_PRO, CORE_APP ou SCHEDULER_ANY_CORE
     * @param critical true impede kill e renice
     * @return id da thread, ou -1 sem vaga ou sem memoria
     * @author Érick Radmann
     */
    static s32 createThread(const char* name, ThreadEntryFunc entry, void* arg,
                             u32 priority, u32 stackSize, u32 pinnedCore,
                             bool critical = false);

    /**
     * @brief Entrega o nucleo atual ao scheduler; nunca retorna.
     *
     * chamado pelo boot de cada core apos init do hardware local, nunca retorna
     * @author Érick Radmann
     */
    static ATTR_NORETURN void startSchedulingOnThisCore();

    /**
     * @brief Conta o tick e troca de thread quando preciso.
     *
     * chamado do handler de timer tick (interruptDispatchLevel1)
     * @param interruptedCtx contexto interrompido, substituido na troca
     * @param coreId nucleo: CORE_PRO (0) ou CORE_APP (1)
     * @author Érick Radmann
     */
    static void onTimerTickFromIsr(ThreadContext* interruptedCtx, u32 coreId);

    /**
     * @brief Cede a CPU ate o proximo tick.
     *
     * API cooperativa, chamada pela propria thread
     * @author Érick Radmann
     */
    static void yield();
    /**
     * @brief Suspende a thread atual.
     * @param ticks duracao em ticks (1 ms)
     * @author Érick Radmann
     */
    static void sleepTicks(u32 ticks);
    /**
     * @brief Encerra a thread atual; nunca retorna.
     * @author Érick Radmann
     */
    static void exitCurrentThread();

    /**
     * @brief Thread em execucao em um nucleo.
     * @param coreId nucleo: CORE_PRO (0) ou CORE_APP (1)
     * @return thread, ou nullptr antes da primeira troca
     * @author Érick Radmann
     */
    static Thread* currentThreadOnCore(u32 coreId);
    /**
     * @brief Ticks desde o boot.
     * @return contador de ticks (volta a zero em cerca de 49 dias)
     * @author Érick Radmann
     */
    static u32 currentTick();

    /**
     * @brief Copia um slot da tabela com o lock adquirido.
     *
     * copia o slot da tabela; false se estiver vazio
     * @param slot posicao na tabela
     * @param out recebe a copia
     * @return false se o slot estiver vazio
     * @author Érick Radmann
     */
    static bool snapshotThread(u32 slot, Thread* out);

    /**
     * @brief Resultado das operacoes por id.
     * @author Érick Radmann
     */
    enum class Result { Ok, NotFound, Critical };
    /**
     * @brief Encerra uma thread.
     * @param threadId id da thread
     * @return Ok, NotFound ou Critical
     * @author Érick Radmann
     */
    static Result killThread(u32 threadId);
    /**
     * @brief Muda a prioridade base de uma thread.
     * @param threadId id da thread
     * @param priority prioridade de 0 (menor) a 31 (maior)
     * @return Ok, NotFound ou Critical
     * @author Érick Radmann
     */
    static Result setPriority(u32 threadId, u32 priority);

    /**
     * @brief Recolhe as threads encerradas.
     *
     * libera stack e slot das threads encerradas
     * @author Érick Radmann
     */
    static void reapZombies();

private:
    /**
     * @brief Igual a reapZombies, com o lock ja adquirido.
     * @author Érick Radmann
     */
    static void reapZombiesLocked();
    /**
     * @brief Procura uma thread viva pelo id (exige o lock).
     * @param threadId id da thread
     * @return thread, ou nullptr
     * @author Érick Radmann
     */
    static Thread* findThread(u32 threadId);
    /**
     * @brief Escolhe a thread pronta de maior prioridade efetiva.
     * @param coreId nucleo: CORE_PRO (0) ou CORE_APP (1)
     * @return thread, ou nullptr se nenhuma estiver pronta
     * @author Érick Radmann
     */
    static Thread* selectNextReadyThread(u32 coreId);
    /**
     * @brief Sobe a prioridade efetiva das threads que esperam.
     * @author Érick Radmann
     */
    static void applyAgingToAllReady();

    static Thread threadTable[MAX_THREADS];
    static Spinlock schedulerLock;
    static volatile u32 globalTickCount;
    static u32 currentThreadIndex[NUM_CORES];
    static bool schedulerStarted[NUM_CORES];
};

/**
 * @brief Encerra a thread cuja funcao de entrada retornou.
 *
 * wrapper de linkagem C, chamado por threadTrampolineAsm (bootAsm.S) quando
 * a funcao de entrada de uma thread retorna sem chamar exit explicitamente.
 * Repassa para Scheduler::exitCurrentThread(). Nome diferente de proposito
 * para nao colidir com o metodo estatico da classe (que tem name mangling
 * C++ normal e nao pode ser chamado diretamente do assembly por nome).
 * @author Érick Radmann
 */
extern "C" void threadExitTrampolineC();
