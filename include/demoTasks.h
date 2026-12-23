/**
 * @file demoTasks.h
 * @brief Background tasks started by the shell; in RAM, so that core 1 can run them.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Example task: adds up a sequence.
 *
 * counts to N to load the CPU, as a multithreading demo
 * @param arg number of iterations
 * @author Érick Radmann
 */
void demoProcessingTask(void* arg);

/**
 * @brief Example task: keeps the CPU busy until killed.
 * @author Érick Radmann
 */
void spinTask(void*);

/**
 * @brief Task that blinks a pin.
 *
 * arg = pin | period in ms << 8
 * @param arg packed pin and period
 * @author Érick Radmann
 */
void blinkTask(void* arg);
