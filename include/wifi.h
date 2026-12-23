/**
 * @file wifi.h
 * @brief Wi-Fi radio: sends and receives 802.11 frames.
 * @author Érick Radmann
 */
#pragma once
#include "mutex.h"

/**
 * @brief Driver of the radio and of the MAC hardware.
 *
 * The radio is started by Espressif's PHY library, kept in a separate module in
 * flash (see radio/). The rest was written from the register maps published by
 * the esp32-open-mac (MIT licence) and esp-wifi-hal (MIT or Apache-2.0) projects.
 * Use from one thread at a time, on core 0. Joining networks is in station.h.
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
        const u8* rsn; /* WPA2 or WPA3 element, inside the frame given to parseBeacon, or nullptr */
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

    /**
     * @brief Reads one beacon or probe response.
     * @param frame 802.11 frame, without its checksum; untrusted
     * @param length frame bytes
     * @param network receives the network, except for its signal
     * @return false if the frame is of another type or malformed
     * @author Érick Radmann
     */
    static bool parseBeacon(const u8* frame, u32 length, Network* network);

    /**
     * @brief Loads, calibrates and starts the radio; later calls do nothing. Only for the shell thread.
     * @return nullptr, or the reason it failed
     * @author Érick Radmann
     */
    static const char* start();

    static Mutex antenna; /* held while transmitting, tuning, and turning the Bluetooth on or off */
    static bool isShared; /* the Bluetooth is on and has the antenna, except while a frame is sent; changed with antenna held */

    /**
     * @brief Address of this radio.
     * @param address receives 6 bytes
     * @author Érick Radmann
     */
    static void ownAddress(u8 address[6]);

    /**
     * @brief Changes channel.
     * @param channel 1 to 13
     * @author Érick Radmann
     */
    static void tune(u32 channel);

    /**
     * @brief Chooses whose broadcasts are received.
     * @param bssid address of one access point, or nullptr for all networks
     * @author Érick Radmann
     */
    static void listenTo(const u8* bssid);

    /**
     * @brief Receives a frame.
     * @param frame 802.11 frame without its checksum; untrusted, may be changed
     * @param length frame bytes
     * @param rssi signal in dBm
     * @author Érick Radmann
     */
    typedef void (*FrameFn)(u8* frame, u32 length, s8 rssi);

    /**
     * @brief Hands over the next frame received, without waiting.
     * @param handler called with the frame, which is only valid during the call
     * @return false if there was none
     * @author Érick Radmann
     */
    static bool receive(FrameFn handler);

    /**
     * @brief Sleeps until a frame arrives, wake is called or the time ends.
     * @param milliseconds time limit
     * @author Érick Radmann
     */
    static void wait(u32 milliseconds);

    /**
     * @brief Ends the wait of the network thread, because there is something to send.
     * @author Érick Radmann
     */
    static void wake();

    /**
     * @brief Sends a frame and waits for its acknowledgement, repeating it if needed.
     * @param frame frame in DRAM, followed by 4 free bytes; its sequence number is filled in
     * @param length frame bytes
     * @return false if nobody acknowledged it (broadcasts are never acknowledged)
     * @author Érick Radmann
     */
    static bool transmit(u8* frame, u32 length);
};
