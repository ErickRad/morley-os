/**
 * @file flashDriver.cpp
 * @brief Flash driver implementation (API documented in flashDriver.h).
 * @author Érick Radmann
 */

#include "flashDriver.h"
#include "hwRegs.h"
#include "scheduler.h"

/* SPI1 registers (spi_reg.h from ESP-IDF) */
#define SPI1_BASE       0x3FF42000
#define SPI_CMD         (SPI1_BASE + 0x00)
#define SPI_ADDR        (SPI1_BASE + 0x04)
#define SPI_CTRL        (SPI1_BASE + 0x08)
#define SPI_CLOCK       (SPI1_BASE + 0x18)
#define SPI_USER        (SPI1_BASE + 0x1C)
#define SPI_USER1       (SPI1_BASE + 0x20)
#define SPI_USER2       (SPI1_BASE + 0x24)
#define SPI_MOSI_DLEN   (SPI1_BASE + 0x28)
#define SPI_MISO_DLEN   (SPI1_BASE + 0x2C)
#define SPI_PIN         (SPI1_BASE + 0x34)
#define SPI_SLAVE       (SPI1_BASE + 0x38)
#define SPI_W0          (SPI1_BASE + 0x80)

#define SPI_USR_START   (1u << 18)
#define SPI_CTRL_WP     (1u << 21)
#define SPI_USER_CMD    (1u << 31)
#define SPI_USER_ADDR   (1u << 30)
#define SPI_USER_MISO   (1u << 28)
#define SPI_USER_MOSI   (1u << 27)
#define SPI_USER_CS     (3u << 4)   /* CS_SETUP and CS_HOLD */

#define FLASH_READ      0x3B        /* fast read, dual output: 8 dummy cycles */
#define SPI_CTRL_DUAL   ((1u << 13) | (1u << 14)) /* FASTRD_MODE and FREAD_DUAL */
#define SPI_USER_DUMMY  (1u << 29)
#define FLASH_WRITE_EN  0x06
#define FLASH_STATUS    0x05
#define FLASH_PROGRAM   0x02
#define FLASH_ERASE_4K  0x20
#define FLASH_ID        0x9F
#define FIFO_BYTES      64u
#define PAGE_BYTES      256u

static constexpr u32 NO_ADDRESS = 0xFFFFFFFF;

/**
 * @brief Runs one SPI command.
 * @param command command code
 * @param address address, or NO_ADDRESS
 * @param out bytes to send, or nullptr
 * @param in where to store the bytes read, or nullptr
 * @param length bytes to send or read (up to 64)
 * @author Érick Radmann
 */
static void transfer(u32 command, u32 address, const u8* out, u8* in, u32 length) {
    u32 user = SPI_USER_CMD | SPI_USER_CS;
    if (address != NO_ADDRESS) {
        user |= SPI_USER_ADDR;
        writeReg32(SPI_ADDR, address << 8); /* 24 bits, left aligned */
        writeReg32(SPI_USER1, 23u << 26);
    }
    if (out != nullptr) {
        user |= SPI_USER_MOSI;
        writeReg32(SPI_MOSI_DLEN, length * 8 - 1);
        for (u32 i = 0; i < length; i += 4) {
            u32 word = 0;
            for (u32 j = 0; j < 4 && i + j < length; j++) word |= (u32)out[i + j] << (8 * j);
            writeReg32(SPI_W0 + i, word);
        }
    }
    if (in != nullptr) {
        user |= SPI_USER_MISO;
        writeReg32(SPI_MISO_DLEN, length * 8 - 1);
    }
    writeReg32(SPI_USER2, (7u << 28) | command);
    writeReg32(SPI_USER, user);
    writeReg32(SPI_CMD, SPI_USR_START);
    while (readReg32(SPI_CMD) & SPI_USR_START) {
    }
    if (in != nullptr) {
        for (u32 i = 0; i < length; i++) in[i] = (u8)(readReg32(SPI_W0 + (i & ~3u)) >> (8 * (i & 3)));
    }
}

/**
 * @brief Waits for the flash to finish writing or erasing.
 * @return false after 3 seconds
 * @author Érick Radmann
 */
static bool waitIdle() {
    u32 start = Scheduler::currentTick();
    u8 status;
    do {
        transfer(FLASH_STATUS, NO_ADDRESS, nullptr, &status, 1);
        if ((status & 1) == 0) return true;
    } while (Scheduler::currentTick() - start < 3 * KERNEL_TICK_HZ);
    return false;
}

static u32 capacity = 0;

u32 FlashDriver::sizeBytes() {
    return capacity;
}

bool FlashDriver::init() {
    /* GPIO6-11 on function 1 (flash SPI), with input and pull-up */
    static const u8 pads[] = { 0x60, 0x64, 0x68, 0x54, 0x58, 0x5C };
    for (u8 pad : pads) {
        writeReg32(DR_REG_IO_MUX_BASE + pad, (1u << 12) | (2u << 10) | (1u << 9) | (1u << 8));
    }
    while (readReg32(SPI_CMD) != 0) {
    }
    writeReg32(SPI_SLAVE, 0);
    writeReg32(SPI_CTRL, SPI_CTRL_WP);                      /* 1 bit per clock */
    writeReg32(SPI_CLOCK, (1u << 12) | 1u);                 /* APB / 2 = 40 MHz */
    writeReg32(SPI_PIN, (1u << 1) | (1u << 2));             /* CS0 only */

    u8 id[3];
    transfer(FLASH_ID, NO_ADDRESS, nullptr, id, 3);
    bool ok = id[0] != 0x00 && id[0] != 0xFF && id[2] >= 0x16 && id[2] < 0x20; /* 2^0x16 = 4 MB */
    capacity = ok ? 1u << id[2] : 0;
    return ok;
}

void FlashDriver::read(u32 address, u8* out, u32 length) {
    Scheduler::setFlashBusy(true);
    writeReg32(SPI_CTRL, SPI_CTRL_WP | SPI_CTRL_DUAL);
    writeReg32(SPI_USER1, (23u << 26) | 7u);
    writeReg32(SPI_USER2, (7u << 28) | FLASH_READ);
    writeReg32(SPI_USER, SPI_USER_CMD | SPI_USER_CS | SPI_USER_ADDR | SPI_USER_DUMMY | SPI_USER_MISO);
    writeReg32(SPI_MISO_DLEN, FIFO_BYTES * 8 - 1);
    while (length > 0) {
        u32 n = length < FIFO_BYTES ? length : FIFO_BYTES;
        if (n < FIFO_BYTES) writeReg32(SPI_MISO_DLEN, n * 8 - 1);
        writeReg32(SPI_ADDR, address << 8);
        writeReg32(SPI_CMD, SPI_USR_START);
        while (readReg32(SPI_CMD) & SPI_USR_START) {
        }
        if (((u32)out & 3) == 0 && (n & 3) == 0) {
            for (u32 i = 0; i < n; i += 4) *(u32*)(out + i) = readReg32(SPI_W0 + i);
        } else {
            for (u32 i = 0; i < n; i++) out[i] = (u8)(readReg32(SPI_W0 + (i & ~3u)) >> (8 * (i & 3)));
        }
        address += n;
        out += n;
        length -= n;
    }
    writeReg32(SPI_CTRL, SPI_CTRL_WP);
    Scheduler::setFlashBusy(false);
}

bool FlashDriver::eraseSector(u32 address) {
    Scheduler::setFlashBusy(true);
    transfer(FLASH_WRITE_EN, NO_ADDRESS, nullptr, nullptr, 0);
    transfer(FLASH_ERASE_4K, address & ~(SECTOR_SIZE - 1), nullptr, nullptr, 0);
    bool ok = waitIdle();
    Scheduler::setFlashBusy(false);
    return ok;
}

bool FlashDriver::write(u32 address, const u8* data, u32 length) {
    Scheduler::setFlashBusy(true);
    bool ok = true;
    while (ok && length > 0) {
        /* one write cannot cross a page boundary */
        u32 n = PAGE_BYTES - address % PAGE_BYTES;
        if (n > FIFO_BYTES) n = FIFO_BYTES;
        if (n > length) n = length;
        transfer(FLASH_WRITE_EN, NO_ADDRESS, nullptr, nullptr, 0);
        transfer(FLASH_PROGRAM, address, data, nullptr, n);
        ok = waitIdle();
        address += n;
        data += n;
        length -= n;
    }
    Scheduler::setFlashBusy(false);
    return ok;
}
