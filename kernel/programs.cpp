/**
 * @file programs.cpp
 * @brief Mapping of the programs in flash (API documented in programs.h).
 * @author Érick Radmann
 */

#include "programs.h"
#include "crc32.h"
#include "flashDriver.h"
#include "hwRegs.h"
#include "spinlock.h"

#define PAGE_SIZE        0x10000u
#define MMU_TABLE        0x3FF10000u
#define MMU_ENTRIES      256u
#define MMU_INVALID      0x100u
#define MMU_FIRST_CODE   77u /* entry of CODE_START; the one of CONST_START is 0 */
#define CODE_START       0x400D0000u
#define CONST_START      0x3F400000u

#define CACHE_CTRL_REG   (DR_REG_DPORT_BASE + 0x40)
#define CACHE_ENABLE     (1u << 3)
#define CACHE_FLUSH      (1u << 4)
#define CACHE_FLUSH_DONE (1u << 5)
#define CACHE_CTRL1_REG  (DR_REG_DPORT_BASE + 0x44)
#define CACHE_MASK_ALL   0x3Fu
#define CACHE_MASK_CODE  (1u << 0) /* called IRAM0 in the manual */
#define CACHE_MASK_CONST (1u << 4)
#define SPI0_CLOCK_REG   0x3FF43018u
#define SPI0_CLOCK_40MHZ ((1u << 12) | 1u) /* the ROM leaves it at 20 */

/**
 * @brief Identity of the programs, filled in by the Makefile after linking.
 * @author Érick Radmann
 */
struct Identity {
    u32 length;
    u32 crc;
};
__attribute__((section(".programsId"), used)) static volatile Identity identity = { 1, 0 };

extern u32 _programsConstPages;

/**
 * @brief Stops the cache; until openCache nothing may run from flash.
 * @author Érick Radmann
 */
static void closeCache() { clearRegBits(CACHE_CTRL_REG, CACHE_ENABLE | CACHE_FLUSH); }

/**
 * @brief Empties the cache and turns it on, for code and constants.
 * @author Érick Radmann
 */
static void openCache() {
    setRegBits(CACHE_CTRL_REG, CACHE_FLUSH);
    while ((readReg32(CACHE_CTRL_REG) & CACHE_FLUSH_DONE) == 0) {
    }
    clearRegBits(CACHE_CTRL_REG, CACHE_FLUSH);
    setRegBits(CACHE_CTRL1_REG, CACHE_MASK_ALL);
    clearRegBits(CACHE_CTRL1_REG, CACHE_MASK_CODE | CACHE_MASK_CONST);
    setRegBits(CACHE_CTRL_REG, CACHE_ENABLE);
    __asm__ volatile("memw; isync");
}

u32 Programs::sizeBytes() { return identity.length; }

bool Programs::map() {
    u8 chunk[64];
    u32 length = identity.length, crc = 0;
    for (u32 at = 0; at < length; at += sizeof(chunk)) {
        u32 n = length - at < sizeof(chunk) ? length - at : sizeof(chunk);
        FlashDriver::read(FLASH_ADDRESS + at, chunk, n);
        crc = crc32(crc, chunk, n);
    }
    if (crc != identity.crc) return false;

    closeCache();
    writeReg32(SPI0_CLOCK_REG, SPI0_CLOCK_40MHZ);
    u32 constPages = (u32)&_programsConstPages, pages = (length + PAGE_SIZE - 1) / PAGE_SIZE;
    for (u32 entry = 0; entry < MMU_ENTRIES; entry++) {
        u32 page = entry < constPages ? entry : entry - MMU_FIRST_CODE + constPages;
        bool isUsed = page < pages && (entry < constPages || entry >= MMU_FIRST_CODE);
        writeReg32(MMU_TABLE + 4 * entry, isUsed ? FLASH_ADDRESS / PAGE_SIZE + page : MMU_INVALID);
    }
    openCache();
    return true;
}

void Programs::mapPages(u32 address, u32 flashAddress, u32 pages) {
    u32 state = disableIrqReturnState();
    u32 entry = address >= CODE_START ? MMU_FIRST_CODE + (address - CODE_START) / PAGE_SIZE : (address - CONST_START) / PAGE_SIZE;
    closeCache();
    for (u32 i = 0; i < pages; i++) writeReg32(MMU_TABLE + 4 * (entry + i), flashAddress / PAGE_SIZE + i);
    openCache();
    restoreIrqState(state);
}
