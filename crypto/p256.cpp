/**
 * @file p256.cpp
 * @brief ECDSA implementation (API documented in p256.h).
 *
 * SECURITY: no branch and no address depends on a secret, except when a candidate is refused, which practically never happens.
 * @author Érick Radmann
 */

#include "p256.h"
#include "hmac.h"

/**
 * @brief Prime number, with what the multiplication needs. The lowest digit of every number comes first.
 * @author Érick Radmann
 */
struct Prime {
    u32 value[8];
    u32 square[8]; /* 2^512 mod value */
    u32 inverse;   /* -1 / value mod 2^32 */
};

/**
 * @brief Point of the curve in projective coordinates, in Montgomery form.
 * @author Érick Radmann
 */
struct Point {
    u32 x[8], y[8], z[8];
};

static const Prime field = {
    { 0xffffffff, 0xffffffff, 0xffffffff, 0x00000000, 0x00000000, 0x00000000, 0x00000001, 0xffffffff },
    { 0x00000003, 0x00000000, 0xffffffff, 0xfffffffb, 0xfffffffe, 0xffffffff, 0xfffffffd, 0x00000004 }, 1
};
static const Prime order = {
    { 0xfc632551, 0xf3b9cac2, 0xa7179e84, 0xbce6faad, 0xffffffff, 0xffffffff, 0x00000000, 0xffffffff },
    { 0xbe79eea2, 0x83244c95, 0x49bd6fa6, 0x4699799c, 0x2b6bec59, 0x2845b239, 0xf3d95620, 0x66e12d94 }, 0xee00bc4f
};
/* in Montgomery form */
static const u32 curveB[8] = { 0x29c4bddf, 0xd89cdf62, 0x78843090, 0xacf005cd, 0xf7212ed6, 0xe5a220ab, 0x04874834, 0xdc30061d };
/* sums of the generator G times 1, 2^64, 2^128 and 2^192, chosen by the bits of the position, from 1: x and y in Montgomery form */
static const u32 sums[15][2][8] = {
    { { 0x18a9143c, 0x79e730d4, 0x5fedb601, 0x75ba95fc, 0x77622510, 0x79fb732b, 0xa53755c6, 0x18905f76 },
      { 0xce95560a, 0xddf25357, 0xba19e45c, 0x8b4ab8e4, 0xdd21f325, 0xd2e88688, 0x25885d85, 0x8571ff18 } },
    { { 0x16a0d2bb, 0x4f922fc5, 0x1a623499, 0x0d5cc16c, 0x57c62c8b, 0x9241cf3a, 0xfd1b667f, 0x2f5e6961 },
      { 0xf5a01797, 0x5c15c70b, 0x60956192, 0x3d20b44d, 0x071fdb52, 0x04911b37, 0x8d6f0f7b, 0xf648f916 } },
    { { 0xe137bbbc, 0x9e566847, 0x8a6a0bec, 0xe434469e, 0x79d73463, 0xb1c42761, 0x133d0015, 0x5abe0285 },
      { 0xc04c7dab, 0x92aa837c, 0x43260c07, 0x573d9f4c, 0x78e6cc37, 0x0c931562, 0x6b6f7383, 0x94bb725b } },
    { { 0xbfe20925, 0x62a8c244, 0x8fdce867, 0x91c19ac3, 0xdd387063, 0x5a96a5d5, 0x21d324f6, 0x61d587d4 },
      { 0xa37173ea, 0xe87673a2, 0x53778b65, 0x23848008, 0x05bab43e, 0x10f8441e, 0x4621efbe, 0xfa11fe12 } },
    { { 0x2cb19ffd, 0x1c891f2b, 0xb1923c23, 0x01ba8d5b, 0x8ac5ca8e, 0xb6d03d67, 0x1f13bedc, 0x586eb04c },
      { 0x27e8ed09, 0x0c35c6e5, 0x1819ede2, 0x1e81a33c, 0x56c652fa, 0x278fd6c0, 0x70864f11, 0x19d5ac08 } },
    { { 0xd2b533d5, 0x62577734, 0xa1bdddc0, 0x673b8af6, 0xa79ec293, 0x577e7c9a, 0xc3b266b1, 0xbb6de651 },
      { 0xb65259b3, 0xe7e9303a, 0xd03a7480, 0xd6a0afd3, 0x9b3cfc27, 0xc5ac83d1, 0x5d18b99b, 0x60b4619a } },
    { { 0x1ae5aa1c, 0xbd6a38e1, 0x49e73658, 0xb8b7652b, 0xee5f87ed, 0x0b130014, 0xaeebffcd, 0x9d0f27b2 },
      { 0x7a730a55, 0xca924631, 0xddbbc83a, 0x9c955b2f, 0xac019a71, 0x07c1dfe0, 0x356ec48d, 0x244a566d } },
    { { 0xf4f8b16a, 0x56f8410e, 0xc47b266a, 0x97241afe, 0x6d9c87c1, 0x0a406b8e, 0xcd42ab1b, 0x803f3e02 },
      { 0x04dbec69, 0x7f0309a8, 0x3bbad05f, 0xa83b85f7, 0xad8e197f, 0xc6097273, 0x5067adc1, 0xc097440e } },
    { { 0xc379ab34, 0x846a56f2, 0x841df8d1, 0xa8ee068b, 0x176c68ef, 0x20314459, 0x915f1f30, 0xf1af32d5 },
      { 0x5d75bd50, 0x99c37531, 0xf72f67bc, 0x837cffba, 0x48d7723f, 0x0613a418, 0xe2d41c8b, 0x23d0f130 } },
    { { 0xd5be5a2b, 0xed93e225, 0x5934f3c6, 0x6fe79983, 0x22626ffc, 0x43140926, 0x7990216a, 0x50bbb4d9 },
      { 0xe57ec63e, 0x378191c6, 0x181dcdb2, 0x65422c40, 0x0236e0f6, 0x41a8099b, 0x01fe49c3, 0x2b100118 } },
    { { 0x9b391593, 0xfc68b5c5, 0x598270fc, 0xc385f5a2, 0xd19adcbb, 0x7144f3aa, 0x83fbae0c, 0xdd558999 },
      { 0x74b82ff4, 0x93b88b8e, 0x71e734c9, 0xd2e03c40, 0x43c0322a, 0x9a7a9eaf, 0x149d6041, 0xe6e4c551 } },
    { { 0x80ec21fe, 0x5fe14bfe, 0xc255be82, 0xf6ce116a, 0x2f4a5d67, 0x98bc5a07, 0xdb7e63af, 0xfad27148 },
      { 0x29ab05b3, 0x90c0b6ac, 0x4e251ae6, 0x37a9a83c, 0xc2aade7d, 0x0a7dc875, 0x9f0e1a84, 0x77387de3 } },
    { { 0xa56c0dd7, 0x1e9ecc49, 0x46086c74, 0xa5cffcd8, 0xf505aece, 0x8f7a1408, 0xbef0c47e, 0xb37b85c0 },
      { 0xcc0e6a8f, 0x3596b6e4, 0x6b388f23, 0xfd6d4bbf, 0xc39cef4e, 0xaba453fa, 0xf9f628d5, 0x9c135ac8 } },
    { { 0x95c8f8be, 0x0a1c7294, 0x3bf362bf, 0x2961c480, 0xdf63d4ac, 0x9e418403, 0x91ece900, 0xc109f9cb },
      { 0x58945705, 0xc2d095d0, 0xddeb85c0, 0xb9083d96, 0x7a40449b, 0x84692b8d, 0x2eee1ee1, 0x9bc3344f } },
    { { 0x42913074, 0x0d5ae356, 0x48a542b1, 0x55491b27, 0xb310732a, 0x469ca665, 0x5f1a4cc1, 0x29591d52 },
      { 0xb84f983f, 0xe76f5b6b, 0x9f5f84e1, 0xbe7eef41, 0x80baa189, 0x1200d496, 0x18ef332c, 0x6376551f } },
};
static const u32 one[8] = { 1 };

/* ---------------------------------------------------------------- numbers */

/**
 * @brief Chooses between two numbers in constant time.
 * @param r receives a if mask is all ones, or keeps its value if mask is 0
 * @param a number
 * @param mask 0 or 0xFFFFFFFF
 * @author Érick Radmann
 */
static void choose(u32 r[8], const u32 a[8], u32 mask) {
    for (u32 i = 0; i < 8; i++) r[i] ^= (r[i] ^ a[i]) & mask;
}

/**
 * @brief Subtracts without reducing.
 * @param r receives a - b
 * @param a number
 * @param b number
 * @return 1 if b is larger
 * @author Érick Radmann
 */
static u32 subtractRaw(u32 r[8], const u32 a[8], const u32 b[8]) {
    u32 borrow = 0;
    for (u32 i = 0; i < 8; i++) {
        u64 v = (u64)a[i] - b[i] - borrow;
        r[i] = (u32)v;
        borrow = (u32)(v >> 32) & 1;
    }
    return borrow;
}

/**
 * @brief Subtracts the prime once, if the number is not smaller than it.
 * @param r number; receives the result
 * @param carry digit above r
 * @param m prime
 * @author Érick Radmann
 */
static void reduce(u32 r[8], u32 carry, const Prime& m) {
    u32 less[8];
    u32 borrow = subtractRaw(less, r, m.value);
    choose(r, less, 0u - (carry | (borrow ^ 1)));
}

/**
 * @brief Adds.
 * @param r receives a + b mod m
 * @param a number
 * @param b number
 * @param m prime
 * @author Érick Radmann
 */
static void add(u32 r[8], const u32 a[8], const u32 b[8], const Prime& m) {
    u64 v = 0;
    for (u32 i = 0; i < 8; i++) {
        v += (u64)a[i] + b[i];
        r[i] = (u32)v;
        v >>= 32;
    }
    reduce(r, (u32)v, m);
}

/**
 * @brief Subtracts in the field of the curve.
 * @param r receives a - b
 * @param a number
 * @param b number
 * @author Érick Radmann
 */
static void subtract(u32 r[8], const u32 a[8], const u32 b[8]) {
    u32 mask = 0u - subtractRaw(r, a, b);
    u64 v = 0;
    for (u32 i = 0; i < 8; i++) {
        v += (u64)r[i] + (field.value[i] & mask);
        r[i] = (u32)v;
        v >>= 32;
    }
}

/**
 * @brief Montgomery multiplication.
 * @param r receives a * b / 2^256 mod m
 * @param a number, may be larger than m
 * @param b number, smaller than m
 * @param m prime
 * @author Érick Radmann
 */
static void multiply(u32 r[8], const u32 a[8], const u32 b[8], const Prime& m) {
    u32 t[10] = {};
    for (u32 i = 0; i < 8; i++) {
        u64 v = 0;
        for (u32 j = 0; j < 8; j++) {
            v = (u64)a[i] * b[j] + t[j] + (u32)(v >> 32);
            t[j] = (u32)v;
        }
        v = (u64)t[8] + (u32)(v >> 32);
        t[8] = (u32)v;
        t[9] = (u32)(v >> 32);
        u32 q = t[0] * m.inverse;
        v = (u64)q * m.value[0] + t[0];
        for (u32 j = 1; j < 8; j++) {
            v = (u64)q * m.value[j] + t[j] + (u32)(v >> 32);
            t[j - 1] = (u32)v;
        }
        v = (u64)t[8] + (u32)(v >> 32);
        t[7] = (u32)v;
        t[8] = t[9] + (u32)(v >> 32);
    }
    reduce(t, t[8], m);
    for (u32 i = 0; i < 8; i++) r[i] = t[i];
}

/**
 * @brief Inverts, by raising to m - 2.
 * @param r receives 1 / a, in Montgomery form
 * @param a number in Montgomery form
 * @param m prime
 * @author Érick Radmann
 */
static void invert(u32 r[8], const u32 a[8], const Prime& m) {
    u32 result[8];
    multiply(result, m.square, one, m);
    for (u32 bit = 256; bit-- > 0;) {
        multiply(result, result, result, m);
        u32 digit = m.value[bit / 32] - (bit < 32 ? 2 : 0); /* the prime is public, and its lowest digit is larger than 2 */
        if ((digit >> bit % 32 & 1) != 0) multiply(result, result, a, m);
    }
    for (u32 i = 0; i < 8; i++) r[i] = result[i];
}

/**
 * @brief Reads a number, with the highest byte first.
 * @param r receives it
 * @param bytes 32 bytes
 * @author Érick Radmann
 */
static void read(u32 r[8], const u8 bytes[32]) {
    for (u32 i = 0; i < 8; i++) {
        const u8* b = bytes + 28 - 4 * i;
        r[i] = (u32)b[0] << 24 | (u32)b[1] << 16 | (u32)b[2] << 8 | b[3];
    }
}

/**
 * @brief Writes a number, with the highest byte first.
 * @param bytes receives 32 bytes
 * @param a number
 * @author Érick Radmann
 */
static void write(u8 bytes[32], const u32 a[8]) {
    for (u32 i = 0; i < 32; i++) bytes[i] = (u8)(a[7 - i / 4] >> (24 - 8 * (i % 4)));
}

/**
 * @brief Tells whether a number may be a secret of the curve.
 * @param a number
 * @return true if it is from 1 to the order less 1
 * @author Érick Radmann
 */
static bool isValid(const u32 a[8]) {
    u32 any = 0, ignored[8];
    for (u32 i = 0; i < 8; i++) any |= a[i];
    bool isSmaller = subtractRaw(ignored, a, order.value) != 0;
    crypto_wipe(ignored, sizeof(ignored));
    return any != 0 && isSmaller;
}

/* ------------------------------------------------------------------ curve */

/**
 * @brief Adds two points, which may be equal or the infinity: algorithm 4 of Renes, Costello and Batina (2015).
 * @param r receives p + q; may be one of them
 * @param p point
 * @param q point
 * @author Érick Radmann
 */
static void add(Point* r, const Point& p, const Point& q) {
    u32 t0[8], t1[8], t2[8], t3[8], t4[8], x[8], y[8], z[8];
    multiply(t0, p.x, q.x, field);
    multiply(t1, p.y, q.y, field);
    multiply(t2, p.z, q.z, field);
    add(t3, p.x, p.y, field);
    add(t4, q.x, q.y, field);
    multiply(t3, t3, t4, field);
    add(t4, t0, t1, field);
    subtract(t3, t3, t4);
    add(t4, p.y, p.z, field);
    add(x, q.y, q.z, field);
    multiply(t4, t4, x, field);
    add(x, t1, t2, field);
    subtract(t4, t4, x);
    add(x, p.x, p.z, field);
    add(y, q.x, q.z, field);
    multiply(x, x, y, field);
    add(y, t0, t2, field);
    subtract(y, x, y);
    multiply(z, curveB, t2, field);
    subtract(x, y, z);
    add(z, x, x, field);
    add(x, x, z, field);
    subtract(z, t1, x);
    add(x, t1, x, field);
    multiply(y, curveB, y, field);
    add(t1, t2, t2, field);
    add(t2, t1, t2, field);
    subtract(y, y, t2);
    subtract(y, y, t0);
    add(t1, y, y, field);
    add(y, t1, y, field);
    add(t1, t0, t0, field);
    add(t0, t1, t0, field);
    subtract(t0, t0, t2);
    multiply(t1, t4, y, field);
    multiply(t2, t0, y, field);
    multiply(y, x, z, field);
    add(r->y, y, t2, field);
    multiply(x, t3, x, field);
    subtract(r->x, x, t1);
    multiply(z, t4, z, field);
    multiply(t1, t3, t0, field);
    add(r->z, z, t1, field);
}

/**
 * @brief Multiplies the generator.
 * @param secret number of times
 * @param x receives the first coordinate
 * @param y receives the second one, or nullptr
 * @author Érick Radmann
 */
static void multiplyGenerator(const u32 secret[8], u32 x[8], u32* y) {
    Point r = {}, step;
    u32 unit[8];
    multiply(unit, field.square, one, field);
    choose(r.y, unit, 0xFFFFFFFF); /* the infinity is 0, 1, 0 */
    for (u32 bit = 64; bit-- > 0;) {
        u32 wanted = 0;
        for (u32 i = 0; i < 4; i++) wanted |= (secret[2 * i + bit / 32] >> bit % 32 & 1) << i;
        step = {};
        choose(step.y, unit, 0xFFFFFFFF);
        for (u32 i = 1; i < 16; i++) { /* reads them all, so that the time does not tell which one is used */
            u32 mask = (u32)((s32)((i ^ wanted) - 1) >> 31);
            choose(step.x, sums[i - 1][0], mask);
            choose(step.y, sums[i - 1][1], mask);
            choose(step.z, unit, mask);
        }
        add(&r, r, r);
        add(&r, r, step);
    }
    u32 inverse[8];
    invert(inverse, r.z, field);
    multiply(x, r.x, inverse, field);
    multiply(x, x, one, field);
    if (y != nullptr) {
        multiply(y, r.y, inverse, field);
        multiply(y, y, one, field);
    }
    crypto_wipe(&r, sizeof(r));
    crypto_wipe(&step, sizeof(step));
}

bool P256::publicKey(const u8 secret[32], u8 result[64]) {
    u32 number[8], x[8], y[8];
    read(number, secret);
    bool ok = isValid(number);
    if (ok) {
        multiplyGenerator(number, x, y);
        write(result, x);
        write(result + 32, y);
    }
    crypto_wipe(number, sizeof(number));
    return ok;
}

void P256::sign(const u8 secret[32], const u8 digest[32], u8 signature[64]) {
    u32 key[8], hash[8], once[8], r[8], s[8];
    read(key, secret);
    read(hash, digest);
    reduce(hash, 0, order);

    /* the number used once comes from the key and the message (RFC 6979): a bad generator cannot reveal the key */
    struct {
        u8 value[32], step, key[32], digest[32];
    } message;
    u8 chain[32] = {};
    for (u8& b : message.value) b = 1;
    write(message.key, key);
    write(message.digest, hash);
    for (message.step = 0; message.step < 2; message.step++) {
        Hmac(chain, 32).sign(&message, sizeof(message), chain);
        Hmac(chain, 32).sign(message.value, 32, message.value);
    }
    for (;;) {
        Hmac(chain, 32).sign(message.value, 32, message.value);
        read(once, message.value);
        if (isValid(once)) {
            multiplyGenerator(once, r, nullptr);
            reduce(r, 0, order);
            /* s = (hash + r * key) / once */
            multiply(once, once, order.square, order);
            invert(once, once, order);
            multiply(s, r, order.square, order);
            multiply(s, key, s, order);
            add(s, s, hash, order);
            multiply(s, s, once, order);
            if (isValid(r) && isValid(s)) break;
        }
        message.step = 0;
        Hmac(chain, 32).sign(&message, 33, chain);
        Hmac(chain, 32).sign(message.value, 32, message.value);
    }
    write(signature, r);
    write(signature + 32, s);
    crypto_wipe(key, sizeof(key));
    crypto_wipe(once, sizeof(once));
    crypto_wipe(&message, sizeof(message));
    crypto_wipe(chain, sizeof(chain));
}
