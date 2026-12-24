/**
 * @file hardware.h
 * @brief Measurements and outputs used by both the commands and the web page (shell/hardwareCommands.cpp).
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Measures an analog input.
 * @param pin GPIO number
 * @param raw receives the average of 16 measurements, 0 to 4095 (the limit of the converter, about 3.1 V)
 * @param millivolts receives the voltage
 * @return false if it is not an analog pin of the board
 * @author Érick Radmann
 */
bool readAnalogPin(u32 pin, u32* raw, u32* millivolts);

/**
 * @brief Temperature inside the chip; not calibrated, can be 10 degrees off.
 * @return degrees Celsius, or -1 if the chip has no working sensor
 * @author Érick Radmann
 */
s32 chipTemperature();

/**
 * @brief Puts a square wave on a pin.
 * @param pin pin that can be an output
 * @param hertz frequency
 * @param permille part of the time on, 0 to 1000
 * @return nullptr, or the reason it failed
 * @author Érick Radmann
 */
const char* setPwm(u32 pin, u32 hertz, u32 permille);
