/**
 * @file sha1.cpp
 * @brief SHA-1, HMAC and PBKDF2 implementation (API documented in sha1.h).
 * @author Érick Radmann
 */

#include "sha1.h"

/**
 * @brief Rotates a word to the left.
 * @param x word
 * @param n bits
 * @return rotated word
 * @author Érick Radmann
 */
static inline u32 rotateLeft(u32 x, u32 n) {
    return x << n | x >> (32 - n);
}

Sha1::Sha1() : state{ 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 }, total(0) {}

void Sha1::processBlock() {
    u32 w[16];
    for (u32 i = 0; i < 16; i++) {
        w[i] = (u32)block[4 * i] << 24 | (u32)block[4 * i + 1] << 16 | (u32)block[4 * i + 2] << 8 | block[4 * i + 3];
    }
    u32 a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (u32 i = 0; i < 80; i++) {
        if (i >= 16) {
            w[i % 16] = rotateLeft(w[(i + 13) % 16] ^ w[(i + 8) % 16] ^ w[(i + 2) % 16] ^ w[i % 16], 1);
        }
        u32 mixed = i < 20 ? ((b & c) | (~b & d)) + 0x5A827999
                  : i < 40 ? (b ^ c ^ d) + 0x6ED9EBA1
                  : i < 60 ? ((b & c) | (b & d) | (c & d)) + 0x8F1BBCDC
                           : (b ^ c ^ d) + 0xCA62C1D6;
        u32 next = rotateLeft(a, 5) + mixed + e + w[i % 16];
        e = d;
        d = c;
        c = rotateLeft(b, 30);
        b = a;
        a = next;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

void Sha1::update(const void* data, u32 length) {
    const u8* p = (const u8*)data;
    for (u32 i = 0; i < length; i++) {
        block[total++ % 64] = p[i];
        if (total % 64 == 0) processBlock();
    }
}

void Sha1::finish(u8 digest[20]) {
    u32 messageBytes = total;
    u8 byte = 0x80;
    do {
        update(&byte, 1);
        byte = 0;
    } while (total % 64 != 56);
    u8 bits[8] = { 0, 0, 0, (u8)(messageBytes >> 29), (u8)(messageBytes >> 21), (u8)(messageBytes >> 13),
                   (u8)(messageBytes >> 5), (u8)(messageBytes << 3) };
    update(bits, 8);
    for (u32 i = 0; i < 20; i++) digest[i] = (u8)(state[i / 4] >> (24 - 8 * (i % 4)));
}

HmacSha1::HmacSha1(const u8* key, u32 length) {
    u8 pad[64];
    for (u32 i = 0; i < 64; i++) pad[i] = (i < length ? key[i] : 0) ^ 0x36;
    inner.update(pad, 64);
    for (u8& byte : pad) byte ^= 0x36 ^ 0x5C;
    outer.update(pad, 64);
}

void HmacSha1::compute(const void* data, u32 length, u8 digest[20]) const {
    Sha1 hash = inner;
    hash.update(data, length);
    hash.finish(digest);
    hash = outer;
    hash.update(digest, 20);
    hash.finish(digest);
}

void wpaPasswordKey(const char* password, u32 passwordLength, const char* name, u32 nameLength, u8 key[32]) {
    HmacSha1 hmac((const u8*)password, passwordLength);
    for (u32 part = 0; part < 2; part++) {
        u8 salt[32 + 4], round[20], sum[20];
        for (u32 i = 0; i < nameLength; i++) salt[i] = (u8)name[i];
        for (u32 i = 0; i < 4; i++) salt[nameLength + i] = i == 3 ? (u8)(part + 1) : 0;
        hmac.compute(salt, nameLength + 4, round);
        for (u32 i = 0; i < 20; i++) sum[i] = round[i];
        for (u32 n = 1; n < 4096; n++) {
            hmac.compute(round, 20, round);
            for (u32 i = 0; i < 20; i++) sum[i] ^= round[i];
        }
        for (u32 i = 0; i < 20 && part * 20 + i < 32; i++) key[part * 20 + i] = sum[i];
    }
}
