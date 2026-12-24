/**
 * @file wifi.cpp
 * @brief Wi-Fi radio implementation (API documented in wifi.h).
 * @author Érick Radmann
 */
#include "wifi.h"
#include "kernelHeap.h"
#include "clockDriver.h"
#include "hwRegs.h"
#include "interrupts.h"
#include "kernelLog.h"
#include "radioModule.h"
#include "semaphore.h"
#include "threadContext.h"

/* MAC registers, from esp32-open-mac and esp-wifi-hal */
#define BSSID_LOW_REG         0x3FF73000u
#define BSSID_HIGH_REG        0x3FF73004u
#define BSSID_MASK_LOW_REG    0x3FF73020u
#define BSSID_MASK_HIGH_REG   0x3FF73024u
#define MAC_ADDRESS_LOW_REG   0x3FF73040u
#define MAC_ADDRESS_HIGH_REG  0x3FF73044u
#define MAC_MASK_LOW_REG      0x3FF73060u
#define MAC_MASK_HIGH_REG     0x3FF73064u
#define MAC_FILTER_ENABLE     0x10000u
#define RX_CONTROL_REG        0x3FF73084u
#define RX_RELOAD_BIT         1u
#define RX_BASE_REG           0x3FF73088u
#define RX_NEXT_REG           0x3FF7308Cu
#define RX_LAST_REG           0x3FF73090u
#define RX_CHAIN_END          0x3FF00000u
#define RX_POLICY_REG         0x3FF730D8u
#define RX_POLICY_ALL_BEACONS 0x110u
#define CRYPTO_CONTROL_REG    0x3FF73800u

#define EVENT_REG             0x3FF73C48u
#define EVENT_CLEAR_REG       0x3FF73C4Cu
#define EVENT_RECEIVED        0x01000024u /* any other one is about transmitting */

/* first of the five transmit slots */
#define TX_ERROR_CLEAR_REG    0x3FF73CBCu
#define TX_ERROR_REG          0x3FF73CC0u
#define TX_DONE_CLEAR_REG     0x3FF73CC4u
#define TX_DONE_REG           0x3FF73CC8u
#define TX_SLOTS_MASK         0x1Fu
#define TX_ACCESS_REG         0x3FF73D1Cu
#define TX_ACCESS_MASK        0x0F3FFFFFu /* wait limit, random slots at bit 12, fixed slots at bit 24 */
#define TX_ACCESS_FIXED       0x02000064u /* gives up after 100 ms: the random wait alone can take 9 */
#define TX_START_REG          0x3FF73D20u
#define TX_START_BITS         0xC0600000u
#define TX_WAIT_ACK           0x01000000u
#define TX_FORMAT_REG         0x3FF74258u
#define TX_FORMAT_20MHZ       0x10000000u
#define TX_FORMAT2_REG        0x3FF7425Cu
#define TX_DURATION_REG       0x3FF74268u
#define TX_RESULT_REG         0x3FF74270u
#define TX_RESULT_ERROR       0xF000u

#define TX_RATE_FAR    0x0Bu /* hardware code of 6 Mbit/s, for who does not acknowledge */
#define TX_OVERHEAD_US 150u  /* wait for the channel, preamble and acknowledgement */
#define TX_SHORT       400u  /* bytes; short and long frames are lost at different speeds */
#define TX_ACK_TIME_US 60u
#define TX_ATTEMPTS    16u
#define TX_LIMIT_US    120000u
#define TX_ANTENNA_MS  8u    /* an exchange of the Bluetooth is shorter */
#define FRAME_RETRY    0x08

#define EFUSE_MAC_LOW_REG  0x3FF5A004u
#define EFUSE_MAC_HIGH_REG 0x3FF5A008u

#define BUFFER_BYTES 1600u
#define BUFFERS      8u
#define CHANNELS     13u
#define LISTEN_MS    250u /* a network announces itself about every 100 ms */

#define RX_INFO_BYTES 28u /* reception details the MAC writes before each frame */
#define RSSI_OFFSET   96  /* dBm = raw value - 96, from the initial data of libpp's wDevCtrl */

#define FRAME_BEACON         0x80
#define FRAME_PROBE_RESPONSE 0x50
#define BEACON_TAGS_OFFSET   36u /* header, timestamp, interval and capabilities */
#define TAG_NAME             0
#define TAG_CHANNEL          3
#define TAG_RSN              48

/**
 * @brief Receive descriptor read and written by the MAC.
 * @author Érick Radmann
 */
struct Descriptor {
    u32 size : 12;
    u32 length : 12;
    u32 unused : 6;
    u32 hasData : 1;
    u32 ownedByMac : 1;
    u8* data;
    Descriptor* next;
};

Mutex Wifi::antenna;
bool Wifi::isShared;
static bool started;
static Semaphore received, sent;

/**
 * @brief Speed for transmitting, and how well it has worked lately.
 * @author Érick Radmann
 */
struct Rate {
    u8 code;      /* of the hardware */
    u8 megabits;  /* per second */
    u8 chance[2]; /* of an acknowledgement, 255 = always; long and short frames */
};
static Rate rates[] = { { 0x8, 48, { 99, 60 } }, { 0xD, 36, { 100, 80 } }, { 0x9, 24, { 100, 160 } }, { 0xE, 18, { 90, 160 } },
                        { 0xA, 12, { 80, 180 } }, { 0xB, 6, { 60, 200 } } };
#define RATE_COUNT (sizeof(rates) / sizeof(rates[0]))
static Descriptor* chainFirst;
static Descriptor* chainLast;

/**
 * @brief Where the MAC writes what it receives.
 * @author Érick Radmann
 */
struct ReceiveMemory {
    u8 buffers[BUFFERS][BUFFER_BYTES];
    Descriptor descriptors[BUFFERS];
};
static ReceiveMemory* receiveMemory; /* in the heap from the first use of the radio */

/**
 * @brief Interrupt handler of the MAC: wakes up who waits for a frame or for the end of a transmission.
 * @author Érick Radmann
 */
static void onEvent(void*) {
    u32 events = readReg32(EVENT_REG);
    writeReg32(EVENT_CLEAR_REG, events);
    if ((events & EVENT_RECEIVED) != 0) received.give();
    if ((events & ~EVENT_RECEIVED) != 0) sent.give();
}

/**
 * @brief Gives the MAC an empty chain with every receive buffer.
 * @author Érick Radmann
 */
static void setupReceive() {
    Descriptor* descriptors = receiveMemory->descriptors;
    for (u32 i = 0; i < BUFFERS; i++) {
        descriptors[i] = { BUFFER_BYTES, BUFFER_BYTES, 0, 0, 1, receiveMemory->buffers[i],
                           i + 1 < BUFFERS ? &descriptors[i + 1] : nullptr };
    }
    chainFirst = &descriptors[0];
    chainLast = &descriptors[BUFFERS - 1];
    writeReg32(RX_BASE_REG, (u32)chainFirst);

    u8 a[6];
    Wifi::ownAddress(a);
    writeReg32(MAC_ADDRESS_LOW_REG, a[0] | a[1] << 8 | a[2] << 16 | (u32)a[3] << 24);
    writeReg32(MAC_ADDRESS_HIGH_REG, a[4] | a[5] << 8);
    writeReg32(MAC_MASK_LOW_REG, 0xFFFFFFFFu);
    writeReg32(MAC_MASK_HIGH_REG, 0xFFFFu | MAC_FILTER_ENABLE); /* also turns on automatic acknowledgements */
    /* station.cpp decrypts: the MAC must hand over encrypted frames without having the key (found by experiment) */
    writeReg32(CRYPTO_CONTROL_REG, 0);
    Wifi::listenTo(nullptr);
}

void Wifi::ownAddress(u8 address[6]) {
    u32 low = readReg32(EFUSE_MAC_LOW_REG), high = readReg32(EFUSE_MAC_HIGH_REG); /* stored in reverse order */
    address[0] = (u8)(high >> 8);
    address[1] = (u8)high;
    for (u32 i = 0; i < 4; i++) address[2 + i] = (u8)(low >> (24 - 8 * i));
}

void Wifi::listenTo(const u8* bssid) {
    if (bssid == nullptr) {
        clearRegBits(BSSID_MASK_HIGH_REG, MAC_FILTER_ENABLE);
        setRegBits(RX_POLICY_REG, RX_POLICY_ALL_BEACONS);
        return;
    }
    writeReg32(BSSID_LOW_REG, bssid[0] | bssid[1] << 8 | bssid[2] << 16 | (u32)bssid[3] << 24);
    writeReg32(BSSID_HIGH_REG, bssid[4] | bssid[5] << 8);
    writeReg32(BSSID_MASK_LOW_REG, 0xFFFFFFFFu);
    writeReg32(BSSID_MASK_HIGH_REG, 0xFFFFu | MAC_FILTER_ENABLE);
    clearRegBits(RX_POLICY_REG, RX_POLICY_ALL_BEACONS);
}

void Wifi::tune(u32 channel) {
    MutexGuard guard(antenna);
    windowedCallAsm(RadioModule::entry().setChannel, channel);
}

/**
 * @brief Returns a processed buffer to the end of the MAC's chain.
 * @param d descriptor already removed from the start of the chain
 * @author Érick Radmann
 */
static void recycle(Descriptor* d) {
    d->length = d->size;
    d->hasData = 0;
    d->next = nullptr;
    if (chainFirst == nullptr) {
        chainFirst = chainLast = d;
        writeReg32(RX_BASE_REG, (u32)d);
        return;
    }
    chainLast->next = d;
    chainLast = d;
    setRegBits(RX_CONTROL_REG, RX_RELOAD_BIT);
    for (u32 i = 0; i < 1000 && (readReg32(RX_CONTROL_REG) & RX_RELOAD_BIT) != 0; i++) {}
    if (readReg32(RX_NEXT_REG) == RX_CHAIN_END) { /* the MAC had already reached the old end */
        Descriptor* stopped = (Descriptor*)readReg32(RX_LAST_REG);
        if (stopped != d && stopped->next != nullptr) writeReg32(RX_BASE_REG, (u32)stopped->next);
    }
}

const char* Wifi::start() {
    if (started) return nullptr;
    if (receiveMemory == nullptr) receiveMemory = (ReceiveMemory*)kernelHeapAlloc(sizeof(ReceiveMemory), 4);
    if (receiveMemory == nullptr) return "out of memory";
    const char* problem = RadioModule::load();
    if (problem != nullptr) return problem;
    u32 begin = ClockDriver::micros();
    /* shortcut: blocks core 0 for 60 ms, so bytes arriving on the UART may be lost; save the calibration in flash if it matters */
    s32 error = windowedCallAsm(RadioModule::entry().start, 0);
    if (error != 0) return "the radio did not start";
    KernelLog::Line("wifi") << "radio calibrated in " << (ClockDriver::micros() - begin) / 1000 << " ms";
    setupReceive();
    writeReg32(EVENT_CLEAR_REG, 0xFFFFFFFFu);
    Interrupts::attach(CPU_INTERRUPT_LINE_WIFI, onEvent, nullptr);
    writeReg32(DPORT_PRO_MAC_INTR_MAP_REG, CPU_INTERRUPT_LINE_WIFI);
    Interrupts::enable(CPU_INTERRUPT_LINE_WIFI);
    started = true;
    return nullptr;
}

bool Wifi::parseBeacon(const u8* frame, u32 length, Network* n) {
    if (length < BEACON_TAGS_OFFSET || (frame[0] != FRAME_BEACON && frame[0] != FRAME_PROBE_RESPONSE)) return false;
    for (u32 i = 0; i < 6; i++) n->bssid[i] = frame[16 + i];
    n->secured = (frame[34] & 0x10) != 0; /* privacy bit */
    n->channel = 0;
    n->rsn = nullptr;
    n->name[0] = '\0';
    for (u32 at = BEACON_TAGS_OFFSET; at + 2 <= length;) {
        u32 tag = frame[at], size = frame[at + 1];
        const u8* value = frame + at + 2;
        at += 2 + size;
        if (at > length) return false;
        if (tag == TAG_NAME && size <= 32) {
            /* names come from strangers: keep control characters away from the terminal */
            for (u32 i = 0; i < size; i++) n->name[i] = value[i] == 0 ? '\0' : value[i] < ' ' || value[i] == 0x7F ? '?' : (char)value[i];
            n->name[size] = '\0';
        } else if (tag == TAG_CHANNEL && size == 1) {
            n->channel = value[0];
        } else if (tag == TAG_RSN) {
            n->rsn = value - 2;
        }
    }
    return n->channel >= 1 && n->channel <= CHANNELS;
}

/**
 * @brief Adds a network to the list, or updates its signal if it is already there.
 * @param networks list
 * @param capacity size of the list
 * @param count networks in the list
 * @param n network heard
 * @author Érick Radmann
 */
static void remember(Wifi::Network* networks, u32 capacity, u32* count, const Wifi::Network& n) {
    for (u32 i = 0; i < *count; i++) {
        bool same = true;
        for (u32 b = 0; b < 6; b++) same = same && networks[i].bssid[b] == n.bssid[b];
        if (!same) continue;
        if (n.rssi > networks[i].rssi) networks[i].rssi = n.rssi;
        if (networks[i].name[0] == '\0') networks[i] = n;
        return;
    }
    if (*count < capacity) networks[(*count)++] = n;
}

/**
 * @brief Takes the next received frame out of the chain.
 * @return its descriptor, to be given back with recycle, or nullptr
 * @author Érick Radmann
 */
static Descriptor* takeFrame() {
    Descriptor* d = chainFirst;
    if (d == nullptr || !d->hasData) return nullptr;
    chainFirst = d->next;
    return d;
}

bool Wifi::receive(FrameFn handler) {
    Descriptor* d = takeFrame();
    if (d == nullptr) return false;
    const u32* info = (const u32*)d->data;
    u32 length = info[6] & 0xFFF; /* includes the 4-byte checksum */
    if (length >= 4 && length - 4 + RX_INFO_BYTES <= d->length) {
        s32 signal = (s32)(s8)info[0] - RSSI_OFFSET;
        handler(d->data + RX_INFO_BYTES, length - 4, signal < -127 ? -127 : signal > -1 ? -1 : (s8)signal);
    }
    recycle(d);
    return true;
}

void Wifi::wait(u32 milliseconds) { received.take(milliseconds); }

void Wifi::wake() { received.give(); }

/**
 * @brief Sends a frame once.
 * @param d descriptor of the frame
 * @param length frame bytes, with room for the checksum
 * @param wantAck true to wait for the acknowledgement
 * @param slots random slots to wait before sending
 * @param rate hardware code of the speed
 * @return true if it was sent, and acknowledged when wanted
 * @author Érick Radmann
 */
static bool transmitOnce(const Descriptor* d, u32 length, bool wantAck, u32 slots, u32 rate) {
    writeReg32(TX_DONE_CLEAR_REG, TX_SLOTS_MASK);
    writeReg32(TX_ERROR_CLEAR_REG, TX_SLOTS_MASK | TX_SLOTS_MASK << 16);
    sent.take(0); /* what a previous transmission left */
    writeReg32(TX_ACCESS_REG, (readReg32(TX_ACCESS_REG) & ~TX_ACCESS_MASK) | TX_ACCESS_FIXED | slots << 12);
    writeReg32(TX_FORMAT_REG, TX_FORMAT_20MHZ | rate << 12 | length);
    writeReg32(TX_FORMAT2_REG, 0x20);
    writeReg32(TX_DURATION_REG, wantAck ? TX_ACK_TIME_US | TX_ACK_TIME_US << 16 : 0);
    __asm__ volatile("memw");
    writeReg32(TX_START_REG, ((u32)d & 0xFFFFF) | TX_START_BITS | (wantAck ? TX_WAIT_ACK : 0));

    bool done = false, failed = false;
    u32 begin = ClockDriver::micros();
    while (!done && !failed && ClockDriver::micros() - begin < TX_LIMIT_US) {
        done = (readReg32(TX_DONE_REG) & TX_SLOTS_MASK) != 0;
        failed = readReg32(TX_ERROR_REG) != 0;
        if (!done && !failed) sent.take(2); /* the other tasks run meanwhile */
    }
    bool ok = done && (readReg32(TX_RESULT_REG) & TX_RESULT_ERROR) == 0;
    writeReg32(TX_START_REG, 0);
    return ok;
}

/**
 * @brief Chooses the speed that delivers a frame in the shortest time, counting the repetitions it usually needs.
 *
 * In a crowded channel a slow frame is hit by the others more often, so the slowest speed is not the safest one
 * @param length frame bytes
 * @param attempt number of times it was already sent
 * @return speed
 * @author Érick Radmann
 */
static Rate* chooseRate(u32 length, u32 attempt) {
    static u32 frames;
    if (attempt == 0 && ++frames % 16 == 0) return &rates[frames / 16 % RATE_COUNT]; /* the others may have become better */
    if (attempt % 4 == 3) return &rates[RATE_COUNT - 1 - attempt / 4 % 3];
    Rate* best = rates;
    u32 bestScore = 0;
    for (Rate& r : rates) {
        u32 score = ((u32)r.chance[length < TX_SHORT] << 16) / (TX_OVERHEAD_US + length * 8 / r.megabits);
        if (score <= bestScore) continue;
        bestScore = score;
        best = &r;
    }
    return best;
}

/**
 * @brief Takes the antenna from the Bluetooth, or gives it back, between two of its exchanges.
 * @param toWifi 1 to take it, 0 to give it back
 * @return false if the Bluetooth did not leave it
 * @author Érick Radmann
 */
static bool moveAntenna(u32 toWifi) {
    for (u32 waited = 0; windowedCallAsm(RadioModule::entry().antenna, toWifi) != 0; waited++) {
        if (waited >= TX_ANTENNA_MS && toWifi != 0) return false;
        Scheduler::sleepTicks(1);
    }
    return true;
}

bool Wifi::transmit(u8* frame, u32 length) {
    static u32 sequence, count;
    bool wantAck = (frame[4] & 1) == 0;
    sequence++;
    frame[22] = (u8)(sequence << 4);
    frame[23] = (u8)(sequence >> 4);
    Descriptor d = { length + 4, length + 4, 0, 1, 1, frame, nullptr };
    bool ok = false;
    for (u32 attempt = 0; attempt < TX_ATTEMPTS && !ok; attempt++) {
        u32 window = 16u << (attempt < 6 ? attempt : 6);
        Rate* rate = wantAck ? chooseRate(length, attempt) : nullptr;
        {
            MutexGuard guard(antenna);
            if (isShared && !moveAntenna(1)) continue;
            ok = transmitOnce(&d, length + 4, wantAck, readReg32(RNG_DATA_REG) & (window - 1), wantAck ? rate->code : TX_RATE_FAR);
            if (isShared) moveAntenna(0);
        }
        if (wantAck) {
            u8& chance = rate->chance[length < TX_SHORT];
            chance = (u8)(ok ? chance + (255 - chance) / 8 : chance - chance / 8);
        }
        frame[1] |= FRAME_RETRY;
    }
    if (count++ % 4 == 0) windowedCallAsm(RadioModule::entry().trackTemperature, 0);
    return ok;
}

static Wifi::Network* found;
static u32 foundCapacity;
static u32* foundCount;

/**
 * @brief Handles a frame heard during a scan.
 * @param frame frame
 * @param length frame bytes
 * @param rssi signal
 * @author Érick Radmann
 */
static void scanFrame(u8* frame, u32 length, s8 rssi) {
    Wifi::Network n;
    if (!Wifi::parseBeacon(frame, length, &n)) return;
    n.rsn = nullptr; /* it points into the frame */
    n.rssi = rssi;
    remember(found, foundCapacity, foundCount, n);
}

const char* Wifi::scan(Network* networks, u32 capacity, u32* count) {
    *count = 0;
    const char* problem = start();
    if (problem != nullptr) return problem;
    found = networks;
    foundCapacity = capacity;
    foundCount = count;
    listenTo(nullptr);
    /* frames left from the previous scan are old; new ones cannot keep this loop busy for long */
    for (u32 i = 0; i < BUFFERS; i++) {
        Descriptor* old = takeFrame();
        if (old != nullptr) recycle(old);
    }
    for (u32 channel = 1; channel <= CHANNELS; channel++) {
        tune(channel);
        for (u32 waited = 0; waited < LISTEN_MS; waited += 5) {
            Scheduler::sleepTicks(5);
            while (receive(scanFrame)) {}
        }
    }
    for (u32 i = 1; i < *count; i++) { /* insertion sort, strongest first */
        Network n = networks[i];
        u32 at = i;
        for (; at > 0 && networks[at - 1].rssi < n.rssi; at--) networks[at] = networks[at - 1];
        networks[at] = n;
    }
    return nullptr;
}
