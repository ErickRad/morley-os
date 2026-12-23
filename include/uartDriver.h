/**
 * @file uartDriver.h
 * @brief Driver da UART0.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Entrada e saida pela UART0, por polling.
 * @author Érick Radmann
 */
class UartDriver {
public:
    /**
     * @brief Configura a UART em 8N1.
     * @param baudRate velocidade em bits por segundo; 0 usa 115200
     * @author Érick Radmann
     */
    static void init(u32 baudRate);

    /**
     * @brief Envia um caractere, esperando espaco na FIFO.
     * @param c caractere
     * @author Érick Radmann
     */
    static void putChar(char c);
    /**
     * @brief Envia um texto.
     * @param str texto terminado em zero
     * @author Érick Radmann
     */
    static void putString(const char* str);
    /**
     * @brief Envia um texto e uma quebra de linha.
     * @param str texto terminado em zero
     * @author Érick Radmann
     */
    static void putStringLine(const char* str);
    /**
     * @brief Envia um numero em decimal.
     * @param value valor
     * @author Érick Radmann
     */
    static void putU32(u32 value);
    /**
     * @brief Envia um numero em hexadecimal, com 8 digitos.
     * @param value valor
     * @author Érick Radmann
     */
    static void putU32Hex(u32 value);
    /**
     * @brief Envia um numero com sinal.
     * @param value valor
     * @author Érick Radmann
     */
    static void putS32(s32 value);

    /**
     * @brief Le um caractere sem esperar.
     *
     * leitura nao bloqueante: retorna false se nao ha byte disponivel
     * @param outChar recebe o caractere
     * @return false se nao havia nada
     * @author Érick Radmann
     */
    static bool tryGetChar(char* outChar);

    /**
     * @brief Le um caractere, esperando ate chegar.
     *
     * leitura bloqueante (espera ativa)
     * @return caractere lido
     * @author Érick Radmann
     */
    static char getCharBlocking();

    /**
     * @brief Passa os bytes recebidos da FIFO para o buffer.
     * 
     * Chamado pelo tick do core 0: a FIFO de 128 bytes leva 11 ms para encher.
     * @author Érick Radmann
     */
    static void pollReceive();

    /**
     * @brief Envia um byte mesmo com a saida silenciada.
     * @param byte valor a enviar
     * @author Érick Radmann
     */
    static void putRaw(u8 byte);

    /**
     * @brief Silencia a saida de texto, para que outras threads nao interfiram no SSH.
     * @param mute true para silenciar
     * @author Érick Radmann
     */
    static void setMuted(bool mute);

private:
    static volatile bool muted;
    static u32 uartBase;
};
