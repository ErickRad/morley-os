/**
 * @file bluetoothController.h
 * @brief Bluetooth controller: the part of the Bluetooth that drives the radio.
 * @author Érick Radmann
 */

#pragma once

#include "kernelHeap.h"

/**
 * @brief Runs Espressif's controller library and exchanges packets with it, in the standard HCI format.
 *
 * The library only talks to the radio; everything above the HCI is in bluetooth.cpp
 * @author Érick Radmann
 */
class BluetoothController {
public:
    static const u32 PACKET_MAX = 260; /* bytes, with the byte that tells the type */

    /** Memory the library and the ROM use at fixed addresses. */
    static const HeapPlace places[3];

    /**
     * @brief Starts the controller, and the radio if the Wi-Fi did not. Only for the shell thread.
     * @return nullptr, or the reason it failed
     * @author Érick Radmann
     */
    static const char* start();

    /**
     * @brief Stops the controller and frees its memory.
     * @author Érick Radmann
     */
    static void stop();

    /**
     * @brief Hands a packet to the controller, waiting for room.
     * @param packet HCI packet, with its type in the first byte
     * @param length its bytes
     * @return false if the controller does not take it
     * @author Érick Radmann
     */
    static bool send(const u8* packet, u32 length);

    /**
     * @brief Takes the next packet that came from the controller.
     * @param packet receives up to PACKET_MAX bytes
     * @param milliseconds how long to wait for it
     * @return its bytes, or 0 if there was none
     * @author Érick Radmann
     */
    static u32 receive(u8* packet, u32 milliseconds);
};
