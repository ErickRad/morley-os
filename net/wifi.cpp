/**
 * @file wifi.cpp
 * @brief Wi-Fi receiver implementation (API documented in wifi.h).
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
#define MODULE_MAGIC   0x3146524Du /* "MRF1" */
#define CODE_START     0x40094400u /* must match radio/radio.ld */
#define CODE_MAX       0xBC00u
#define DATA_START     0x3FFFAC00u
#define DATA_MAX       0x3400u

/* MAC registers, from esp32-open-mac */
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

/**
 * @brief Start of the module's data; the layout must match radioEntry in radio/radioModule.c.
 * @author Érick Radmann
 */
struct RadioEntry {
    u32 start;
    u32 setChannel;
    u8* receiveMemory;
    u32 receiveBytes;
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

    u32 low = readReg32(EFUSE_MAC_LOW_REG), high = readReg32(EFUSE_MAC_HIGH_REG); /* stored in reverse order */
    writeReg32(MAC_ADDRESS_LOW_REG, (high >> 8 & 0xFF) | (high & 0xFF) << 8 | (low >> 24) << 16 | (low >> 16 & 0xFF) << 24);
    writeReg32(MAC_ADDRESS_HIGH_REG, (low >> 8 & 0xFF) | (low & 0xFF) << 8);
    writeReg32(MAC_MASK_LOW_REG, 0xFFFFFFFFu);
    writeReg32(MAC_MASK_HIGH_REG, 0xFFFFu | MAC_FILTER_ENABLE);
    setRegBits(RX_POLICY_REG, RX_POLICY_ALL_BEACONS);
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

/**
 * @brief Loads, calibrates and starts the radio once.
 * @return nullptr, or the reason it failed
 * @author Érick Radmann
 */
static const char* start() {
    if (started) return nullptr;
    const char* problem = loadModule();
    if (problem != nullptr) return problem;
    u32 begin = ClockDriver::micros();
    /* shortcut: blocks core 0 for 60 ms, so bytes arriving on the UART may be lost; save the calibration in flash if it matters */
    s32 error = windowedCallAsm(ENTRY->start, 0);
    if (error != 0) return "the radio did not start";
    KernelLog::Line("wifi") << "radio calibrated in " << (ClockDriver::micros() - begin) / 1000 << " ms, receive only";
    setupReceive();
    started = true;
    return nullptr;
}

/**
 * @brief Reads one beacon or probe response.
 * @param frame 802.11 frame, without its checksum; untrusted
 * @param length frame bytes
 * @param n receives the network, except for its signal
 * @return false if the frame is of another type or malformed
 * @author Érick Radmann
 */
static bool parseBeacon(const u8* frame, u32 length, Wifi::Network* n) {
    if (length < BEACON_TAGS_OFFSET || (frame[0] != FRAME_BEACON && frame[0] != FRAME_PROBE_RESPONSE)) return false;
    for (u32 i = 0; i < 6; i++) n->bssid[i] = frame[16 + i];
    n->secured = (frame[34] & 0x10) != 0; /* privacy bit */
    n->channel = 0;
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

const char* Wifi::scan(Network* networks, u32 capacity, u32* count) {
    *count = 0;
    const char* problem = start();
    if (problem != nullptr) return problem;
    /* frames left from the previous scan are old; new ones cannot keep this loop busy for long */
    for (u32 i = 0; i < BUFFERS; i++) {
        Descriptor* old = takeFrame();
        if (old != nullptr) recycle(old);
    }
    for (u32 channel = 1; channel <= CHANNELS; channel++) {
        windowedCallAsm(ENTRY->setChannel, channel);
        for (u32 waited = 0; waited < LISTEN_MS; waited += 5) {
            Scheduler::sleepTicks(5);
            for (Descriptor* d = takeFrame(); d != nullptr; d = takeFrame()) {
                const u32* info = (const u32*)d->data;
                u32 length = info[6] & 0xFFF; /* includes the 4-byte checksum */
                Network n;
                if (length >= 4 && length - 4 + RX_INFO_BYTES <= d->length &&
                    parseBeacon(d->data + RX_INFO_BYTES, length - 4, &n)) {
                    s32 signal = (s32)(s8)info[0] - RSSI_OFFSET;
                    n.rssi = signal < -127 ? -127 : signal > -1 ? -1 : (s8)signal;
                    remember(networks, capacity, count, n);
                }
                recycle(d);
            }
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
