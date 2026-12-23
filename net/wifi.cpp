/**
 * @file wifi.cpp
 * @brief Wi-Fi radio implementation (API documented in wifi.h).
 * @author Érick Radmann
 */
#include "wifi.h"
#include "clockDriver.h"
#include "crc32.h"
#include "flashDriver.h"
#include "hwRegs.h"
#include "kernelLog.h"
#include "scheduler.h"
#include "threadContext.h"

#define MODULE_ADDRESS 0x2A0000u /* must match flash-radio in the Makefile */
#define MODULE_MAGIC   0x3246524Du /* "MRF2" */
#define CODE_START     0x40094400u /* must match radio/radio.ld */
#define CODE_MAX       0xBC00u
#define DATA_START     0x3FFFAC00u
#define DATA_MAX       0x3400u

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

/* shortcut: each try uses the next speed: 24, 18, 12 and 6 Mbit/s. In a crowded channel the fast ones lose less,
   because they are shorter, and 6 reaches the furthest. Choose by the losses measured if more speed is needed */
#define TX_RATES       0xBAE9u /* hardware codes, the first one in the low digit */
#define TX_RATE_COUNT  4u
#define TX_RATE_FAR    0x0Bu
#define TX_ACK_TIME_US 60u
#define TX_ATTEMPTS    16u
#define TX_LIMIT_US    120000u
#define FRAME_RETRY    0x08

#define EFUSE_MAC_LOW_REG  0x3FF5A004u
#define EFUSE_MAC_HIGH_REG 0x3FF5A008u

#define BUFFER_BYTES 1600u
#define BUFFERS      5u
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
 * @brief Start of the module's data; the layout must match radioEntry in radio/radioModule.c.
 * @author Érick Radmann
 */
struct RadioEntry {
    u32 start;
    u32 setChannel;
    u8* receiveMemory;
    u32 receiveBytes;
    u32 adjustPower;
};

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

static bool started;
static Descriptor* chainFirst;
static Descriptor* chainLast;

#define ENTRY ((const RadioEntry*)DATA_START)

/**
 * @brief Loads the radio module from flash into the memory reserved for it.
 * @return nullptr, or the reason it failed
 * @author Érick Radmann
 */
static const char* loadModule() {
    u32 header[4]; /* magic, CRC, code bytes, data bytes */
    FlashDriver::read(MODULE_ADDRESS, (u8*)header, sizeof(header));
    if (header[0] != MODULE_MAGIC || header[2] > CODE_MAX || header[3] > DATA_MAX || (header[2] | header[3]) % 4 != 0) {
        return "no radio module in flash (run: make flash-radio)";
    }
    for (u32 at = 0; at < DATA_MAX; at += 4) writeReg32(DATA_START + at, 0);

    u32 crc = crc32(0, &header[2], 8);
    u32 block[64];
    u32 total = header[2] + header[3];
    for (u32 at = 0; at < total; at += sizeof(block)) {
        u32 n = total - at < sizeof(block) ? total - at : sizeof(block);
        FlashDriver::read(MODULE_ADDRESS + sizeof(header) + at, (u8*)block, n);
        crc = crc32(crc, block, n);
        for (u32 i = 0; i < n; i += 4) { /* IRAM only accepts 32-bit writes */
            u32 offset = at + i;
            writeReg32(offset < header[2] ? CODE_START + offset : DATA_START + offset - header[2], block[i / 4]);
        }
    }
    __asm__ volatile("isync");
    if (crc != header[1] || ENTRY->receiveBytes < BUFFERS * (BUFFER_BYTES + sizeof(Descriptor))) {
        return "radio module is corrupted (run: make flash-radio)";
    }
    return nullptr;
}

/**
 * @brief Gives the MAC an empty chain with every receive buffer.
 * @author Érick Radmann
 */
static void setupReceive() {
    Descriptor* descriptors = (Descriptor*)(ENTRY->receiveMemory + BUFFERS * BUFFER_BYTES);
    for (u32 i = 0; i < BUFFERS; i++) {
        descriptors[i] = { BUFFER_BYTES, BUFFER_BYTES, 0, 0, 1, ENTRY->receiveMemory + i * BUFFER_BYTES,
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
    windowedCallAsm(ENTRY->setChannel, channel);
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
    const char* problem = loadModule();
    if (problem != nullptr) return problem;
    u32 begin = ClockDriver::micros();
    /* shortcut: blocks core 0 for 60 ms, so bytes arriving on the UART may be lost; save the calibration in flash if it matters */
    s32 error = windowedCallAsm(ENTRY->start, 0);
    if (error != 0) return "the radio did not start";
    KernelLog::Line("wifi") << "radio calibrated in " << (ClockDriver::micros() - begin) / 1000 << " ms";
    setupReceive();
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
    }
    bool ok = done && (readReg32(TX_RESULT_REG) & TX_RESULT_ERROR) == 0;
    writeReg32(TX_START_REG, 0);
    return ok;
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
        ok = transmitOnce(&d, length + 4, wantAck, readReg32(RNG_DATA_REG) & (window - 1),
                          wantAck ? TX_RATES >> attempt % TX_RATE_COUNT * 4 & 0xF : TX_RATE_FAR);
        frame[1] |= FRAME_RETRY;
    }
    if (count++ % 4 == 0) windowedCallAsm(ENTRY->adjustPower, 0);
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
