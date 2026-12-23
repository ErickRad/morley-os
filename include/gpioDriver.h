/**
 * @file gpioDriver.h
 * @brief Driver de GPIO.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Leitura e escrita digital dos pinos.
 * @author Érick Radmann
 */
class GpioDriver {
public:
    /**
     * @brief Resistor interno da entrada.
     * @author Érick Radmann
     */
    enum class Pull { None, Up, Down };

    /**
     * @brief Informa se o pino pode ser usado.
     *
     * false para pinos inexistentes, da flash (6-11) e da UART0 (1 e 3)
     * @param pin numero do GPIO
     * @return true se puder
     * @author Érick Radmann
     */
    static bool isUsable(u32 pin);
    /**
     * @brief Informa se o pino aceita saida.
     * @param pin numero do GPIO
     * @return true se aceitar
     * @author Érick Radmann
     */
    static bool isOutputCapable(u32 pin); /* 34-39 sao so entrada */
    /**
     * @brief Informa se este driver controla o pull do pino.
     * @param pin numero do GPIO
     * @return true se controlar
     * @author Érick Radmann
     */
    static bool isPullCapable(u32 pin);

    /**
     * @brief Configura o pino como entrada.
     * @param pin numero do GPIO
     * @param pull resistor interno
     * @author Érick Radmann
     */
    static void setInput(u32 pin, Pull pull);
    /**
     * @brief Define o nivel do pino.
     * @param pin numero do GPIO
     * @param high true para nivel alto
     * @author Érick Radmann
     */
    static void write(u32 pin, bool high); /* configura como saida */
    /**
     * @brief Le o nivel do pino.
     * @param pin numero do GPIO
     * @return true em nivel alto
     * @author Érick Radmann
     */
    static bool read(u32 pin);
};
