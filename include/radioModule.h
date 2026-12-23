/**
 * @file radioModule.h
 * @brief Loads the code that drives the radio: Wi-Fi or Bluetooth, one at a time.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Memory shared by the two radio modules (radio/), built for the windowed ABI and kept in flash.
 * @author Érick Radmann
 */
class RadioModule {
public:
    static const u32 DATA_START = 0x3FFFAC00u; /* must match radio/radio.ld and radio/bluetooth.ld */

    /**
     * @brief Who may use the radio.
     * @author Érick Radmann
     */
    enum class User : u32 { Nobody, Wifi, Bluetooth };

    /**
     * @brief Loads a module. Its functions are in the table at DATA_START.
     * @param user module to load
     * @return nullptr, or the reason it failed
     * @author Érick Radmann
     */
    static const char* load(User user);

    /**
     * @brief Allows the other module to be loaded.
     * @author Érick Radmann
     */
    static void release();
};
