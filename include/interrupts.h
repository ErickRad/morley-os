/**
 * @file interrupts.h
 * @brief Interrupt handlers of the drivers, and the panic screen.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Function called when an interrupt arrives; it must stay in RAM.
 * @author Érick Radmann
 */
typedef void (*InterruptHandler)(void* arg);

/**
 * @brief Level 1 interrupt lines of the cores.
 * @author Érick Radmann
 */
class Interrupts {
public:
    /**
     * @brief Disconnects every peripheral from both cores, because the ROM leaves some connected.
     * @author Érick Radmann
     */
    static void init();

    /**
     * @brief Turns a line on for the current core.
     * @param line line number, 0 to 31
     * @author Érick Radmann
     */
    static void enable(u32 line);

    /**
     * @brief Turns a line off for the current core.
     * @param line line number, 0 to 31
     * @author Érick Radmann
     */
    static void disable(u32 line);

    /**
     * @brief Sets the function that serves a line.
     * @param line line number, 0 to 31
     * @param handler function; it must make the peripheral drop the request
     * @param arg argument handed to handler
     * @author Érick Radmann
     */
    static void attach(u32 line, InterruptHandler handler, void* arg);

    /**
     * @brief Makes the handler of a line run now on this core, as if its peripheral had asked.
     * @param line line number, 0 to 31, with a handler
     * @author Érick Radmann
     */
    static void raise(u32 line);
};

/**
 * @brief Shows the cause of an exception and stops the core, with the LED flashing.
 * @param cause EXCCAUSE
 * @param pc instruction address
 * @param vaddr accessed address
 * @author Érick Radmann
 */
extern "C" void kernelPanic(u32 cause, u32 pc, u32 vaddr);

/** Value that functions built with -fstack-protector keep above their buffers; chosen at boot by kernelMain. */
extern "C" u32 __stack_chk_guard;
