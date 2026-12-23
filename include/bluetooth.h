/**
 * @file bluetooth.h
 * @brief Bluetooth Low Energy: search for devices and a serial line over the air.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Host side of the Bluetooth. It uses the same radio as the Wi-Fi, so only one of them is on.
 *
 * While it is on, the board announces itself and offers the Nordic UART service, known by phone and PC programs.
 * SECURITY: the link has no password or encryption of its own; the only thing served on it is SSH.
 * All functions are for the shell thread.
 * @author Érick Radmann
 */
class Bluetooth {
public:
    /**
     * @brief Device heard by scan.
     * @author Érick Radmann
     */
    struct Device {
        u8 address[6];       /* most significant byte first */
        bool randomAddress;  /* chosen by the device, which may change it */
        s8 rssi;             /* dBm */
        char name[30];       /* printable; empty if not announced */
    };

    /**
     * @brief What bluetooth status shows.
     * @author Érick Radmann
     */
    struct Status {
        bool on;
        bool connected;
        bool open;           /* the other side is using the serial line */
        u8 address[6];
        u8 peer[6];
        u32 intervalUs;      /* time between two exchanges */
        u32 packetMax;       /* bytes of data in each packet */
        u32 sent, received;  /* bytes on the serial line, in this connection */
    };

    /**
     * @brief Leaves the Wi-Fi, starts the controller and announces the board.
     * @param name name shown to the others, up to 29 characters
     * @return nullptr, or the reason it failed
     * @author Érick Radmann
     */
    static const char* start(const char* name);

    /**
     * @brief Turns the Bluetooth off and joins the Wi-Fi again.
     * @author Érick Radmann
     */
    static void stop();

    /**
     * @brief Listens to what the devices around announce, without sending anything to them.
     * @param devices receives the devices
     * @param capacity size of devices
     * @param count receives how many were heard
     * @param milliseconds how long to listen
     * @param proceed tells whether to go on; called every 50 ms
     * @return nullptr, or the reason it failed
     * @author Érick Radmann
     */
    static const char* scan(Device* devices, u32 capacity, u32* count, u32 milliseconds, bool (*proceed)(u32));

    /**
     * @brief Tells the state of the Bluetooth.
     * @return state
     * @author Érick Radmann
     */
    static Status status();

    /**
     * @brief Takes a new connection to the serial line; the other functions are about this one.
     * @return false if nobody new is connected and subscribed to the data of the board
     * @author Érick Radmann
     */
    static bool accept();

    /**
     * @brief Tells whether the connection taken with accept is still there.
     * @return false after it ended, even if another one came
     * @author Érick Radmann
     */
    static bool isOpen();

    /**
     * @brief Reads one byte from the serial line, without waiting.
     * @param c receives the byte
     * @return false if there was nothing
     * @author Érick Radmann
     */
    static bool read(char* c);

    /**
     * @brief Writes to the serial line, waiting while the air is slower than the data.
     * @param data bytes
     * @param length number of bytes
     * @author Érick Radmann
     */
    static void write(const u8* data, u32 length);

    /**
     * @brief Ends the connection, after the last bytes written have left.
     * @author Érick Radmann
     */
    static void close();
};
