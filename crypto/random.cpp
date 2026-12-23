/**
 * @file random.cpp
 * @brief Generator implementation (API documented in random.h).
 * @author Érick Radmann
 */

#include "random.h"
#include "hwRegs.h"
#include "monocypher.h"

static u8 key[32];

void Random::noise(u8 out[32]) {
    crypto_blake2b_ctx ctx;
    crypto_blake2b_init(&ctx, 32);
    for (u32 i = 0; i < 256; i++) {
        u32 sample[2] = { readReg32(RNG_DATA_REG), 0 };
        __asm__ volatile("rsr.ccount %0" : "=r"(sample[1]));
        crypto_blake2b_update(&ctx, (const u8*)sample, sizeof(sample));
    }
    crypto_blake2b_final(&ctx, out);
}

void Random::init(const u8* seed, u32 length, u8 nextSeed[32]) {
    u8 fresh[32];
    noise(fresh);
    crypto_blake2b_ctx ctx;
    crypto_blake2b_init(&ctx, sizeof(key));
    crypto_blake2b_update(&ctx, key, sizeof(key)); /* previous state, if any */
    crypto_blake2b_update(&ctx, seed, length);
    crypto_blake2b_update(&ctx, fresh, sizeof(fresh));
    crypto_blake2b_final(&ctx, key);
    fill(nextSeed, 32);
}

void Random::fill(u8* out, u32 length) {
    static const u8 nonce[8] = { 0 };
    u8 nextKey[32];
    /* the key changes on every use: a leaked state does not reveal past output */
    crypto_chacha20_djb(nextKey, nullptr, sizeof(nextKey), key, nonce, 0);
    crypto_chacha20_djb(out, nullptr, length, key, nonce, 1);
    for (u32 i = 0; i < sizeof(key); i++) key[i] = nextKey[i];
    crypto_wipe(nextKey, sizeof(nextKey));
}
