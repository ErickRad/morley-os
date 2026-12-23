/**
 * @file aes.cpp
 * @brief AES-128 implementation (API documented in aes.h).
 * @author Érick Radmann
 */

#include "aes.h"
#include "hwRegs.h"

const u8 aesSubstitution[256] = {
    0x63, 0x7C, 0x77, 0x7B, 0xF2, 0x6B, 0x6F, 0xC5, 0x30, 0x01, 0x67, 0x2B, 0xFE, 0xD7, 0xAB, 0x76,
    0xCA, 0x82, 0xC9, 0x7D, 0xFA, 0x59, 0x47, 0xF0, 0xAD, 0xD4, 0xA2, 0xAF, 0x9C, 0xA4, 0x72, 0xC0,
    0xB7, 0xFD, 0x93, 0x26, 0x36, 0x3F, 0xF7, 0xCC, 0x34, 0xA5, 0xE5, 0xF1, 0x71, 0xD8, 0x31, 0x15,
    0x04, 0xC7, 0x23, 0xC3, 0x18, 0x96, 0x05, 0x9A, 0x07, 0x12, 0x80, 0xE2, 0xEB, 0x27, 0xB2, 0x75,
    0x09, 0x83, 0x2C, 0x1A, 0x1B, 0x6E, 0x5A, 0xA0, 0x52, 0x3B, 0xD6, 0xB3, 0x29, 0xE3, 0x2F, 0x84,
    0x53, 0xD1, 0x00, 0xED, 0x20, 0xFC, 0xB1, 0x5B, 0x6A, 0xCB, 0xBE, 0x39, 0x4A, 0x4C, 0x58, 0xCF,
    0xD0, 0xEF, 0xAA, 0xFB, 0x43, 0x4D, 0x33, 0x85, 0x45, 0xF9, 0x02, 0x7F, 0x50, 0x3C, 0x9F, 0xA8,
    0x51, 0xA3, 0x40, 0x8F, 0x92, 0x9D, 0x38, 0xF5, 0xBC, 0xB6, 0xDA, 0x21, 0x10, 0xFF, 0xF3, 0xD2,
    0xCD, 0x0C, 0x13, 0xEC, 0x5F, 0x97, 0x44, 0x17, 0xC4, 0xA7, 0x7E, 0x3D, 0x64, 0x5D, 0x19, 0x73,
    0x60, 0x81, 0x4F, 0xDC, 0x22, 0x2A, 0x90, 0x88, 0x46, 0xEE, 0xB8, 0x14, 0xDE, 0x5E, 0x0B, 0xDB,
    0xE0, 0x32, 0x3A, 0x0A, 0x49, 0x06, 0x24, 0x5C, 0xC2, 0xD3, 0xAC, 0x62, 0x91, 0x95, 0xE4, 0x79,
    0xE7, 0xC8, 0x37, 0x6D, 0x8D, 0xD5, 0x4E, 0xA9, 0x6C, 0x56, 0xF4, 0xEA, 0x65, 0x7A, 0xAE, 0x08,
    0xBA, 0x78, 0x25, 0x2E, 0x1C, 0xA6, 0xB4, 0xC6, 0xE8, 0xDD, 0x74, 0x1F, 0x4B, 0xBD, 0x8B, 0x8A,
    0x70, 0x3E, 0xB5, 0x66, 0x48, 0x03, 0xF6, 0x0E, 0x61, 0x35, 0x57, 0xB9, 0x86, 0xC1, 0x1D, 0x9E,
    0xE1, 0xF8, 0x98, 0x11, 0x69, 0xD9, 0x8E, 0x94, 0x9B, 0x1E, 0x87, 0xE9, 0xCE, 0x55, 0x28, 0xDF,
    0x8C, 0xA1, 0x89, 0x0D, 0xBF, 0xE6, 0x42, 0x68, 0x41, 0x99, 0x2D, 0x0F, 0xB0, 0x54, 0xBB, 0x16,
};

void Aes128::setKey(const u8 key[16]) {
    u8* k = &roundKeys[0][0];
    u8 constant = 1;
    for (u32 i = 0; i < 16; i++) k[i] = key[i];
    for (u32 i = 16; i < 176; i++) {
        u8 previous = k[i - 4];
        if (i % 16 < 4) {
            /* first word of a round key: rotated, substituted and mixed with the constant */
            previous = aesSubstitution[i % 4 == 3 ? k[i - 7] : k[i - 3]];
            if (i % 4 == 0) {
                previous ^= constant;
                constant = aesTimesTwo(constant);
            }
        }
        k[i] = k[i - 16] ^ previous;
    }
}

/**
 * @brief Loads four bytes, the first one in the low bits.
 * @param p first byte
 * @return word
 * @author Érick Radmann
 */
static inline u32 load(const u8* p) { return p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24; }

#ifdef __XTENSA__

#define AES_START_REG 0x3FF01000u
#define AES_IDLE_REG  0x3FF01004u
#define AES_MODE_REG  0x3FF01008u
#define AES_KEY_REG   0x3FF01010u
#define AES_TEXT_REG  0x3FF01030u

/**
 * @brief Reads a register of the AES circuit.
 *
 * The other core may use a peripheral at the same time, which damages the value read (ESP32 errata 3.10): reading
 * another peripheral right before, with nothing in between, avoids it
 * @param address register
 * @return value
 * @author Érick Radmann
 */
static inline u32 readAes(u32 address) {
    u32 state, value;
    __asm__ volatile("rsil %0, 15; l32i %1, %2, 0; l32i %1, %3, 0; wsr.ps %0; rsync"
                     : "=&r"(state), "=&r"(value) : "r"(UART_DATE_REG), "r"(address));
    return value;
}

/* shortcut: the circuit keeps one key and has no lock, so only the network thread may use it; add a lock for others */
void Aes128::loadKey() const {
    setRegBits(DPORT_PERI_CLK_EN_REG, 1);
    clearRegBits(DPORT_PERI_RST_EN_REG, 0x19); /* the circuits of signature and secure boot also hold it in reset */
    writeReg32(AES_MODE_REG, 0); /* encrypt, 128 bits */
    for (u32 i = 0; i < 16; i += 4) writeReg32(AES_KEY_REG + i, load(&roundKeys[0][i]));
}

void Aes128::encrypt(u32 block[4]) const {
    for (u32 i = 0; i < 4; i++) writeReg32(AES_TEXT_REG + 4 * i, block[i]);
    writeReg32(AES_START_REG, 1);
    while (readAes(AES_IDLE_REG) == 0) {}
    for (u32 i = 0; i < 4; i++) block[i] = readAes(AES_TEXT_REG + 4 * i);
}

#else /* the tests on the PC */

void Aes128::loadKey() const {}

void Aes128::encrypt(u32 block[4]) const {
    const u8* k = &roundKeys[0][0];
    u32 a = block[0] ^ load(k), b = block[1] ^ load(k + 4);
    u32 c = block[2] ^ load(k + 8), d = block[3] ^ load(k + 12);
    for (u32 round = 1; round <= 10; round++) {
        k += 16;
        u32 next[4];
        for (u32 i = 0; i < 4; i++) {
            /* substitution and shift rows */
            u32 s = aesSubstitution[a & 0xFF] | (u32)aesSubstitution[b >> 8 & 0xFF] << 8 |
                    (u32)aesSubstitution[c >> 16 & 0xFF] << 16 | (u32)aesSubstitution[d >> 24] << 24;
            if (round < 10) { /* mix columns: four bytes doubled at once */
                u32 r = s >> 8 | s << 24;
                u32 x = s ^ r;
                u32 twice = (x & 0x7F7F7F7Fu) << 1 ^ (x >> 7 & 0x01010101u) * 0x1B;
                s = twice ^ r ^ (s >> 16 | s << 16) ^ (s >> 24 | s << 8);
            }
            next[i] = s ^ load(k + 4 * i);
            u32 first = a;
            a = b;
            b = c;
            c = d;
            d = first;
        }
        a = next[0];
        b = next[1];
        c = next[2];
        d = next[3];
    }
    block[0] = a;
    block[1] = b;
    block[2] = c;
    block[3] = d;
}

#endif

void Aes128::decrypt(u8 block[16]) const {
    u8 inverse[256]; /* rarely used: not worth 256 bytes of fixed memory */
    for (u32 i = 0; i < 256; i++) inverse[aesSubstitution[i]] = (u8)i;
    for (u32 round = 10; round >= 1; round--) {
        u8 s[16];
        for (u32 i = 0; i < 16; i++) s[i] = block[i] ^ roundKeys[round][i];
        if (round < 10) {
            for (u32 c = 0; c < 16; c += 4) {
                /* the inverse mix is the forward mix after this correction */
                u8 even = aesTimesTwo(aesTimesTwo(s[c] ^ s[c + 2])), odd = aesTimesTwo(aesTimesTwo(s[c + 1] ^ s[c + 3]));
                u8 t[4] = { (u8)(s[c] ^ even), (u8)(s[c + 1] ^ odd), (u8)(s[c + 2] ^ even), (u8)(s[c + 3] ^ odd) };
                u8 all = t[0] ^ t[1] ^ t[2] ^ t[3];
                for (u32 r = 0; r < 4; r++) s[c + r] = t[r] ^ aesTimesTwo(t[r] ^ t[(r + 1) % 4]) ^ all;
            }
        }
        for (u32 i = 0; i < 16; i++) block[(i + 4 * (i % 4)) % 16] = inverse[s[i]]; /* and unshift rows */
    }
    for (u32 i = 0; i < 16; i++) block[i] ^= roundKeys[0][i];
}

bool Aes128::unwrap(u8* data, u32 length) const {
    if (length < 24 || length % 8 != 0) return false;
    u32 parts = length / 8 - 1;
    u8 block[16];
    for (u32 i = 0; i < 8; i++) block[i] = data[i];
    for (u32 step = 6 * parts; step >= 1; step--) {
        u8* part = data + 8 * ((step - 1) % parts + 1);
        for (u32 i = 0; i < 4; i++) block[7 - i] ^= (u8)(step >> (8 * i));
        for (u32 i = 0; i < 8; i++) block[8 + i] = part[i];
        decrypt(block);
        for (u32 i = 0; i < 8; i++) part[i] = block[8 + i];
    }
    u8 difference = 0;
    for (u32 i = 0; i < 8; i++) difference |= block[i] ^ 0xA6;
    return difference == 0;
}

/**
 * @brief Mixes bytes into a block.
 * @param block block
 * @param data bytes
 * @param length up to 16; the rest of the block does not change
 * @author Érick Radmann
 */
static inline void mix(u32 block[4], const u8* data, u32 length) {
    if (length >= 16) {
        for (u32 i = 0; i < 4; i++) block[i] ^= load(data + 4 * i);
        return;
    }
    for (u32 i = 0; i < length; i++) block[i / 4] ^= (u32)data[i] << 8 * (i % 4);
}

/**
 * @brief Builds the block that starts with a flag and the nonce, and ends with a number.
 * @param block receives the block
 * @param flag first byte
 * @param nonce 13 bytes
 * @param number last 2 bytes
 * @author Érick Radmann
 */
static void numbered(u32 block[4], u8 flag, const u8 nonce[13], u32 number) {
    u8 b[16] = { flag };
    for (u32 i = 0; i < 13; i++) b[1 + i] = nonce[i];
    b[14] = (u8)(number >> 8);
    b[15] = (u8)number;
    for (u32 i = 0; i < 4; i++) block[i] = load(b + 4 * i);
}

void Aes128::authenticate(const u8 nonce[13], const u8* header, u32 headerLength, const u8* data, u32 length,
                          u32 mac[4]) const {
    numbered(mac, 0x59, nonce, length); /* has a header, 8-byte MAC, 2-byte length */
    encrypt(mac);
    u8 start[32] = { (u8)(headerLength >> 8), (u8)headerLength };
    for (u32 i = 0; i < headerLength; i++) start[2 + i] = header[i];
    for (u32 at = 0; at < 2 + headerLength; at += 16) {
        mix(mac, start + at, 16);
        encrypt(mac);
    }
    for (u32 at = 0; at < length; at += 16) {
        mix(mac, data + at, length - at);
        encrypt(mac);
    }
}

void Aes128::applyStream(const u8 nonce[13], u32 counter, u8* data, u32 length) const {
    u32 first[4];
    numbered(first, 0x01, nonce, 0);
    for (u32 at = 0; at < length; at += 16, counter++) {
        u32 stream[4] = { first[0], first[1], first[2], first[3] | (counter >> 8 & 0xFF) << 16 | (counter & 0xFF) << 24 };
        encrypt(stream);
        u32 n = length - at < 16 ? length - at : 16;
        mix(stream, data + at, n);
        for (u32 i = 0; i < n; i++) data[at + i] = (u8)(stream[i / 4] >> 8 * (i % 4));
    }
}

void Aes128::seal(const u8 nonce[13], const u8* header, u32 headerLength, u8* data, u32 length) const {
    u32 mac[4];
    loadKey();
    authenticate(nonce, header, headerLength, data, length, mac);
    applyStream(nonce, 0, (u8*)mac, CCMP_MAC_SIZE);
    applyStream(nonce, 1, data, length);
    for (u32 i = 0; i < CCMP_MAC_SIZE; i++) data[length + i] = ((const u8*)mac)[i];
}

bool Aes128::open(const u8 nonce[13], const u8* header, u32 headerLength, u8* data, u32 length) const {
    u32 mac[4];
    loadKey();
    applyStream(nonce, 1, data, length);
    authenticate(nonce, header, headerLength, data, length, mac);
    applyStream(nonce, 0, (u8*)mac, CCMP_MAC_SIZE);
    u8 difference = 0;
    for (u32 i = 0; i < CCMP_MAC_SIZE; i++) difference |= ((const u8*)mac)[i] ^ data[length + i];
    return difference == 0;
}
