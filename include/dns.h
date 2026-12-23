/**
 * @file dns.h
 * @brief Messages of the name service (RFC 1035).
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Builds and reads DNS messages; sending them is up to the caller.
 * @author Érick Radmann
 */
class Dns {
public:
    static const u32 PORT = 53;
    static const u32 MESSAGE_MAX = 512;

    /**
     * @brief Builds the question for the address of a name.
     * @param name name, such as example.com
     * @param id number that the answer must repeat
     * @param out receives the message, MESSAGE_MAX bytes
     * @return message bytes, or 0 for an invalid name
     * @author Érick Radmann
     */
    static u32 question(const char* name, u32 id, u8* out);

    /**
     * @brief Reads the answer.
     * @param d message; untrusted
     * @param length message bytes
     * @param id number of the question
     * @param address receives the address
     * @return nullptr, or the reason why there is none
     * @author Érick Radmann
     */
    static const char* answer(const u8* d, u32 length, u32 id, u32* address);
};
