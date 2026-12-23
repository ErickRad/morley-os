/**
 * @file radioModule.h
 * @brief Loads the code that drives the radio, for the Wi-Fi and the Bluetooth.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Module built for the windowed ABI (radio/), kept in flash. Part of it is copied to RAM and the rest runs from flash.
 * @author Érick Radmann
 */
class RadioModule {
public:
    /**
     * @brief Functions of the module; the layout must match radioEntry in radio/radioModule.c.
     * @author Érick Radmann
     */
    struct Entry {
        u32 start;
        u32 setChannel;
        u32 trackTemperature;
        u32 antenna;
        u32 bluetoothStart;
        u32 bluetoothStop;
        u32 bluetoothSend;
    };

    /**
     * @brief Loads the module; later calls do nothing. Only the shell thread may call it, because it reads the flash.
     * @return nullptr, or the reason it failed
     * @author Érick Radmann
     */
    static const char* load();

    /**
     * @brief Functions of the module, after load.
     * @return table
     * @author Érick Radmann
     */
    static const Entry& entry() { return *(const Entry*)DATA_START; }

private:
    static const u32 DATA_START = 0x3FFFAC00u; /* must match radio/radio.ld */
};
