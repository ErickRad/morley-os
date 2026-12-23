/**
 * @file sha256.cpp
 * @brief Implementacao de SHA-256 (API documentada em sha256.h).
 * @author Érick Radmann
 */

#include "sha256.h"

static const u32 K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static const u32 initialState[8] = {
    0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
};

/**
 * @brief Rotacao para a direita.
 * @param x valor
 * @param n quantidade de bits
 * @return valor rotacionado
 * @author Érick Radmann
 */
static inline u32 rotr(u32 x, u32 n) {
    return (x >> n) | (x << (32 - n));
}

Sha256::Sha256() : total(0) {
    for (u32 i = 0; i < 8; i++) state[i] = initialState[i];
}

void Sha256::processBlock() {
    u32 w[64];
    for (u32 i = 0; i < 16; i++) {
        w[i] = (u32)block[4 * i] << 24 | (u32)block[4 * i + 1] << 16 | (u32)block[4 * i + 2] << 8 | block[4 * i + 3];
    }
    for (u32 i = 16; i < 64; i++) {
        u32 s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        u32 s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    u32 v[8];
    for (u32 i = 0; i < 8; i++) v[i] = state[i];
    for (u32 i = 0; i < 64; i++) {
        u32 s1 = rotr(v[4], 6) ^ rotr(v[4], 11) ^ rotr(v[4], 25);
        u32 t1 = v[7] + s1 + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K[i] + w[i];
        u32 s0 = rotr(v[0], 2) ^ rotr(v[0], 13) ^ rotr(v[0], 22);
        u32 t2 = s0 + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        for (u32 j = 7; j > 0; j--) v[j] = v[j - 1];
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (u32 i = 0; i < 8; i++) state[i] += v[i];
}

void Sha256::update(const void* data, u32 length) {
    for (u32 i = 0; i < length; i++) {
        block[total++ % 64] = ((const u8*)data)[i];
        if (total % 64 == 0) processBlock();
    }
}

void Sha256::finish(u8 digest[32]) {
    u32 messageBytes = total;
    u8 byte = 0x80;
    do {
        update(&byte, 1);
        byte = 0;
    } while (total % 64 != 56);
    u8 bits[8] = { 0, 0, 0, (u8)(messageBytes >> 29), (u8)(messageBytes >> 21), (u8)(messageBytes >> 13),
                   (u8)(messageBytes >> 5), (u8)(messageBytes << 3) };
    update(bits, 8);
    for (u32 i = 0; i < 32; i++) digest[i] = (u8)(state[i / 4] >> (24 - 8 * (i % 4)));
}
