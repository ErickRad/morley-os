/**
 * @file uartDriver.cpp
 * @brief UART implementation (API documented in uartDriver.h).
 * @author Érick Radmann
 */

#include "uartDriver.h"
#include "hwRegs.h"

u32 UartDriver::uartBase = DR_REG_UART_BASE;
volatile bool UartDriver::muted = false;

/* one producer (core 0 tick) and one consumer (shell thread, on the same core) */
#define RX_BUFFER_SIZE 4096u
static volatile u8 rxBuffer[RX_BUFFER_SIZE];
static volatile u32 rxWritten = 0;
static volatile u32 rxRead = 0;

#define UART_FIFO_CAPACITY 128u

/**
 * @brief Bytes waiting to be sent.
 * @param base peripheral base address
 * @return output FIFO fill level
 * @author Érick Radmann
 */
static inline u32 txFifoCount(u32 base) {
    return (readReg32(UART_STATUS_REG(base)) >> UART_STATUS_TXFIFO_CNT_SHIFT)
           & UART_STATUS_TXFIFO_CNT_MASK;
}

/**
 * @brief Bytes received and not read yet.
 * @param base peripheral base address
 * @return input FIFO fill level
 * @author Érick Radmann
 */
static inline u32 rxFifoCount(u32 base) {
    return (readReg32(UART_STATUS_REG(base)) >> UART_STATUS_RXFIFO_CNT_SHIFT)
           & UART_STATUS_RXFIFO_CNT_MASK;
}

void UartDriver::waitTransmitDone() {
    /* TXFIFO_CNT and ST_UTX_OUT both zero */
    while (readReg32(UART_STATUS_REG(uartBase)) & 0x0FFF0000u) {
    }
}

void UartDriver::init(u32 baudRate) {
    if (baudRate == 0) {
        baudRate = 115200;
    }

    writeReg32(UART_CLKDIV_REG(uartBase), (APB_CLK_FREQ_HZ / baudRate) & 0xFFFFF);

    /* 8N1: BIT_NUM=3 (bits 3:2), STOP_BIT_NUM=1 (bits 5:4), APB clock (bit 27) */
    writeReg32(UART_CONF0_REG(uartBase), (3u << 2) | (1u << 4) | (1u << 27));

    /* Clear interrupts */
    writeReg32(UART_INT_CLR_REG(uartBase), 0xFFFFFFFF);
}

void UartDriver::putRaw(u8 byte) {
    // Wait for room in the FIFO (the count must be below its capacity)
    while (txFifoCount(uartBase) > 125) {
    }

    writeReg32(UART_FIFO_REG(uartBase), byte);
}

void UartDriver::putChar(char c) {
    if (!muted) putRaw((u8)c);
}

void UartDriver::setMuted(bool mute) {
    muted = mute;
}

void UartDriver::pollReceive() {
    while (rxFifoCount(uartBase) > 0 && rxWritten - rxRead < RX_BUFFER_SIZE) {
        rxBuffer[rxWritten % RX_BUFFER_SIZE] = (u8)readReg32(UART_FIFO_REG(uartBase));
        rxWritten = rxWritten + 1;
    }
}

void UartDriver::putString(const char* str) {
    if (str == nullptr) {
        return;
    }

    // Explicit version, to avoid optimization problems
    for (u32 i = 0; str[i] != '\0'; i++) {
        putChar(str[i]);
    }
}

void UartDriver::putStringLine(const char* str) {
    putString(str);
    putChar('\r');
    putChar('\n');
}

void UartDriver::putU32(u32 value) {
    char buffer[11];
    int index = 10;

    buffer[index] = '\0';

    if (value == 0) {
        putChar('0');
        return;
    }

    while (value > 0 && index > 0) {
        index--;
        buffer[index] = (char)('0' + (value % 10));
        value /= 10;
    }

    putString(&buffer[index]);
}

void UartDriver::putS32(s32 value) {
    if (value < 0) {
        putChar('-');
        putU32((u32)(-value));
    } else {
        putU32((u32)value);
    }
}

void UartDriver::putU32Hex(u32 value) {
    const char* hexDigits = "0123456789ABCDEF";
    char buffer[9];

    buffer[8] = '\0';

    for (int index = 7; index >= 0; index--) {
        buffer[index] = hexDigits[value & 0xF];
        value >>= 4;
    }

    putString("0x");
    putString(buffer);
}

bool UartDriver::tryGetChar(char* outChar) {
    if (rxRead == rxWritten) {
        return false;
    }

    *outChar = (char)rxBuffer[rxRead % RX_BUFFER_SIZE];
    rxRead = rxRead + 1;

    return true;
}

char UartDriver::getCharBlocking() {
    char c;

    while (!tryGetChar(&c)) {
    }

    return c;
}