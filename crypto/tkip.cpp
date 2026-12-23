/**
 * @file tkip.cpp
 * @brief TKIP implementation (API documented in tkip.h).
 * @author Érick Radmann
 */

#include "tkip.h"
#include "aes.h"
#include "crc32.h"

/**
 * @brief Reads a little-endian 16-bit number.
 * @param p first byte
 * @return value
 * @author Érick Radmann
 */
static u16 read16(const u8* p) { return (u16)(p[0] | p[1] << 8); }

/**
 * @brief Substitution of the TKIP key mixing, made from the one in AES.
 * @param value number
 * @return substituted number
 * @author Érick Radmann
 */
static u16 substitute(u16 value) {
    u8 low = aesSubstitution[value & 0xFF], high = aesSubstitution[value >> 8];
    u8 lowTwice = aesTimesTwo(low), highTwice = aesTimesTwo(high);
    return (u16)((lowTwice << 8 | (lowTwice ^ low)) ^ ((highTwice ^ high) << 8 | highTwice));
}

/**
 * @brief Derives the RC4 key of one packet (IEEE 802.11, 12.5.2.5).
 * @param key 16 bytes
 * @param number packet number
 * @param transmitter address of the access point
 * @param packetKey receives 16 bytes
 * @author Érick Radmann
 */
static void mixKey(const u8* key, u64 number, const u8* transmitter, u8 packetKey[16]) {
    u16 low = (u16)number;
    u32 high = (u32)(number >> 16);
    u16 k[6] = { (u16)high, (u16)(high >> 16), read16(transmitter), read16(transmitter + 2), read16(transmitter + 4), 0 };
    for (u32 i = 0; i < 8; i++) {
        const u8* part = key + 2 * (i & 1);
        k[0] += substitute(k[4] ^ read16(part));
        k[1] += substitute(k[0] ^ read16(part + 4));
        k[2] += substitute(k[1] ^ read16(part + 8));
        k[3] += substitute(k[2] ^ read16(part + 12));
        k[4] += substitute(k[3] ^ read16(part)) + i;
    }
    k[5] = k[4] + low;
    for (u32 i = 0; i < 6; i++) k[i] += substitute(k[(i + 5) % 6] ^ read16(key + 2 * i));
    for (u32 i = 0; i < 6; i++) {
        u16 x = k[(i + 5) % 6] ^ (i < 2 ? read16(key + 12 + 2 * i) : 0);
        k[i] += (u16)(x >> 1 | x << 15);
    }
    packetKey[0] = (u8)(low >> 8);
    packetKey[1] = (u8)((low >> 8 | 0x20) & 0x7F);
    packetKey[2] = (u8)low;
    packetKey[3] = (u8)((k[5] ^ read16(key)) >> 1);
    for (u32 i = 0; i < 6; i++) {
        packetKey[4 + 2 * i] = (u8)k[i];
        packetKey[5 + 2 * i] = (u8)(k[i] >> 8);
    }
}

/**
 * @brief RC4 encryption or decryption.
 * @param key 16 bytes
 * @param data bytes, changed in place
 * @param length number of bytes
 * @author Érick Radmann
 */
static void rc4(const u8 key[16], u8* data, u32 length) {
    u8 state[256];
    for (u32 i = 0; i < 256; i++) state[i] = (u8)i;
    u8 j = 0;
    for (u32 i = 0; i < 256; i++) {
        j += state[i] + key[i % 16];
        u8 t = state[i];
        state[i] = state[j];
        state[j] = t;
    }
    j = 0;
    for (u32 n = 0; n < length; n++) {
        u8 i = (u8)(n + 1);
        j += state[i];
        u8 t = state[i];
        state[i] = state[j];
        state[j] = t;
        data[n] ^= state[(u8)(state[i] + state[j])];
    }
}

/**
 * @brief Michael, the authenticator of TKIP.
 * @author Érick Radmann
 */
struct Michael {
    u32 left, right;
    u32 word = 0, count = 0;

    /**
     * @brief Adds one byte.
     * @param byte value
     * @author Érick Radmann
     */
    void add(u8 byte) {
        word |= (u32)byte << (8 * (count++ % 4));
        if (count % 4 != 0) return;
        left ^= word;
        word = 0;
        right ^= left << 17 | left >> 15;
        left += right;
        right ^= (left & 0xFF00FF00u) >> 8 | (left & 0x00FF00FFu) << 8;
        left += right;
        right ^= left << 3 | left >> 29;
        left += right;
        right ^= left >> 2 | left << 30;
        left += right;
    }
};

bool tkipOpen(const u8 key[TKIP_KEY_SIZE], u64 number, const u8 transmitter[6], const u8 destination[6],
              const u8 source[6], u8* data, u32 length) {
    u8 packetKey[16];
    mixKey(key, number, transmitter, packetKey);
    rc4(packetKey, data, length + TKIP_TRAILER_SIZE);
    const u8* trailer = data + length;
    u32 checksum = crc32(0, data, length + 8);
    for (u32 i = 0; i < 4; i++) {
        if (trailer[8 + i] != (u8)(checksum >> (8 * i))) return false;
    }

    const u8* k = key + 16; /* the half used by the access point to send */
    Michael mac = { read16(k) | (u32)read16(k + 2) << 16, read16(k + 4) | (u32)read16(k + 6) << 16 };
    for (u32 i = 0; i < 6; i++) mac.add(destination[i]);
    for (u32 i = 0; i < 6; i++) mac.add(source[i]);
    for (u32 i = 0; i < 4; i++) mac.add(0); /* priority: broadcasts have none */
    for (u32 i = 0; i < length; i++) mac.add(data[i]);
    mac.add(0x5A);
    for (u32 i = 0; i < 4; i++) mac.add(0);
    while (mac.count % 4 != 0) mac.add(0);
    u8 difference = 0;
    for (u32 i = 0; i < 8; i++) difference |= trailer[i] ^ (u8)((i < 4 ? mac.left : mac.right) >> (8 * (i % 4)));
    return difference == 0;
}
