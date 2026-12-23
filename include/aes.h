/**
 * @file aes.h
 * @brief AES-128 and the two modes WPA2 uses.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

#define CCMP_MAC_SIZE 8u

/** Substitution table of AES, also used by TKIP. */
extern const u8 aesSubstitution[256];

/**
 * @brief Multiplies by x in the AES field.
 * @param value byte
 * @return product
 * @author Érick Radmann
 */
static inline u8 aesTimesTwo(u8 value) {
    return (u8)(value << 1 ^ (value >> 7) * 0x1B);
}

/**
 * @brief AES with a 128-bit key (FIPS 197).
 *
 * table lookups take constant time here: internal RAM has no cache
 * @author Érick Radmann
 */
class Aes128 {
public:
    /**
     * @brief Expands the key.
     * @param key 16 bytes
     * @author Érick Radmann
     */
    void setKey(const u8 key[16]);

    /**
     * @brief Decrypts one block.
     * @param block 16 bytes, replaced by the result
     * @author Érick Radmann
     */
    void decrypt(u8 block[16]) const;

    /**
     * @brief Opens a wrapped key (RFC 3394).
     * @param data wrapped key, replaced by 8 bytes of filler and the key
     * @param length bytes, a multiple of 8 and at least 24
     * @return false if the wrapped key is not authentic
     * @author Érick Radmann
     */
    bool unwrap(u8* data, u32 length) const;

    /**
     * @brief Encrypts and authenticates a packet (CCM with an 8-byte MAC and 2-byte length).
     * @param nonce 13 bytes that must never repeat with this key
     * @param header authenticated data that is not encrypted
     * @param headerLength header bytes, up to 30
     * @param data packet, followed by room for CCMP_MAC_SIZE bytes; encrypted in place
     * @param length packet bytes
     * @author Érick Radmann
     */
    void seal(const u8 nonce[13], const u8* header, u32 headerLength, u8* data, u32 length) const;

    /**
     * @brief Reverses seal.
     * @param nonce 13 bytes
     * @param header authenticated data
     * @param headerLength header bytes, up to 30
     * @param data encrypted packet and its MAC; decrypted in place
     * @param length packet bytes, without the MAC
     * @return false if the packet is not authentic (its contents must be ignored)
     * @author Érick Radmann
     */
    bool open(const u8 nonce[13], const u8* header, u32 headerLength, u8* data, u32 length) const;

private:
    /**
     * @brief Hands the key to the AES circuit; must come before encrypt.
     * @author Érick Radmann
     */
    void loadKey() const;

    /**
     * @brief Encrypts one block.
     * @param block 16 bytes, the first one in the low bits; replaced by the result
     * @author Érick Radmann
     */
    void encrypt(u32 block[4]) const;

    /**
     * @brief Computes the CCM authenticator, not yet encrypted.
     * @param nonce 13 bytes
     * @param header authenticated data
     * @param headerLength header bytes
     * @param data packet in the clear
     * @param length packet bytes
     * @param mac receives 16 bytes
     * @author Érick Radmann
     */
    void authenticate(const u8 nonce[13], const u8* header, u32 headerLength, const u8* data, u32 length, u32 mac[4]) const;

    /**
     * @brief Encrypts or decrypts with the CCM key stream.
     * @param nonce 13 bytes
     * @param counter number of the first block
     * @param data bytes, changed in place
     * @param length number of bytes
     * @author Érick Radmann
     */
    void applyStream(const u8 nonce[13], u32 counter, u8* data, u32 length) const;

    u8 roundKeys[11][16];
};
