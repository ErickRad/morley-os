/**
 * @file ip.h
 * @brief Small IPv4 stack: ARP, DHCP, ping, questions over UDP and TCP connections.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

struct Connection; /* ip.cpp */

/**
 * @brief IPv4 over Station.
 *
 * prepare, linkUp, linkDown, receive and poll belong to the network side. The
 * connection functions are for the other threads, which must run on the same
 * core with a lower priority. Each connection belongs to one thread.
 * @author Érick Radmann
 */
class Ip {
public:
    static const u32 PORT = 22;
    static const u32 QUESTION_MAX = 512; /* bytes of data */

    /**
     * @brief How a question ended; Expired = crossed too many routers, Unreachable = refused on the way.
     * @author Érick Radmann
     */
    enum class Answer : u32 { Waiting, Arrived, Expired, Unreachable };

    /**
     * @brief Ping or UDP message that waits for one answer. Must exist until it is answered or giveUp is called.
     * @author Érick Radmann
     */
    struct Question {
        u32 to;
        bool isUdp;      /* false for a ping */
        u32 port;        /* for a ping, its number */
        u32 hops;        /* routers it may cross; receives those the answer still could */
        const u8* data;
        u32 length;      /* up to QUESTION_MAX */
        u8* reply;       /* receives the contents of the answer */
        u32 replyMax;

        volatile Answer answer;
        u32 from;
        u32 replyLength;
        u32 micros;      /* time that the answer took */
    };

    /**
     * @brief Progress of a connection started by dial.
     * @author Érick Radmann
     */
    enum class Dial : u32 { Waiting, Open, Refused, NoAnswer };

    /**
     * @brief Configuration and counters of the network; only hardware and the counters are valid without an address.
     * @author Érick Radmann
     */
    struct Status {
        u8 hardware[6];
        u32 address, mask, router, nameServer;
        u32 leaseSeconds;   /* until the address expires */
        u32 packetsIn, bytesIn, packetsOut, bytesOut;
    };

    /**
     * @brief The two ends of a connection.
     * @author Érick Radmann
     */
    struct Peer {
        bool isOpen;
        u32 address, port, ownPort;
    };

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
     * @brief Moves the data of the connections out of the memory lent by kernelHeapBorrow, which the Bluetooth needs.
     * @return false if there is no other room
     * @author Érick Radmann
     */
    static bool leaveBorrowed();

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
     * @brief State of the network.
     * @return configuration and counters
     * @author Érick Radmann
     */
    static Status status();

    /**
     * @brief Lists the machines of the local network that are known.
     * @param index position, from 0
     * @param address receives the address, or 0 if the position is free
     * @param hardware receives the hardware address
     * @return false after the last position
     * @author Érick Radmann
     */
    static bool neighbour(u32 index, u32* address, u8 hardware[6]);

    /**
     * @brief Sends a question; the result appears in it. One at a time.
     * @param q question
     * @author Érick Radmann
     */
    static void ask(Question* q);

    /**
     * @brief Forgets the question, if it was not answered yet.
     * @author Érick Radmann
     */
    static void giveUp();

    /**
     * @brief Starts a connection to another machine; it must be ended with close, even if it fails.
     * @param address machine
     * @param port port
     * @return connection, or nullptr if all are in use or there is no memory
     * @author Érick Radmann
     */
    static Connection* dial(u32 address, u32 port);

    /**
     * @brief Tells what happened to a connection started by dial.
     * @param c connection
     * @return progress
     * @author Érick Radmann
     */
    static Dial dialState(const Connection* c);

    /**
     * @brief Opens or closes the ports of the web page; the one of SSH is always open.
     * @param on true to accept clients
     * @author Érick Radmann
     */
    static void listenToWeb(bool on);

    /**
     * @brief Tells whether a client waits for a port of the web page.
     * @return true if so
     * @author Érick Radmann
     */
    static bool isWebWanted();

    /**
     * @brief Takes the connection of a client that is waiting.
     * @param port PORT, Web::PORT or Web::OLD_PORT
     * @return connection, or nullptr if there is none
     * @author Érick Radmann
     */
    static Connection* accept(u32 port = PORT);

    /**
     * @brief Lists the connections.
     * @param index position, from 0 (the SSH client; 1 and 2 are those of the web page)
     * @param peer receives the two ends
     * @return false after the last position
     * @author Érick Radmann
     */
    static bool connection(u32 index, Peer* peer);

    /**
     * @brief Tells whether there is still something to read or somebody to write to.
     * @param c connection
     * @return false after the client left or stopped answering
     * @author Érick Radmann
     */
    static bool isOpen(const Connection* c);

    /**
     * @brief Reads one byte without waiting.
     * @param c connection
     * @param out receives the byte
     * @return false if there was nothing
     * @author Érick Radmann
     */
    static bool read(Connection* c, char* out);

    /**
     * @brief Sends bytes, waiting for room in the buffer.
     * @param c connection
     * @param data bytes
     * @param length number of bytes
     * @author Érick Radmann
     */
    static void write(Connection* c, const u8* data, u32 length);

    /**
     * @brief Ends the connection after sending what is in the buffer.
     * @param c connection, which can no longer be used
     * @author Érick Radmann
     */
    static void close(Connection* c);
};
