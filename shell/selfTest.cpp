/**
 * @file selfTest.cpp
 * @brief selftest command: checks the memory, the tasks and the locks of the running kernel, and times them.
 * @author Érick Radmann
 */

#include "clockDriver.h"
#include "commands.h"
#include "kernelHeap.h"
#include "mutex.h"
#include "scheduler.h"
#include "shellCore.h"

#define ROUNDS     1000u
#define ADDITIONS  5000u
#define HELPER_STACK 1024u
#define HELPER_PRIORITY 14u /* the shell has 10, and gains up to 2 in the 20 ms of the test, for having waited */

static Semaphore go, back, finished(0, 2);
static Mutex lock;
static volatile u32 total;
static volatile bool enough;

/* The helpers stay in RAM, because core 1 cannot run programs from flash. */

/**
 * @brief Task that answers each go with a back.
 * @author Érick Radmann
 */
ATTR_IRAM static void answerer(void*) {
    for (u32 i = 0; i < ROUNDS; i++) {
        go.take();
        total = i + 1;
        back.give();
    }
}

/**
 * @brief Task that adds to a number shared with another one, in two steps that must not mix.
 * @author Érick Radmann
 */
ATTR_IRAM static void adder(void*) {
    for (u32 i = 0; i < ADDITIONS; i++) {
        lock.acquire();
        u32 value = total;
        for (volatile u32 wait = 0; wait < 5; wait = wait + 1) {}
        total = value + 1;
        lock.release();
    }
    finished.give();
}

/**
 * @brief Unimportant task that only counts.
 * @author Érick Radmann
 */
ATTR_IRAM static void counter(void*) {
    while (!enough) total = total + 1;
    finished.give();
}

/**
 * @brief Shows the result of a check.
 * @param name what was checked
 * @param passed result
 * @return passed
 * @author Érick Radmann
 */
static bool report(const char* name, bool passed) {
    out(passed ? "ok    " : "FAIL  ");
    outLine(name);
    if (!passed) commandFailed = true;
    return passed;
}

/**
 * @brief Allocates, resizes and returns memory.
 * @return true if nothing was lost or mixed
 * @author Érick Radmann
 */
static bool checkMemory() {
    u32 before = kernelHeapFreeBytes();
    u8* a = kernelHeapAlloc(64, 4);
    u8* b = kernelHeapAlloc(100, 16);
    bool ok = a != nullptr && b != nullptr && (u32)b % 16 == 0;
    for (u32 i = 0; ok && i < 64; i++) a[i] = (u8)i;
    for (u32 i = 0; ok && i < 100; i++) b[i] = 0xFF;
    for (u32 i = 0; ok && i < 64; i++) ok = a[i] == (u8)i;
    kernelHeapFree(a);
    kernelHeapFree(b);
    return ok && kernelHeapFreeBytes() == before;
}

/**
 * @brief Measures how long two tasks take to wake each other up.
 * @param name what is measured
 * @param core core of the other task
 * @author Érick Radmann
 */
static void checkSwitch(const char* name, u32 core) {
    if (!report(name, Scheduler::createThread("selftest", answerer, nullptr, HELPER_PRIORITY, HELPER_STACK, core) > 0)) return;
    total = 0;
    u32 start = ClockDriver::micros();
    bool ok = true, atOnce = true;
    for (u32 i = 0; i < ROUNDS && ok; i++) {
        go.give();
        if (core == CORE_PRO && total != i + 1) atOnce = false; /* it has a higher priority */
        ok = back.take(100);
    }
    u32 elapsed = ClockDriver::micros() - start;
    report("  every answer arrived", ok);
    if (core == CORE_PRO) report("  the more important task runs at once", atOnce);
    outField("      there and back: ", elapsed / ROUNDS, " us");
}

/**
 * @brief selftest command.
 * @author Érick Radmann
 */
void cmdSelftest(u32, char*[]) {
    report("memory", checkMemory());

    u32 start = Scheduler::currentTick();
    bool taken = go.take(20);
    u32 waited = Scheduler::currentTick() - start;
    report("a wait ends at its time limit", !taken && waited >= 20 && waited <= 22);
    report("a lock belongs to one task", lock.tryAcquire() && !lock.tryAcquire());
    lock.release();

    checkSwitch("tasks on the same core", CORE_PRO);
    checkSwitch("tasks on different cores", CORE_APP);

    total = 0;
    bool created = Scheduler::createThread("selftest", adder, nullptr, 5, HELPER_STACK, CORE_PRO) > 0;
    created = Scheduler::createThread("selftest", adder, nullptr, 5, HELPER_STACK, CORE_APP) > 0 && created;
    report("a lock works between the cores", created && finished.take(5000) && finished.take(5000) && total == 2 * ADDITIONS);

    total = 0;
    enough = false;
    created = Scheduler::createThread("selftest", counter, nullptr, 1, HELPER_STACK, CORE_PRO) > 0;
    start = Scheduler::currentTick();
    while (Scheduler::currentTick() - start < 300) {} /* busier and more important than the other one */
    report("no task waits forever", created && total > 0);
    enough = true;
    if (created) finished.take(1000);
}
