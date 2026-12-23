/**
 * @file wifi.h
 * @brief Wi-Fi receiver.
 * @author Érick Radmann
 */
#pragma once
#include "kernelTypes.h"

/**
 * @brief Listens to Wi-Fi networks; it never transmits.
 *
 * The radio is started by Espressif's PHY library, kept in a separate module in
 * flash (see radio/). The receive path was written from the register map
 * published by the esp32-open-mac project (MIT licence).
 * Use from a single thread, on core 0.
 * @author Érick Radmann
 */
class Wifi {
public:
    /**
     * @brief A network heard during a scan.
     * @author Érick Radmann
     */
    struct Network {
        u8 bssid[6];
        u8 channel;
        s8 rssi;       /* dBm */
        bool secured;
        char name[33]; /* printable; empty when hidden */
    };

    /**
     * @brief Listens on channels 1 to 13; the first call also starts the radio.
     * @param networks receives the networks, strongest first
     * @param capacity size of networks
     * @param count receives the number of networks
     * @return nullptr, or the reason it failed
     * @author Érick Radmann
     */
    static const char* scan(Network* networks, u32 capacity, u32* count);
};
