/**
 * @file ip.h
 * @brief Small IPv4 stack: ARP, DHCP, ping replies and one TCP server connection.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief IPv4 over Station.
 *
 * prepare, linkUp, linkDown, receive and poll belong to the network side. The
 * connection functions are for the thread that serves SSH, which must run on
 * the same core.
 * @author Érick Radmann
 */
class Ip {
public:
    static const u32 PORT = 22;

    /**
     * @brief Reserves the memory; later calls do nothing.
     * @return false if there is not enough
     * @author Érick Radmann
     */
    static bool prepare();

    /**
     * @brief Starts asking for an address. An open connection survives if the address stays the same.
     * @param address own hardware address
     * @author Érick Radmann
     */
    static void linkUp(const u8 address[6]);

    /**
     * @brief Stops using the network.
     * @param keepConnection true if the network may come back soon
     * @author Érick Radmann
     */
    static void linkDown(bool keepConnection);

    /**
     * @brief Handles a packet.
     * @param source hardware address of the sender
     * @param type Ethernet type
     * @param data packet; untrusted
     * @param length packet bytes
     * @author Érick Radmann
     */
    static void receive(const u8 source[6], u32 type, const u8* data, u32 length);

    /**
     * @brief Does the work that depends on time; call about once per millisecond.
     * @author Érick Radmann
     */
    static void poll();

    /**
     * @brief Own address.
     * @return address, most significant byte first in the number, or 0 without a network
     * @author Érick Radmann
     */
    static u32 address();

    /**
     * @brief Takes the connection of a client that is waiting.
     * @return false if there is none
     * @author Érick Radmann
     */
    static bool accept();

    /**
     * @brief Address of the client.
     * @return address of the current connection
     * @author Érick Radmann
     */
    static u32 peer();

    /**
     * @brief Tells whether there is still something to read or somebody to write to.
     * @return false after the client left or stopped answering
     * @author Érick Radmann
     */
    static bool isOpen();

    /**
     * @brief Reads one byte without waiting.
     * @param out receives the byte
     * @return false if there was nothing
     * @author Érick Radmann
     */
    static bool read(char* out);

    /**
     * @brief Sends bytes, waiting for room in the buffer.
     * @param data bytes
     * @param length number of bytes
     * @author Érick Radmann
     */
    static void write(const u8* data, u32 length);

    /**
     * @brief Ends the connection after sending what is in the buffer.
     * @author Érick Radmann
     */
    static void close();
};
