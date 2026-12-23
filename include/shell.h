/**
 * @file shell.h
 * @brief Interactive shell.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Shell with Unix-style commands.
 * @author Érick Radmann
 */
class Shell {
public:
    /**
     * @brief Prepares the initial directories and files.
     *
     * creates the directory tree (/bin /dev /etc /home /proc /tmp /var)
     * @author Érick Radmann
     */
    static void init();

    /**
     * @brief Reads and runs lines forever.
     *
     * thread entry function (infinite loop)
     * @param arg unused
     * @author Érick Radmann
     */
    static void runLoop(void* arg);
};
