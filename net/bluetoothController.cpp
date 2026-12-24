/**
 * @file bluetoothController.cpp
 * @brief Services of the kernel for the Bluetooth module (API documented in bluetoothController.h).
 *
 * This file stays in RAM: part of it serves interrupts, which also arrive while the flash is being written.
 * @author Érick Radmann
 */

#include "bluetoothController.h"
#include "hwRegs.h"
#include "interrupts.h"
#include "ip.h"
#include "radioModule.h"
#include "scheduler.h"
#include "semaphore.h"
#include "wifi.h"

#define TASK_PRIORITY   20u
#define TASK_EXTRA      1536u /* bytes of stack for the kernel, besides what the library asks for */
#define INTERRUPT_STACK 8192u
#define QUEUE_BYTES     3072u
#define QUEUE_RESERVE   1200u /* announcements of other devices may be lost, to keep room for the rest */
#define SEND_LIMIT_MS   2000u
#define LINES           32u

#define PACKET_EVENT    4
#define EVENT_LE        0x3E
#define EVENT_LE_REPORT 2

const HeapPlace BluetoothController::places[3] = { { 0x3FFB0000u, 0x3FFB2730u },   /* exchange with the circuits */
                                                   { 0x3FFB8000u, 0x3FFB9A20u },   /* variables of the ROM */
                                                   { 0x3FFBDB28u, 0x3FFBDB5Cu } };

/**
 * @brief Function of the library, for the windowed ABI.
 * @author Érick Radmann
 */
struct Callback {
    u32 function;
    u32 argument;
};

static Callback handlers[LINES];
static u8* interruptStack;  /* the library needs more than a thread can lend */
static u8* queue;           /* packets from the controller, each one after its length in 2 bytes */
static u32 queueFirst, queueUsed;
static Semaphore arrived(0, 1);
static Mutex sending;

/* --------------------------------------------- services used by the module */

/**
 * @brief Interrupt handler that calls a function of the library.
 * @param callback function
 * @author Érick Radmann
 */
static void runHandler(void* callback) {
    const Callback* c = (const Callback*)callback;
    windowedCallOnStackAsm(c->function, c->argument, (u32)interruptStack + INTERRUPT_STACK);
}

/**
 * @brief First function of the threads of the library.
 * @param callback function; the memory is freed
 * @author Érick Radmann
 */
static void runTask(void* callback) {
    Callback c = *(const Callback*)callback;
    kernelHeapFree((u8*)callback);
    windowedRunAsm(c.function, c.argument);
}

/**
 * @brief Creates a semaphore.
 * @param limit highest count
 * @param initial first count
 * @return semaphore, or nullptr without memory
 * @author Érick Radmann
 */
static Semaphore* semaphoreCreate(u32 limit, u32 initial) {
    Semaphore* s = (Semaphore*)kernelHeapAlloc(sizeof(Semaphore), 4);
    if (s != nullptr) *s = Semaphore(initial, limit);
    return s;
}

/**
 * @brief Frees the memory of a semaphore or of anything else.
 * @param pointer memory
 * @author Érick Radmann
 */
static void release(void* pointer) { kernelHeapFree((u8*)pointer); }

/**
 * @brief Waits for a semaphore.
 * @param s semaphore
 * @param milliseconds time limit, or Semaphore::FOREVER
 * @return 1 if it was taken
 * @author Érick Radmann
 */
static u32 semaphoreTake(Semaphore* s, u32 milliseconds) { return s->take(milliseconds) ? 1 : 0; }

/**
 * @brief Gives a semaphore.
 * @param s semaphore
 * @author Érick Radmann
 */
static void semaphoreGive(Semaphore* s) { s->give(); }

/**
 * @brief Creates a thread for the library.
 * @param function its function
 * @param argument argument
 * @param stackBytes stack
 * @return thread id, or 0 if there is no room
 * @author Érick Radmann
 */
static u32 taskCreate(u32 function, u32 argument, u32 stackBytes) {
    Callback* c = (Callback*)kernelHeapAlloc(sizeof(Callback), 4);
    if (c == nullptr) return 0;
    *c = { function, argument };
    s32 id = Scheduler::createThread("bt-control", runTask, c, TASK_PRIORITY, stackBytes + TASK_EXTRA, CORE_PRO, true, true);
    if (id > 0) return (u32)id;
    release(c);
    return 0;
}

/**
 * @brief Ends a thread of the library.
 * @param task thread id, or 0 for the current thread
 * @author Érick Radmann
 */
static void taskDelete(u32 task) {
    if (task == 0) Scheduler::exitCurrentThread();
    Scheduler::killThread(task, true);
}

/**
 * @brief Allocates memory for the library.
 * @param size bytes
 * @return memory, or nullptr
 * @author Érick Radmann
 */
static void* allocate(u32 size) { return kernelHeapAlloc(size, 4); }

/**
 * @brief Sets the function that serves an interrupt line.
 * @param line line
 * @param function function of the library
 * @param argument argument
 * @author Érick Radmann
 */
static void attach(u32 line, u32 function, u32 argument) {
    if (line >= LINES) return;
    handlers[line] = { function, argument };
    Interrupts::attach(line, runHandler, &handlers[line]);
}

/**
 * @brief Turns interrupt lines on.
 * @param mask one bit for each line
 * @author Érick Radmann
 */
static void enable(u32 mask) {
    for (u32 line = 0; line < LINES; line++) {
        if ((mask & 1u << line) != 0) Interrupts::enable(line);
    }
}

/**
 * @brief Keeps a packet that came from the controller.
 * @param packet HCI packet
 * @param length its bytes
 * @author Érick Radmann
 */
static void keepPacket(const u8* packet, u32 length) {
    if (length < 4 || length > BluetoothController::PACKET_MAX) return;
    u32 room = QUEUE_BYTES - queueUsed;
    if (packet[0] == PACKET_EVENT && packet[1] == EVENT_LE && packet[3] == EVENT_LE_REPORT) {
        room = room > QUEUE_RESERVE ? room - QUEUE_RESERVE : 0;
    }
    if (length + 2 > room) return;
    u32 state = disableIrqReturnState();
    u32 at = (queueFirst + queueUsed) % QUEUE_BYTES;
    restoreIrqState(state);
    u8 size[2] = { (u8)length, (u8)(length >> 8) };
    for (u32 i = 0; i < length + 2; i++) {
        queue[at] = i < 2 ? size[i] : packet[i - 2];
        at = at + 1 == QUEUE_BYTES ? 0 : at + 1;
    }
    state = disableIrqReturnState();
    queueUsed += length + 2;
    restoreIrqState(state);
    arrived.give();
}

/** Table given to the module; the order must match KernelServices in radio/bluetoothModule.c. */
static void* const services[] = { (void*)semaphoreCreate, (void*)release, (void*)semaphoreTake, (void*)semaphoreGive,
                                  (void*)taskCreate, (void*)taskDelete, (void*)allocate, (void*)release, (void*)attach,
                                  (void*)enable, (void*)Interrupts::raise, (void*)keepPacket };

/* ---------------------------------------------------------------------- API */

/**
 * @brief Frees everything taken by start, after the controller stopped.
 * @param placesTaken how many of the fixed places were taken
 * @author Érick Radmann
 */
static void freeMemory(u32 placesTaken) {
    for (u32 i = 0; i < placesTaken; i++) kernelHeapFree((u8*)BluetoothController::places[i].start);
    kernelHeapFree(queue);
    kernelHeapFree(interruptStack);
    queue = interruptStack = nullptr;
}

const char* BluetoothController::start() {
    const char* problem = Wifi::start(); /* it turns the radio on */
    if (problem != nullptr) return problem;
    u32 taken = 0;
    while (Ip::leaveBorrowed() && taken < 3 && kernelHeapTake(&places[taken])) {
        for (u32 at = places[taken].start; at < places[taken].end; at += 4) *(volatile u32*)at = 0;
        taken++;
    }
    queue = taken == 3 ? kernelHeapAlloc(QUEUE_BYTES, 4) : nullptr;
    interruptStack = queue != nullptr ? kernelHeapAlloc(INTERRUPT_STACK, 16) : nullptr;
    queueFirst = queueUsed = 0;
    if (interruptStack == nullptr) {
        freeMemory(taken);
        return "the memory it needs is in use (remove files from /tmp, or run sync and reboot)";
    }
    bool ok;
    {
        MutexGuard guard(Wifi::antenna);
        ok = windowedRunAsm(RadioModule::entry().bluetoothStart, (u32)services) == 0;
        Wifi::isShared = ok;
    }
    if (ok) return nullptr;
    stop();
    return "the controller did not start";
}

void BluetoothController::stop() {
    MutexGuard guard(sending);
    {
        MutexGuard radio(Wifi::antenna);
        windowedRunAsm(RadioModule::entry().bluetoothStop, 0);
        Wifi::isShared = false;
    }
    for (u32 line = 0; line < LINES; line++) {
        if (handlers[line].function == 0) continue;
        if (line != CPU_INTERRUPT_LINE_SOFTWARE) Interrupts::disable(line);
        Interrupts::attach(line, nullptr, nullptr);
        handlers[line] = {};
    }
    Scheduler::sleepTicks(3); /* the threads it ended still have their memory */
    freeMemory(3);
}

bool BluetoothController::send(const u8* packet, u32 length) {
    MutexGuard guard(sending);
    struct {
        const u8* data;
        u32 length;
    } p = { packet, length };
    for (u32 waited = 0; waited < SEND_LIMIT_MS; waited++) {
        if (windowedRunAsm(RadioModule::entry().bluetoothSend, (u32)&p) != 0) return true;
        Scheduler::sleepTicks(1);
    }
    return false;
}

u32 BluetoothController::receive(u8* packet, u32 milliseconds) {
    if (queueUsed == 0) arrived.take(milliseconds);
    if (queueUsed == 0) return 0;
    u32 length = queue[queueFirst] | (u32)queue[(queueFirst + 1) % QUEUE_BYTES] << 8;
    for (u32 i = 0; i < length; i++) packet[i] = queue[(queueFirst + 2 + i) % QUEUE_BYTES];
    u32 state = disableIrqReturnState();
    queueFirst = (queueFirst + 2 + length) % QUEUE_BYTES;
    queueUsed -= length + 2;
    restoreIrqState(state);
    return length;
}
