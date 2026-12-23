/**
 * @file uartDriver.h
 * @brief UART0 driver.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Input and output through UART0, by polling.
 * @author Érick Radmann
 */
class UartDriver {
public:
    /**
     * @brief Waits until everything queued has left the chip.
     * @author Érick Radmann
     */
    static void waitTransmitDone();

    /**
     * @brief Configures the UART as 8N1.
     * @param baudRate speed in bits per second; 0 uses 115200
     * @author Érick Radmann
     */
    static void init(u32 baudRate);

    /**
     * @brief Sends a character, waiting for room in the FIFO.
     * @param c character
     * @author Érick Radmann
     */
    static void putChar(char c);
    /**
     * @brief Sends a string.
     * @param str zero-terminated text
     * @author Érick Radmann
     */
    static void putString(const char* str);
    /**
     * @brief Sends a string and a line break.
     * @param str zero-terminated text
     * @author Érick Radmann
     */
    static void putStringLine(const char* str);
    /**
     * @brief Sends a number in decimal.
     * @param value value
     * @author Érick Radmann
     */
    static void putU32(u32 value);
    /**
     * @brief Sends a number in hexadecimal, with 8 digits.
     * @param value value
     * @author Érick Radmann
     */
    static void putU32Hex(u32 value);
    /**
     * @brief Sends a signed number.
     * @param value value
     * @author Érick Radmann
     */
    static void putS32(s32 value);

    /**
     * @brief Reads a character without waiting.
     *
     * non-blocking read: returns false if no byte is available
     * @param outChar receives the character
     * @return false if there was nothing
     * @author Érick Radmann
     */
    static bool tryGetChar(char* outChar);

    /**
     * @brief Reads a character, waiting until one arrives.
     *
     * blocking read (busy wait)
     * @return character read
     * @author Érick Radmann
     */
    static char getCharBlocking();

    /**
     * @brief Moves received bytes from the FIFO to the buffer.
     * 
     * Called by the core 0 tick: the 128-byte FIFO takes 11 ms to fill.
     * @author Érick Radmann
     */
    static void pollReceive();

    /**
     * @brief Sends a byte even when output is muted.
     * @param byte value to send
     * @author Érick Radmann
     */
    static void putRaw(u8 byte);

    /**
     * @brief Mutes text output, so other threads do not interfere with SSH.
     * @param mute true to mute
     * @author Érick Radmann
     */
    static void setMuted(bool mute);

private:
    static volatile bool muted;
    static u32 uartBase;
};
