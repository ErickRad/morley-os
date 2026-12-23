/**
 * @file dns.cpp
 * @brief DNS messages implementation (API documented in dns.h).
 * @author Érick Radmann
 */

#include "dns.h"

#define HEADER_BYTES 12u
#define LABEL_MAX    63u
#define NAME_MAX     253u
#define NOT_FOUND    3u

/**
 * @brief Reads a big-endian 16-bit number.
 * @param p first byte
 * @return value
 * @author Érick Radmann
 */
static u32 read16(const u8* p) { return (u32)p[0] << 8 | p[1]; }

u32 Dns::question(const char* name, u32 id, u8* out) {
    for (u32 i = 0; i < HEADER_BYTES; i++) out[i] = 0;
    out[0] = (u8)(id >> 8);
    out[1] = (u8)id;
    out[2] = 1; /* asks the server to search for us */
    out[5] = 1; /* one question */
    u32 at = HEADER_BYTES, label = at++, length = 0;
    for (; name[length] != '\0'; length++) {
        if (length == NAME_MAX) return 0;
        if (name[length] != '.') {
            out[at++] = (u8)name[length];
            continue;
        }
        if (name[length + 1] == '\0' && length > 0) break; /* the final dot is optional */
        if (at - label - 1 == 0 || at - label - 1 > LABEL_MAX) return 0;
        out[label] = (u8)(at - label - 1);
        label = at++;
    }
    if (at - label - 1 == 0 || at - label - 1 > LABEL_MAX) return 0;
    out[label] = (u8)(at - label - 1);
    static const u8 end[5] = { 0, 0, 1, 0, 1 }; /* address, Internet */
    for (u8 byte : end) out[at++] = byte;
    return at;
}

/**
 * @brief Finds the end of a name.
 * @param d message
 * @param length message bytes
 * @param at start of the name
 * @return position after it; past the message if it is invalid
 * @author Érick Radmann
 */
static u32 skipName(const u8* d, u32 length, u32 at) {
    while (at < length) {
        if (d[at] == 0) return at + 1;
        if (d[at] >= 0xC0) return at + 2; /* the rest is somewhere else */
        at += 1 + d[at];
    }
    return length + 1;
}

const char* Dns::answer(const u8* d, u32 length, u32 id, u32* address) {
    static const char* const invalid = "invalid answer from the name server";
    if (length < HEADER_BYTES || read16(d) != id || (d[2] & 0x80) == 0) return invalid;
    if ((d[3] & 0x0F) == NOT_FOUND) return "name not found";
    if ((d[3] & 0x0F) != 0) return "the name server refused the question";
    u32 at = HEADER_BYTES;
    for (u32 i = read16(d + 4); i > 0 && at <= length; i--) at = skipName(d, length, at) + 4;
    for (u32 i = read16(d + 6); i > 0; i--) {
        at = skipName(d, length, at);
        if (at + 10 > length) return invalid;
        u32 size = read16(d + at + 8);
        if (at + 10 + size > length) return invalid;
        if (read16(d + at) == 1 && read16(d + at + 2) == 1 && size == 4) {
            *address = read16(d + at + 10) << 16 | read16(d + at + 12);
            return nullptr;
        }
        at += 10 + size; /* another name for the same machine */
    }
    return "the name has no IPv4 address";
}
