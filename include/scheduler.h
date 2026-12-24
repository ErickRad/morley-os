/**
 * @file scheduler.h
 * @brief Preemptive scheduler with priorities and aging, for two cores.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"
#include "threadContext.h"
#include "spinlock.h"

/**
 * @brief Possible states of a thread.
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
 * @brief Thread entry function; receives the argument given at creation.
 * @author Érick Radmann
 */
typedef void (*ThreadEntryFunc)(void* arg);

class Semaphore;

/**
 * @brief Thread table entry.
 * @author Érick Radmann
 */
struct Thread {
    ThreadContext context;
    ThreadState state;
    u32 basePriority;      /* 0 (lowest) to 31 (highest), set at creation */
    u32 effectivePriority;  /* rises by aging while Ready, until its slice ends */
    u32 sleepUntilTick;
    u32 assignedCore;       /* CORE_PRO, CORE_APP, or 0xFFFFFFFF = any */
    u32 threadId;
    const char* name;
    u8* stackBase;
    u32 stackSize;
    ThreadEntryFunc entryFunc;
    void* entryArg;
    u32 timeSliceTicksLeft;
    u32 turn;               /* among equal priorities the lowest runs first */
    u32 cpuTicks;           /* time spent running, in ticks */
    u32 cpuCycles;          /* the part that does not make a whole tick yet */
    Semaphore* waitingOn;   /* while Blocked */
    bool waitsForever;
    bool granted;           /* the wait ended with the semaphore, not with the time limit */
    bool critical;          /* idle/shell: kill refused */
    bool usesFlash;         /* its code is in flash: stopped while the flash is written */
};

/* Anti-starvation policy: every 10 ticks, the effectivePriority of the READY
 * threads that do not run rises by AGING_STEP up to a ceiling, so each one is
 * eventually chosen even with high priority threads always busy. It returns to
 * basePriority when the thread stops or uses its whole time slice. */
#define SCHEDULER_AGING_STEP 1
#define SCHEDULER_MAX_PRIORITY 31
#define SCHEDULER_DEFAULT_TIMESLICE_TICKS 10
#define SCHEDULER_ANY_CORE 0xFFFFFFFFu

/**
 * @brief Creates, picks, switches and ends threads.
 * @author Érick Radmann
 */
class Scheduler {
public:
    /**
     * @brief Empties the thread table.
     * @author Érick Radmann
     */
    static void init();

    /**
     * @brief Creates a thread that is ready to run.
     *
     * Takes a free slot and a stack from the kernel heap
     * @param name name shown by ps (not copied)
     * @param entry entry function
     * @param arg argument handed to entry
     * @param priority priority from 0 (lowest) to 31 (highest)
     * @param stackSize stack size in bytes
     * @param pinnedCore CORE_PRO, CORE_APP or SCHEDULER_ANY_CORE
     * @param critical true forbids kill and renice
     * @param usesFlash true if its code is in flash and it may run while the shell writes files; only for CORE_PRO
     * @return thread id, or -1 without a free slot or memory
     * @author Érick Radmann
     */
    static s32 createThread(const char* name, ThreadEntryFunc entry, void* arg,
                             u32 priority, u32 stackSize, u32 pinnedCore,
                             bool critical = false, bool usesFlash = false);

    /**
     * @brief Stops the threads created with usesFlash, because the flash cannot be read while it is written.
     * @param busy true before writing, false after
     * @author Érick Radmann
     */
    static void setFlashBusy(bool busy);

    /**
     * @brief Hands the current core to the scheduler; never returns.
     *
     * called by each core's boot code after local hardware init
     * @author Érick Radmann
     */
    static ATTR_NORETURN void startSchedulingOnThisCore();

    /**
     * @brief Counts one tick.
     * @param coreId core: CORE_PRO (0) or CORE_APP (1)
     * @author Érick Radmann
     */
    static void onTimerTickFromIsr(u32 coreId);

    /**
     * @brief Chooses who runs next; called at the end of every interrupt.
     * @param interruptedCtx interrupted context, replaced on a switch
     * @param coreId core: CORE_PRO (0) or CORE_APP (1)
     * @author Érick Radmann
     */
    static void switchFromIsr(ThreadContext* interruptedCtx, u32 coreId);

    /**
     * @brief Gives up the CPU until the next tick; another thread runs at once.
     * @author Érick Radmann
     */
    static void yield();
    /**
     * @brief Suspends the current thread.
     * @param ticks duration in ticks (1 ms)
     * @author Érick Radmann
     */
    static void sleepTicks(u32 ticks);
    /**
     * @brief Ends the current thread; never returns.
     * @author Érick Radmann
     */
    static void exitCurrentThread();

    /**
     * @brief Thread running on a core.
     * @param coreId core: CORE_PRO (0) or CORE_APP (1)
     * @return thread, or nullptr before the first switch
     * @author Érick Radmann
     */
    static Thread* currentThreadOnCore(u32 coreId);
    /**
     * @brief Ticks since boot.
     * @return tick counter (wraps to zero after about 49 days)
     * @author Érick Radmann
     */
    static u32 currentTick();

    /**
     * @brief Copies a table slot while holding the lock.
     *
     * the copy stays consistent while other threads run
     * @param slot table position
     * @param out receives the copy
     * @return false if the slot is empty
     * @author Érick Radmann
     */
    static bool snapshotThread(u32 slot, Thread* out);

    /**
     * @brief Result of the operations by id.
     * @author Érick Radmann
     */
    enum class Result { Ok, NotFound, Critical };
    /**
     * @brief Ends a thread.
     * @param threadId thread id
     * @param force true to end even a critical thread
     * @return Ok, NotFound or Critical
     * @author Érick Radmann
     */
    static Result killThread(u32 threadId, bool force = false);
    /**
     * @brief Changes the base priority of a thread.
     * @param threadId thread id
     * @param priority priority from 0 (lowest) to 31 (highest)
     * @return Ok, NotFound or Critical
     * @author Érick Radmann
     */
    static Result setPriority(u32 threadId, u32 priority);

    /**
     * @brief Measures the part of a stack that was never used.
     * @param t thread, or a copy made by snapshotThread
     * @return bytes
     * @author Érick Radmann
     */
    static u32 unusedStack(const Thread& t);

    /**
     * @brief Collects finished threads.
     *
     * frees the stack and slot of finished threads
     * @author Érick Radmann
     */
    static void reapZombies();

private:
    friend class Semaphore;
    /**
     * @brief Same as reapZombies, with the lock already held.
     * @author Érick Radmann
     */
    static void reapZombiesLocked();
    /**
     * @brief Finds a live thread by id (requires the lock).
     * @param threadId thread id
     * @return thread, or nullptr
     * @author Érick Radmann
     */
    static Thread* findThread(u32 threadId);
    /**
     * @brief Picks the ready thread with the highest effective priority.
     * @param coreId core: CORE_PRO (0) or CORE_APP (1)
     * @return thread, or nullptr if none is ready
     * @author Érick Radmann
     */
    static Thread* selectNextReadyThread(u32 coreId);
    /**
     * @brief Makes the core of a thread that became ready choose again at once.
     * @param t thread
     * @author Érick Radmann
     */
    static void wakeCoreOf(const Thread& t);

    static Thread* threadTable[MAX_THREADS]; /* nullptr = free */
    static Spinlock schedulerLock;
    static volatile u32 globalTickCount;
    static Thread* currentThreads[NUM_CORES];
};

/**
 * @brief Ends the thread whose entry function returned.
 *
 * C linkage wrapper, called by threadTrampolineAsm (bootAsm.S) when
 * a thread's entry function returns without calling exit explicitly.
 * Forwards to Scheduler::exitCurrentThread(). The name differs on purpose,
 * so it does not clash with the static class method (which has normal C++
 * name mangling and cannot be called by name directly from assembly).
 * @author Érick Radmann
 */
extern "C" void threadExitTrampolineC();
