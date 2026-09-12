#include "uartDriver.h"
#include "hwRegs.h"

u32 UartDriver::uartBase = DR_REG_UART_BASE;

#define APB_CLK_FREQ_HZ 80000000u
#define UART_FIFO_CAPACITY 128u

static inline u32 txFifoCount(u32 base) {
    return (readReg32(UART_STATUS_REG(base)) >> UART_STATUS_TXFIFO_CNT_SHIFT)
           & UART_STATUS_TXFIFO_CNT_MASK;
}

static inline u32 rxFifoCount(u32 base) {
    return (readReg32(UART_STATUS_REG(base)) >> UART_STATUS_RXFIFO_CNT_SHIFT)
           & UART_STATUS_RXFIFO_CNT_MASK;
}

void UartDriver::init(u32 baudRate) {
    if (baudRate == 0) {
        baudRate = 115200;
    }

    /* Reset UART */
    writeReg32(UART_CONF0_REG(uartBase), 0);

    /* Configurar baud rate */
    u32 clkdiv = APB_CLK_FREQ_HZ / baudRate;
    writeReg32(UART_CLKDIV_REG(uartBase), clkdiv & 0xFFFFF);

    /* Habilitar FIFO e configurações básicas
     * UART_CONF0[19:0] = TX/RX FIFO controls
     * UART_CONF0[28] = TX FIFO Reset
     * UART_CONF0[27] = RX FIFO Reset */
    u32 conf0 = readReg32(UART_CONF0_REG(uartBase));
    conf0 |= (1u << 28) | (1u << 27);  /* Reset TX/RX FIFOs */
    writeReg32(UART_CONF0_REG(uartBase), conf0);

    /* Limpar interrupções */
    writeReg32(UART_INT_CLR_REG(uartBase), 0xFFFFFFFF);
}

void UartDriver::putChar(char c) {
    // Aguarda FIFO ter espaço (conta deve estar abaixo da capacidade)
    while (txFifoCount(uartBase) > 125) {
    }

    writeReg32(UART_FIFO_REG(uartBase), (u32)(u8)c);
}

void UartDriver::putString(const char* str) {
    if (str == nullptr) {
        return;
    }

    // Versão explícita para evitar problemas de otimização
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
    if (rxFifoCount(uartBase) == 0) {
        return false;
    }

    u32 data = readReg32(UART_FIFO_REG(uartBase));
    *outChar = (char)(data & 0xFF);

    return true;
}

char UartDriver::getCharBlocking() {
    char c;

    while (!tryGetChar(&c)) {
    }

    return c;
}