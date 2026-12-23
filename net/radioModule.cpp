/**
 * @file radioModule.cpp
 * @brief Loader of the radio modules (API documented in radioModule.h).
 * @author Érick Radmann
 */

#include "radioModule.h"
#include "crc32.h"
#include "flashDriver.h"
#include "hwRegs.h"
#include "programs.h"

/* addresses must match the Makefile */
#define WIFI_ADDRESS      0x2A0000u
#define BLUETOOTH_ADDRESS 0x2C0000u
#define MODULE_MAGIC      0x3246524Du /* "MRF2" */
#define CODE_START        0x40094400u /* must match radio/radio.ld and radio/bluetooth.ld */
#define CODE_MAX          0xBC00u
#define DATA_MAX          0x3400u

/* the Bluetooth module also has a part that runs from flash: 64 KB for constants and 128 KB for code */
#define FLASH_PART        (BLUETOOTH_ADDRESS + 0x10000u)
#define FLASH_PART_MAX    0x30000u
#define FLASH_PART_ID     (FLASH_PART - 8u) /* its length and CRC */

static volatile RadioModule::User current = RadioModule::User::Nobody;

/**
 * @brief Checks the part that runs from flash, and makes it visible to the processor.
 * @return false if it is corrupted
 * @author Érick Radmann
 */
static bool mapFlashPart() {
    u32 id[2], crc = 0;
    FlashDriver::read(FLASH_PART_ID, (u8*)id, sizeof(id));
    if (id[0] > FLASH_PART_MAX) return false;
    u8 chunk[256];
    for (u32 at = 0; at < id[0]; at += sizeof(chunk)) {
        u32 n = id[0] - at < sizeof(chunk) ? id[0] - at : sizeof(chunk);
        FlashDriver::read(FLASH_PART + at, chunk, n);
        crc = crc32(crc, chunk, n);
    }
    if (crc != id[1]) return false;
    Programs::mapPages(0x3F500000u, FLASH_PART, 1);
    Programs::mapPages(0x40200000u, FLASH_PART + 0x10000u, 2);
    return true;
}

const char* RadioModule::load(User user) {
    if (current != User::Nobody) {
        return current == User::Bluetooth ? "Bluetooth is using the radio (run: bluetooth off)" : "Wi-Fi is using the radio";
    }
    bool isWifi = user == User::Wifi;
    u32 address = isWifi ? WIFI_ADDRESS : BLUETOOTH_ADDRESS;
    u32 header[4]; /* magic, CRC, code bytes, data bytes */
    FlashDriver::read(address, (u8*)header, sizeof(header));
    if (header[0] != MODULE_MAGIC || header[2] > CODE_MAX || header[3] > DATA_MAX || (header[2] | header[3]) % 4 != 0) {
        return isWifi ? "no radio module in flash (run: make flash-radio)" : "no Bluetooth module in flash (run: make flash-bluetooth)";
    }
    for (u32 at = 0; at < DATA_MAX; at += 4) writeReg32(DATA_START + at, 0);

    u32 crc = crc32(0, &header[2], 8);
    u32 block[64];
    u32 total = header[2] + header[3];
    for (u32 at = 0; at < total; at += sizeof(block)) {
        u32 n = total - at < sizeof(block) ? total - at : sizeof(block);
        FlashDriver::read(address + sizeof(header) + at, (u8*)block, n);
        crc = crc32(crc, block, n);
        for (u32 i = 0; i < n; i += 4) { /* IRAM only accepts 32-bit writes */
            u32 offset = at + i;
            writeReg32(offset < header[2] ? CODE_START + offset : DATA_START + offset - header[2], block[i / 4]);
        }
    }
    __asm__ volatile("isync");
    if (crc != header[1] || (!isWifi && !mapFlashPart())) {
        return isWifi ? "radio module is corrupted (run: make flash-radio)" : "Bluetooth module is corrupted (run: make flash-bluetooth)";
    }
    current = user;
    return nullptr;
}

void RadioModule::release() { current = User::Nobody; }
