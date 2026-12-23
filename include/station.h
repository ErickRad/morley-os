/**
 * @file station.h
 * @brief Joins a Wi-Fi network and carries data over it.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Wi-Fi client: finds the network, logs in and stays connected.
 *
 * Runs in its own thread on core 0, created by the first join. That thread also
 * runs Ip. Supports open networks and WPA2 with a password (AES).
 * @author Érick Radmann
 */
class Station {
public:
    static const u32 PACKET_MAX = 1500; /* bytes in one packet */

    /**
     * @brief Progress of the connection.
     * @author Érick Radmann
     */
    enum class State { Off, Joining, Joined, Waiting, Failed };

    /**
     * @brief Asks to join a network, leaving the current one; returns at once.
     * @param name network name, up to 32 characters
     * @param key 32 bytes from wpaPasswordKey, or nullptr for an open network
     * @param persistent true to keep trying even if the first attempt fails
     * @return nullptr, or the reason it could not start
     * @author Érick Radmann
     */
    static const char* join(const char* name, const u8* key, bool persistent);

    /**
     * @brief Asks to leave the network and stop trying.
     * @author Érick Radmann
     */
    static void leave();

    /**
     * @brief Leaves the network for some time, so the radio can be used for something else.
     * @return false if the network thread did not stop
     * @author Érick Radmann
     */
    static bool suspend();

    /**
     * @brief Joins again the network left by suspend, if there was one.
     * @author Érick Radmann
     */
    static void resume();

    /**
     * @brief Progress of the connection.
     * @return current state; the radio is free in Off and Failed
     * @author Érick Radmann
     */
    static State state();

    /**
     * @brief Explains the last failure.
     * @return text, or nullptr if there was none
     * @author Érick Radmann
     */
    static const char* problem();

    /**
     * @brief Name of the network asked for.
     * @return zero-terminated text
     * @author Érick Radmann
     */
    static const char* networkName();

    /**
     * @brief Signal of the last frame received.
     * @return dBm
     * @author Érick Radmann
     */
    static s8 signal();

    /**
     * @brief Sends a packet (called by Ip, in the network thread).
     * @param destination address of the receiver; FF:FF:FF:FF:FF:FF for everyone
     * @param type Ethernet type of the packet
     * @param data packet
     * @param length bytes, up to PACKET_MAX
     * @return false if the access point did not acknowledge it
     * @author Érick Radmann
     */
    static bool send(const u8 destination[6], u32 type, const u8* data, u32 length);

    /**
     * @brief Makes the network thread run Ip::poll now, because there is something to send.
     * @author Érick Radmann
     */
    static void wake();
};
