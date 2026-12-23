/**
 * @file flashDriver.cpp
 * @brief Implementacao do driver da flash (API documentada em flashDriver.h).
 * @author Érick Radmann
 */

#include "flashDriver.h"
#include "hwRegs.h"
#include "scheduler.h"

/* registradores do SPI1 (spi_reg.h do ESP-IDF) */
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
#define SPI_USER_CS     (3u << 4)   /* CS_SETUP e CS_HOLD */

#define FLASH_READ      0x03
#define FLASH_WRITE_EN  0x06
#define FLASH_STATUS    0x05
#define FLASH_PROGRAM   0x02
#define FLASH_ERASE_4K  0x20
#define FLASH_ID        0x9F
#define FIFO_BYTES      64u
#define PAGE_BYTES      256u

static constexpr u32 NO_ADDRESS = 0xFFFFFFFF;

/**
 * @brief Executa um comando SPI.
 * @param command codigo do comando
 * @param address endereco, ou NO_ADDRESS
 * @param out bytes a enviar, ou nullptr
 * @param in destino da leitura, ou nullptr
 * @param length bytes a enviar ou ler (ate 64)
 * @author Érick Radmann
 */
static void transfer(u32 command, u32 address, const u8* out, u8* in, u32 length) {
    u32 user = SPI_USER_CMD | SPI_USER_CS;
    if (address != NO_ADDRESS) {
        user |= SPI_USER_ADDR;
        writeReg32(SPI_ADDR, address << 8); /* 24 bits, alinhados a esquerda */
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
 * @brief Espera a flash terminar de gravar ou apagar.
 * @return false depois de 3 segundos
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

bool FlashDriver::init() {
    /* GPIO6-11 na funcao 1 (SPI da flash), com entrada e pull-up */
    static const u8 pads[] = { 0x60, 0x64, 0x68, 0x54, 0x58, 0x5C };
    for (u8 pad : pads) {
        writeReg32(DR_REG_IO_MUX_BASE + pad, (1u << 12) | (2u << 10) | (1u << 9) | (1u << 8));
    }
    while (readReg32(SPI_CMD) != 0) {
    }
    writeReg32(SPI_SLAVE, 0);
    writeReg32(SPI_CTRL, SPI_CTRL_WP);                      /* 1 bit por clock */
    writeReg32(SPI_CLOCK, (3u << 12) | (1u << 6) | 3u);     /* APB / 4 */
    writeReg32(SPI_PIN, (1u << 1) | (1u << 2));             /* so CS0 */

    u8 id[3];
    transfer(FLASH_ID, NO_ADDRESS, nullptr, id, 3);
    return id[0] != 0x00 && id[0] != 0xFF && id[2] >= 0x16; /* 2^0x16 = 4 MB */
}

void FlashDriver::read(u32 address, u8* out, u32 length) {
    while (length > 0) {
        u32 n = length < FIFO_BYTES ? length : FIFO_BYTES;
        transfer(FLASH_READ, address, nullptr, out, n);
        address += n;
        out += n;
        length -= n;
    }
}

bool FlashDriver::eraseSector(u32 address) {
    transfer(FLASH_WRITE_EN, NO_ADDRESS, nullptr, nullptr, 0);
    transfer(FLASH_ERASE_4K, address & ~(SECTOR_SIZE - 1), nullptr, nullptr, 0);
    return waitIdle();
}

bool FlashDriver::write(u32 address, const u8* data, u32 length) {
    while (length > 0) {
        /* uma gravacao nao pode cruzar o limite da pagina */
        u32 n = PAGE_BYTES - address % PAGE_BYTES;
        if (n > FIFO_BYTES) n = FIFO_BYTES;
        if (n > length) n = length;
        transfer(FLASH_WRITE_EN, NO_ADDRESS, nullptr, nullptr, 0);
        transfer(FLASH_PROGRAM, address, data, nullptr, n);
        if (!waitIdle()) return false;
        address += n;
        data += n;
        length -= n;
    }
    return true;
}
