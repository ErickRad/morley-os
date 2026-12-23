/**
 * @file kernelLog.h
 * @brief Kernel log.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Kernel log: timestamped lines kept for the dmesg command, also shown on the console during boot.
 * @author Érick Radmann
 */
class KernelLog {
public:
    /**
     * @brief Severity of a log line.
     * @author Érick Radmann
     */
    enum class Level { Info, Warning, Error };

    /**
     * @brief One log line, written when it goes out of scope.
     * | Example: KernelLog::Line("heap") << 98304 << " bytes available";
     * @author Érick Radmann
     */
    class Line {
    public:
        /**
         * @brief Starts a line.
         * @param subsystem short name shown before the message
         * @param level severity; warnings and errors are tagged
         * @author Érick Radmann
         */
        explicit Line(const char* subsystem, Level level = Level::Info);
        /**
         * @brief Stores the line, and prints it during boot.
         * @author Érick Radmann
         */
        ~Line();
        /**
         * @brief Appends text.
         * @param text zero-terminated text
         * @return this line
         * @author Érick Radmann
         */
        Line& operator<<(const char* text);
        /**
         * @brief Appends a decimal number.
         * @param value number
         * @return this line
         * @author Érick Radmann
         */
        Line& operator<<(u32 value);
        Line(const Line&) = delete;
        Line& operator=(const Line&) = delete;

    private:
        /**
         * @brief Appends a number padded on the left.
         * @param value number
         * @param width minimum width
         * @param fill padding character
         * @author Érick Radmann
         */
        void number(u32 value, u32 width, char fill);

        char text[128];
        u32 length;
    };

    /**
     * @brief Stops printing: from now on, lines are only stored.
     * @author Érick Radmann
     */
    static void endBoot();

    /**
     * @brief Copies the stored log to a callback, oldest line first.
     * @param put receives each character
     * @author Érick Radmann
     */
    static void replay(void (*put)(char));
};
