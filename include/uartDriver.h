#pragma once

#include "kernelTypes.h"

class UartDriver {
public:
    static void init(u32 baudRate);

    static void putChar(char c);
    static void putString(const char* str);
    static void putStringLine(const char* str);
    static void putU32(u32 value);
    static void putU32Hex(u32 value);
    static void putS32(s32 value);

    /* leitura nao bloqueante: retorna false se nao ha byte disponivel */
    static bool tryGetChar(char* outChar);

    /* leitura bloqueante (espera ativa) */
    static char getCharBlocking();

private:
    static u32 uartBase;
};
