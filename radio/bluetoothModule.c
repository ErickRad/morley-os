/**
 * @file bluetoothModule.c
 * @brief Bluetooth module: Espressif's controller library and the services it expects from an operating system.
 *
 * Built for the windowed ABI, like radioModule.c, and loaded in the same memory, so only one of them runs at a time.
 * The kernel (net/bluetoothController.cpp) calls the functions in bluetoothEntry and gives the services in KernelServices.
 * The controller is used only for Bluetooth Low Energy. The start sequence and the table of services follow
 * ESP-IDF 6.1, components/bt/controller/esp32/bt.c, Copyright 2015-2025 Espressif Systems, Apache-2.0.
 * @author Érick Radmann
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define REG(address) (*(volatile uint32_t*)(address))
#define IN_RAM __attribute__((section(".iram1"), noinline))

#define DPORT_WIFI_CLK_EN_REG 0x3FF000CC
#define DPORT_CORE_RST_EN_REG 0x3FF000D0
#define DPORT_PRO_INTERRUPT_MAP 0x3FF00104 /* one register for each source */
#define RTC_CNTL_DIG_PWC_REG  0x3FF48084
#define RTC_CNTL_DIG_ISO_REG  0x3FF48088
#define EFUSE_MAC_LOW_REG     0x3FF5A004
#define EFUSE_MAC_HIGH_REG    0x3FF5A008
#define RNG_DATA_REG          0x3FF75144

#define RADIO_CLOCKS     0x000003C9 /* shared by Wi-Fi and Bluetooth */
#define BLUETOOTH_CLOCKS 0x00030800
#define MODEM_RESETS     0x0000021D
#define FULL_CALIBRATION 2
#define NO_SAVED_DATA    1

#define OSI_VERSION 0x00010005
#define OSI_MAGIC   0xFADEBEAD
#define FOREVER     0xFFFFFFFFu
#define SUCCESS     1
#define OPTION_DUPLICATES (1u << 3)
#define OPTION_RESERVED   (1u << 4)

/** Functions of the kernel, which use the CALL0 ABI; the layout must match net/bluetoothController.cpp. */
struct KernelServices {
    void* semaphoreCreate; /* (limit, initial) */
    void* semaphoreDelete; /* (semaphore) */
    void* semaphoreTake;   /* (semaphore, milliseconds) */
    void* semaphoreGive;   /* (semaphore) */
    void* taskCreate;      /* (function, argument, stack bytes, name) */
    void* taskDelete;      /* (task or 0) */
    void* allocate;        /* (bytes) */
    void* release;         /* (pointer) */
    void* attach;          /* (line, function, argument) */
    void* enable;          /* (mask of lines) */
    void* raise;           /* (line) */
    void* received;        /* (packet, length) */
};
static struct KernelServices kernel;

/**
 * @brief Calls a CALL0 function from windowed code.
 *
 * All windows go to the stack first, because the kernel does not know about them. No interrupt may come meanwhile: with
 * the windows turned, a1 is not the stack pointer. Then the stack pointer skips the 16 bytes below it, where the
 * registers of the caller are.
 * @param function CALL0 function
 * @param a first argument
 * @param b second argument
 * @param c third argument
 * @param d fourth argument
 * @return what the function returned
 * @author Érick Radmann
 */
uint32_t callKernel(void* function, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
__asm__(".section .iram1.callKernel, \"ax\"\n .align 4\n .global callKernel\n .type callKernel, @function\n"
        "callKernel:\n entry a1, 48\n rsil a7, 5\n"
        "and a12, a12, a12\n rotw 3\n and a12, a12, a12\n rotw 3\n and a12, a12, a12\n rotw 3\n"
        "and a12, a12, a12\n rotw 3\n and a12, a12, a12\n rotw 4\n"
        "wsr.ps a7\n rsync\n s32i a0, a1, 0\n addi a1, a1, -32\n"
        "mov a8, a2\n mov a2, a3\n mov a3, a4\n mov a4, a5\n mov a5, a6\n callx0 a8\n"
        "addi a1, a1, 32\n l32i a0, a1, 0\n retw\n .text\n");
#define CALL(service, a, b, c, d) \
    callKernel(kernel.service, (uint32_t)(a), (uint32_t)(b), (uint32_t)(c), (uint32_t)(d))

/** Settings of the controller; the layout is fixed by the library (esp_bt_controller_config_t in esp_bt.h). */
struct Settings {
    uint16_t taskStackBytes;
    uint8_t taskPriority;
    uint8_t uartNumber;
    uint32_t uartSpeed;
    uint8_t duplicateMode; /* a device is announced again only after leaving the list of the ones already seen */
    uint8_t duplicateType; /* 0: recognized by its address */
    uint16_t duplicateListSize;
    uint16_t meshListSize;
    uint16_t reservedBytes;
    uint32_t debugFlags;
    uint8_t mode;
    uint8_t connections;
    uint8_t classicConnections;
    uint8_t audioPath;
    bool autoLatency;
    bool legacyAuthenticationEvent;
    uint8_t audioConnections;
    uint8_t clockAccuracy;
    uint8_t pcmRole, pcmPolarity, pcmShape;
    bool highLevelInterrupt;
    uint8_t smallestKey;
    uint16_t duplicateRefreshSeconds;
    bool scanBackoff;
    uint8_t disconnectFlags;
    bool checkAccessAddress;
    uint8_t assessChannels;
    uint8_t ping;
    uint32_t magic;
};
#define SETTINGS_MAGIC 0x20250318
#define MODE_LOW_ENERGY 1
#define SLEEP_CLOCK_CRYSTAL 0

/* Espressif libbtdm_app, libphy and ROM */
int btdm_osi_funcs_register(void* functions);
int btdm_controller_init(uint32_t options, struct Settings* settings);
void btdm_controller_deinit(void);
int btdm_controller_enable(int mode);
void btdm_controller_disable(void);
bool btdm_lpclk_select_src(uint32_t source);
bool btdm_lpclk_set_div(uint32_t divider);
void btdm_controller_set_sleep_mode(uint8_t mode);
void btdm_rf_bb_init_phase2(void);
void config_btdm_funcs_reset(void);
void config_ble_funcs_reset(void);
void sdk_config_set_bt_pll_track_enable(bool enable);
void sdk_config_set_uart_flow_ctrl_enable(bool enable);
bool API_vhci_host_check_send_available(void);
void API_vhci_host_send_packet(uint8_t* data, uint16_t length);
int API_vhci_host_register_callback(const void* callbacks);
int register_chipv7_phy(const uint8_t* initData, void* calibration, int mode);
void coex_bt_high_prio(void);
void ets_delay_us(uint32_t microseconds);
uint32_t esp_dport_access_reg_read(uint32_t address);
extern uint32_t g_ticks_per_us_pro;
extern uint32_t _data_start_btdm, _data_end_btdm;
extern uint32_t* _data_start_btdm_rom;

#include "phyInitData.h"

/* ------------------------------------------------------------ interrupts */

static uint32_t blocked, savedLevel;

/**
 * @brief Blocks interrupts up to level 3; calls may be nested.
 * @author Érick Radmann
 */
IN_RAM static void interruptDisable(void) {
    uint32_t state;
    __asm__ volatile("rsil %0, 5" : "=r"(state));
    if (blocked++ == 0) savedLevel = state & 15;
}

/**
 * @brief Undoes one interruptDisable.
 * @author Érick Radmann
 */
IN_RAM static void interruptRestore(void) {
    if (--blocked != 0) return;
    uint32_t state;
    __asm__ volatile("rsr.ps %0" : "=r"(state));
    __asm__ volatile("wsr.ps %0; rsync" :: "r"((state & ~15u) | savedLevel));
}

/**
 * @brief Sets the function of an interrupt line.
 * @param line line of core 0
 * @param function windowed function
 * @param arg its argument
 * @return always NULL
 * @author Érick Radmann
 */
IN_RAM static void* setIsr(int line, void* function, void* arg) {
    CALL(attach, line, function, arg, 0);
    return NULL;
}

/**
 * @brief Turns interrupt lines on.
 * @param mask one bit for each line
 * @author Érick Radmann
 */
IN_RAM static void interruptsOn(unsigned mask) { CALL(enable, mask, 0, 0, 0); }

/**
 * @brief Causes an interrupt by software.
 * @param core not used: always core 0
 * @param line interrupt line
 * @return always 0
 * @author Érick Radmann
 */
IN_RAM static int raise(int core, int line) {
    (void)core;
    CALL(raise, line, 0, 0, 0);
    return 0;
}

/**
 * @brief Tells whether the code runs in an interrupt or with interrupts blocked.
 * @return true if so
 * @author Érick Radmann
 */
IN_RAM static bool isInIsr(void) {
    uint32_t state;
    __asm__ volatile("rsr.ps %0" : "=r"(state));
    return (state & 15) != 0;
}

/**
 * @brief Connects a peripheral to an interrupt line (replaces the function of the ROM library).
 * @param core not used: always core 0
 * @param source peripheral
 * @param line interrupt line
 * @author Érick Radmann
 */
IN_RAM void intr_matrix_set(int core, uint32_t source, uint32_t line) {
    (void)core;
    REG(DPORT_PRO_INTERRUPT_MAP + 4 * source) = line;
}

/* ----------------------------------------------------------------- tasks */

/**
 * @brief Does nothing: the kernel switches threads by itself.
 * @author Érick Radmann
 */
IN_RAM static void yield(void) {}

/**
 * @brief Creates a semaphore.
 * @param limit largest count
 * @param initial first count
 * @return semaphore, or NULL without memory
 * @author Érick Radmann
 */
static void* semaphoreCreate(uint32_t limit, uint32_t initial) { return (void*)CALL(semaphoreCreate, limit, initial, 0, 0); }

/**
 * @brief Deletes a semaphore or mutex.
 * @param s semaphore
 * @author Érick Radmann
 */
static void semaphoreDelete(void* s) { CALL(semaphoreDelete, s, 0, 0, 0); }

/**
 * @brief Takes one from a semaphore.
 * @param s semaphore
 * @param milliseconds longest wait, or FOREVER
 * @return 1, or 0 if the time ended
 * @author Érick Radmann
 */
IN_RAM static int32_t semaphoreTake(void* s, uint32_t milliseconds) { return (int32_t)CALL(semaphoreTake, s, milliseconds, 0, 0); }

/**
 * @brief Takes one from a semaphore without waiting.
 * @param s semaphore
 * @param woken not used: the kernel switches threads by itself
 * @return 1, or 0 if it is empty
 * @author Érick Radmann
 */
IN_RAM static int32_t semaphoreTakeFromIsr(void* s, void* woken) {
    (void)woken;
    return (int32_t)CALL(semaphoreTake, s, 0, 0, 0);
}

/**
 * @brief Adds one to a semaphore.
 * @param s semaphore
 * @return always SUCCESS
 * @author Érick Radmann
 */
IN_RAM static int32_t semaphoreGive(void* s) {
    CALL(semaphoreGive, s, 0, 0, 0);
    return SUCCESS;
}

/**
 * @brief Adds one to a semaphore, from an interrupt.
 * @param s semaphore
 * @param woken not used: the kernel switches threads by itself
 * @return always SUCCESS
 * @author Érick Radmann
 */
IN_RAM static int32_t semaphoreGiveFromIsr(void* s, void* woken) {
    (void)woken;
    return semaphoreGive(s);
}

/**
 * @brief Creates a mutex, which is a semaphore that starts at 1.
 * @return mutex, or NULL without memory
 * @author Érick Radmann
 */
static void* mutexCreate(void) { return semaphoreCreate(1, 1); }

/**
 * @brief Locks a mutex.
 * @param m mutex
 * @return always 1
 * @author Érick Radmann
 */
IN_RAM static int32_t mutexLock(void* m) { return semaphoreTake(m, FOREVER); }

/** Messages of the same size, in order. */
struct Queue {
    void* messages; /* semaphores that count what may be read */
    void* room;     /* and written */
    uint32_t capacity, size, first, last;
    uint8_t data[];
};

/**
 * @brief Creates a queue.
 * @param capacity messages
 * @param size bytes of each message
 * @return queue, or NULL without memory
 * @author Érick Radmann
 */
static void* queueCreate(uint32_t capacity, uint32_t size) {
    struct Queue* q = (struct Queue*)CALL(allocate, sizeof(struct Queue) + capacity * size, 0, 0, 0);
    if (q == NULL) return NULL;
    q->messages = semaphoreCreate(capacity, 0);
    q->room = semaphoreCreate(capacity, capacity);
    q->capacity = capacity;
    q->size = size;
    q->first = q->last = 0;
    return q;
}

/**
 * @brief Deletes a queue.
 * @param queue queue; NULL is ignored
 * @author Érick Radmann
 */
static void queueDelete(void* queue) {
    struct Queue* q = queue;
    if (q == NULL) return;
    semaphoreDelete(q->messages);
    semaphoreDelete(q->room);
    CALL(release, q, 0, 0, 0);
}

/**
 * @brief Puts a message in a queue.
 * @param queue queue
 * @param item message, copied
 * @param milliseconds longest wait for room
 * @return 1, or 0 if there was no room
 * @author Érick Radmann
 */
IN_RAM static int32_t queueSend(void* queue, void* item, uint32_t milliseconds) {
    struct Queue* q = queue;
    if (!semaphoreTake(q->room, milliseconds)) return 0;
    interruptDisable();
    for (uint32_t i = 0; i < q->size; i++) q->data[q->last * q->size + i] = ((uint8_t*)item)[i];
    q->last = q->last + 1 == q->capacity ? 0 : q->last + 1;
    interruptRestore();
    return semaphoreGive(q->messages);
}

/**
 * @brief Takes the oldest message of a queue.
 * @param queue queue
 * @param item receives the message
 * @param milliseconds longest wait for a message
 * @return 1, or 0 if there was none
 * @author Érick Radmann
 */
IN_RAM static int32_t queueReceive(void* queue, void* item, uint32_t milliseconds) {
    struct Queue* q = queue;
    if (!semaphoreTake(q->messages, milliseconds)) return 0;
    interruptDisable();
    for (uint32_t i = 0; i < q->size; i++) ((uint8_t*)item)[i] = q->data[q->first * q->size + i];
    q->first = q->first + 1 == q->capacity ? 0 : q->first + 1;
    interruptRestore();
    return semaphoreGive(q->room);
}

/**
 * @brief Puts a message in a queue without waiting.
 * @param q queue
 * @param item message, copied
 * @param woken not used: the kernel switches threads by itself
 * @return 1, or 0 if there was no room
 * @author Érick Radmann
 */
IN_RAM static int32_t queueSendFromIsr(void* q, void* item, void* woken) {
    (void)woken;
    return queueSend(q, item, 0);
}

/**
 * @brief Takes the oldest message of a queue without waiting.
 * @param q queue
 * @param item receives the message
 * @param woken not used: the kernel switches threads by itself
 * @return 1, or 0 if there was none
 * @author Érick Radmann
 */
IN_RAM static int32_t queueReceiveFromIsr(void* q, void* item, void* woken) {
    (void)woken;
    return queueReceive(q, item, 0);
}

/**
 * @brief Starts a task of the controller as a kernel thread.
 * @param function windowed function
 * @param name name shown by ps
 * @param stack stack bytes
 * @param arg its argument
 * @param priority not used: the kernel chooses
 * @param handle receives the task; may be NULL
 * @param core not used: always core 0
 * @return SUCCESS, or 0
 * @author Érick Radmann
 */
static int32_t taskCreate(void* function, const char* name, uint32_t stack, void* arg, uint32_t priority, void* handle, uint32_t core) {
    (void)priority;
    (void)core;
    uint32_t task = CALL(taskCreate, function, arg, stack, name);
    if (handle != NULL) *(uint32_t*)handle = task;
    return task != 0 ? SUCCESS : 0;
}

/**
 * @brief Ends a task.
 * @param task task, or NULL for the one that calls
 * @author Érick Radmann
 */
static void taskDelete(void* task) { CALL(taskDelete, task, 0, 0, 0); }

/* -------------------------------------------------------- other services */

/**
 * @brief Allocates memory of the kernel.
 * @param size bytes
 * @return memory, or NULL
 * @author Érick Radmann
 */
IN_RAM static void* allocate(size_t size) { return (void*)CALL(allocate, size, 0, 0, 0); }

/**
 * @brief Frees memory of the kernel.
 * @param p memory from allocate
 * @author Érick Radmann
 */
IN_RAM static void release(void* p) { CALL(release, p, 0, 0, 0); }

/**
 * @brief Memory for the parts of the library that ask for it by this name.
 * @param size bytes
 * @return memory, or NULL
 * @author Érick Radmann
 */
void* malloc_ble_controller_mem(size_t size) { return allocate(size); }

/**
 * @brief Free memory, asked only by messages of the library.
 * @return always 0
 * @author Érick Radmann
 */
uint32_t get_ble_controller_free_heap_size(void) { return 0; }

/**
 * @brief Address of the chip for Bluetooth: the one of the Wi-Fi client plus 2.
 * @param address receives the 6 bytes
 * @return always 0
 * @author Érick Radmann
 */
IN_RAM static int32_t readAddress(uint8_t address[6]) {
    uint32_t low = REG(EFUSE_MAC_LOW_REG), high = REG(EFUSE_MAC_HIGH_REG);
    address[0] = (uint8_t)(high >> 8);
    address[1] = (uint8_t)high;
    for (int i = 0; i < 4; i++) address[2 + i] = (uint8_t)(low >> (24 - 8 * i));
    address[5] += 2;
    return 0;
}

/**
 * @brief Does nothing: the random numbers come from the hardware.
 * @param value not used
 * @author Érick Radmann
 */
IN_RAM static void seed(unsigned value) { (void)value; }

/**
 * @brief Reads the random number generator.
 * @return random bits
 * @author Érick Radmann
 */
IN_RAM static int randomNumber(void) { return (int)REG(RNG_DATA_REG); }

/* one cycle of the sleep clock lasts 2 us; the controller never sleeps here */
/**
 * @brief Converts time of the sleep clock.
 * @param cycles cycles of 2 us
 * @return microseconds
 * @author Érick Radmann
 */
IN_RAM static uint32_t cyclesToMicros(uint32_t cycles) { return cycles * 2; }

/**
 * @brief Converts time to the sleep clock.
 * @param micros microseconds
 * @return cycles of 2 us
 * @author Érick Radmann
 */
IN_RAM static uint32_t microsToCycles(uint32_t micros) { return micros / 2; }

/**
 * @brief Never lets the controller sleep.
 * @param slots not used
 * @return always false
 * @author Érick Radmann
 */
IN_RAM static bool sleepCheck(uint32_t* slots) {
    (void)slots;
    return false;
}

/**
 * @brief Does nothing: the controller never sleeps.
 * @param cycles not used
 * @author Érick Radmann
 */
static void sleepEnter1(uint32_t cycles) { (void)cycles; }

/**
 * @brief Service that does nothing.
 * @author Érick Radmann
 */
IN_RAM static void nothing(void) {}

/* sharing the antenna with Wi-Fi: not used, only one of them is on */
/**
 * @brief Answers that Wi-Fi is not using the antenna.
 * @return always false
 * @author Érick Radmann
 */
IN_RAM static bool coexNo(void) { return false; }

/**
 * @brief Gives the antenna to the Bluetooth.
 * @param event not used
 * @param latency not used
 * @param duration not used
 * @return always 0
 * @author Érick Radmann
 */
IN_RAM static int coexRequest(uint32_t event, uint32_t latency, uint32_t duration) {
    (void)event;
    (void)latency;
    (void)duration;
    return 0;
}

/**
 * @brief Accepts the return of the antenna.
 * @param a not used
 * @return always 0
 * @author Érick Radmann
 */
IN_RAM static int coexZero(uint32_t a) {
    (void)a;
    return 0;
}

/**
 * @brief Has nothing to lock; also used for questions whose answer is 0.
 * @return always 0
 * @author Érick Radmann
 */
IN_RAM static uint32_t coexLock(void) { return 0; }

/**
 * @brief Has nothing to unlock.
 * @param state not used
 * @author Érick Radmann
 */
IN_RAM static void coexUnlock(uint32_t state) { (void)state; }

/**
 * @brief Accepts a function that will never be called.
 * @param callback not used
 * @return always 0
 * @author Érick Radmann
 */
static int coexCallback(void* callback) {
    (void)callback;
    return 0;
}

/**
 * @brief Refuses a function, because there is no antenna schedule.
 * @param callback not used
 * @return always -1
 * @author Érick Radmann
 */
static int coexNoCallback(void* callback) {
    (void)callback;
    return -1;
}

/**
 * @brief Ignores a change of state.
 * @param type not used
 * @param status not used
 * @author Érick Radmann
 */
static void coexStatus(uint32_t type, uint32_t status) {
    (void)type;
    (void)status;
}

/**
 * @brief Length of the antenna schedule.
 * @return always 1
 * @author Érick Radmann
 */
static uint8_t coexPeriod(void) { return 1; }

/**
 * @brief Current part of the antenna schedule.
 * @return always NULL
 * @author Érick Radmann
 */
static void* coexPhase(void) { return NULL; }

/**
 * @brief Wi-Fi channel to avoid.
 * @param primary not used
 * @param secondary not used
 * @return always -1: none
 * @author Érick Radmann
 */
static int coexChannel(uint8_t* primary, uint8_t* secondary) {
    (void)primary;
    (void)secondary;
    return -1;
}

/**
 * @brief Version of the coexistence library.
 * @param major not used
 * @param minor not used
 * @param patch not used
 * @return always -1: there is none
 * @author Érick Radmann
 */
static int coexVersion(unsigned* major, unsigned* minor, unsigned* patch) {
    (void)major;
    (void)minor;
    (void)patch;
    return -1;
}

/**
 * @brief Lets the library replace functions of the ROM.
 * @author Érick Radmann
 */
static void applyPatches(void) {
    config_btdm_funcs_reset();
    config_ble_funcs_reset();
}

/** Table of services; its order is fixed by the library (struct osi_funcs_t in bt.c). */
static const void* const services[] = {
    (void*)OSI_VERSION, setIsr, interruptsOn, interruptDisable, interruptRestore, yield, yield,
    semaphoreCreate, semaphoreDelete, semaphoreTakeFromIsr, semaphoreGiveFromIsr, semaphoreTake, semaphoreGive,
    mutexCreate, semaphoreDelete, mutexLock, semaphoreGive,
    queueCreate, queueDelete, queueSend, queueSendFromIsr, queueReceive, queueReceiveFromIsr,
    taskCreate, taskDelete, isInIsr, raise, allocate, allocate, release, readAddress, seed, randomNumber,
    cyclesToMicros, microsToCycles, sleepCheck, sleepEnter1, nothing, NULL, NULL, nothing,
    coexNo, nothing, coexRequest, coexZero, coexCallback, coexLock, coexUnlock, coexCallback, coexStatus, coexStatus,
    coexLock, coexPeriod, coexPhase, coexChannel, coexNoCallback,
    setIsr, interruptDisable, interruptRestore, NULL, coexVersion, applyPatches, (void*)OSI_MAGIC };
_Static_assert(sizeof(services) / 4 == 63, "the table must have the same functions as osi_funcs_t");

/* ---------------------------------------------------------------- packets */

/**
 * @brief Called when the controller can take a packet again; bluetoothSend asks for that instead.
 * @author Érick Radmann
 */
IN_RAM static void onRoom(void) {}

/**
 * @brief Gives a packet of the controller to the kernel.
 * @param data packet, with its type in the first byte
 * @param length bytes
 * @return always 0
 * @author Érick Radmann
 */
IN_RAM static int onPacket(uint8_t* data, uint16_t length) {
    CALL(received, data, length, 0, 0);
    return 0;
}
static const void* callbacks[] = { onRoom, onPacket };

/** Packet to send. */
struct Packet {
    uint8_t* data;
    uint32_t length;
};

/**
 * @brief Hands a packet to the controller.
 * @param p packet, with its type in the first byte
 * @return 1, or 0 if there is no room now
 * @author Érick Radmann
 */
static int bluetoothSend(struct Packet* p) {
    if (!API_vhci_host_check_send_available()) return 0;
    API_vhci_host_send_packet(p->data, (uint16_t)p->length);
    return 1;
}

static bool initialized, enabled;

/** Registers changed by coex_bt_high_prio, which gives the antenna to the Bluetooth; the Wi-Fi cannot send after that. */
static uint32_t* const priorityRegs[] = { (uint32_t*)0x3FF5C080, (uint32_t*)0x3FF5D040, (uint32_t*)0x600041C4, (uint32_t*)0x600310D0,
                                          (uint32_t*)0x60031300, (uint32_t*)0x60033D30, (uint32_t*)0x60033D38, (uint32_t*)0x60033D40 };
#define PRIORITY_REGS (sizeof(priorityRegs) / sizeof(priorityRegs[0]))
static uint32_t priorityBefore[PRIORITY_REGS];

/**
 * @brief Powers and calibrates the radio, and starts the controller.
 * @param given functions of the kernel
 * @return 0, or the number of the step that failed
 * @author Érick Radmann
 */
static int bluetoothStart(const struct KernelServices* given) {
    static uint32_t calibration[476];
    static void* table[63];
    kernel = *given;
    g_ticks_per_us_pro = 240;

    REG(RTC_CNTL_DIG_PWC_REG) &= ~(1u << 17);
    REG(DPORT_WIFI_CLK_EN_REG) |= RADIO_CLOCKS;
    ets_delay_us(10);
    REG(DPORT_CORE_RST_EN_REG) |= MODEM_RESETS;
    REG(DPORT_CORE_RST_EN_REG) &= ~MODEM_RESETS;
    REG(RTC_CNTL_DIG_ISO_REG) &= ~(1u << 28);

    /* variables of the ROM, which can only be read 32 bits at a time; the kernel already cleared the others */
    const volatile uint32_t* from = _data_start_btdm_rom;
    for (volatile uint32_t* p = &_data_start_btdm; p < &_data_end_btdm; p++) *p = *from++;
    REG(DPORT_WIFI_CLK_EN_REG) |= BLUETOOTH_CLOCKS;

    for (int i = 0; i < 63; i++) table[i] = (void*)services[i];
    if (btdm_osi_funcs_register(table) != 0) return 1;
    sdk_config_set_uart_flow_ctrl_enable(false);
    btdm_lpclk_select_src(SLEEP_CLOCK_CRYSTAL);
    btdm_lpclk_set_div(2 * 40 - 1); /* 2 us */
    btdm_controller_set_sleep_mode(0);
    static struct Settings settings = {
        .taskStackBytes = 4096, .taskPriority = 23, .uartNumber = 1, .uartSpeed = 921600, .duplicateListSize = 20,
        .reservedBytes = 1000, .mode = MODE_LOW_ENERGY, .connections = 1, .clockAccuracy = 1, .smallestKey = 7,
        .assessChannels = 1, .ping = 1, .magic = SETTINGS_MAGIC };
    if (btdm_controller_init(OPTION_DUPLICATES | OPTION_RESERVED, &settings) != 0) return 2;
    initialized = true;

    uint32_t state;
    __asm__ volatile("rsil %0, 5" : "=r"(state));
    int error = register_chipv7_phy(phyInitData, calibration, FULL_CALIBRATION);
    __asm__ volatile("wsr.ps %0; rsync" :: "r"(state));
    if (error != 0 && error != NO_SAVED_DATA) return 3;
    for (unsigned i = 0; i < PRIORITY_REGS; i++) priorityBefore[i] = esp_dport_access_reg_read((uint32_t)priorityRegs[i]);
    coex_bt_high_prio();
    sdk_config_set_bt_pll_track_enable(true);
    btdm_rf_bb_init_phase2();
    if (btdm_controller_enable(MODE_LOW_ENERGY) != 0) return 4;
    enabled = true;
    return API_vhci_host_register_callback(callbacks) == 0 ? 0 : 5;
}

/**
 * @brief Stops the controller and turns the Bluetooth circuits off.
 * @param unused every call has one argument
 * @return always 0
 * @author Érick Radmann
 */
static int bluetoothStop(int unused) {
    (void)unused;
    if (enabled) btdm_controller_disable();
    if (initialized) btdm_controller_deinit();
    if (enabled) {
        for (unsigned i = 0; i < PRIORITY_REGS; i++) REG(priorityRegs[i]) = priorityBefore[i];
    }
    enabled = initialized = false;
    REG(DPORT_WIFI_CLK_EN_REG) &= ~BLUETOOTH_CLOCKS;
    REG(DPORT_CORE_RST_EN_REG) |= MODEM_RESETS;
    return 0;
}

/** What the kernel may use; the layout must match net/bluetoothController.cpp. */
__attribute__((section(".entry"), used)) const struct {
    int (*start)(const struct KernelServices* given);
    int (*stop)(int unused);
    int (*send)(struct Packet* p);
} bluetoothEntry = { bluetoothStart, bluetoothStop, bluetoothSend };

/* Services the PHY library expects */

/**
 * @brief Reads a register safely while the other core uses the APB bus.
 * @param address register address
 * @return value read
 * @author Érick Radmann
 */
IN_RAM uint32_t esp_dport_access_reg_read(uint32_t address) {
    (void)REG(0x3FF40078);
    return REG(address);
}

/**
 * @brief Blocks interrupts for the PHY library.
 * @author Érick Radmann
 */
IN_RAM void phy_enter_critical(void) { interruptDisable(); }

/**
 * @brief Allows interrupts again for the PHY library.
 * @author Érick Radmann
 */
IN_RAM void phy_exit_critical(void) { interruptRestore(); }

/**
 * @brief Drops the library's debug messages.
 * @param format not used
 * @return always 0
 * @author Érick Radmann
 */
int phy_printf(const char* format, ...) {
    (void)format;
    return 0;
}

/**
 * @brief Crystal frequency.
 * @return MHz
 * @author Érick Radmann
 */
int rtc_get_xtal(void) { return 40; }
