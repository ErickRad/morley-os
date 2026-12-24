/**
 * @file p256Test.cpp
 * @brief Checks P-256 on the PC with the vectors of RFC 6979, and the keys at the ends of the range.
 * @author Érick Radmann
 */
#include "../crypto/p256.cpp"
#include "../crypto/sha256.cpp"

/**
 * @brief Compares bytes with their hexadecimal text, and ends the test if they differ.
 * @param bytes 64 bytes
 * @param text 128 digits
 * @author Érick Radmann
 */
static void check(const u8* bytes, const char* text) {
    char got[129];
    for (int i = 0; i < 64; i++) sprintf(got + 2 * i, "%02x", bytes[i]);
    if (strcmp(got, text) == 0) return;
    printf("FAIL P-256\n  got      %s\n  expected %s\n", got, text);
    exit(1);
}

int main() {
    const char* secretText = "c9afa9d845ba75166b5c215767b1d6934e50c3db36e89b127b8a622b120f6721";
    u8 secret[32], digest[32], result[64];
    for (int i = 0; i < 32; i++) sscanf(secretText + 2 * i, "%2hhx", &secret[i]);
    P256::publicKey(secret, result);
    check(result, "60fed4ba255a9d31c961eb74c6356d68c049b8923b61fa6ce669622e60f29fb67903fe1008b8bc99a41ae9e95628bc64f2f1b20c2d7e9f5177a3c294d4462299");
    const char* const messages[2][2] = {
        { "sample", "efd48b2aacb6a8fd1140dd9cd45e81d69d2c877b56aaf991c34d0ea84eaf3716f7cb1c942d657c41d436c7a1b6e29f65f3e900dbb9aff4064dc4ab2f843acda8" },
        { "test", "f1abb023518351cd71d881567b1ea663ed3efcf6c5132b354f28d3b0b7d38367019f4113742a2b14bd25926b49c649155f267e60d3814b4c0cc84250e46f0083" },
    };
    for (auto& m : messages) {
        Sha256 hash;
        hash.update(m[0], strlen(m[0]));
        hash.finish(digest);
        P256::sign(secret, digest, result);
        check(result, m[1]);
    }
    memset(secret, 0, 32);
    bool isZeroRefused = !P256::publicKey(secret, result);
    secret[31] = 1;
    P256::publicKey(secret, result);
    check(result, "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c2964fe342e2fe1a7f9b8ee7eb4a7c0f9e162bce33576b315ececbb6406837bf51f5");
    write(secret, order.value);
    bool isOrderRefused = !P256::publicKey(secret, result);
    secret[31]--; /* the opposite of the generator */
    P256::publicKey(secret, result);
    check(result, "6b17d1f2e12c4247f8bce6e563a440f277037d812deb33a0f4a13945d898c296b01cbd1c01e58065711814b583f061e9d431cca994cea1313449bf97c840ae0a");
    if (!isZeroRefused || !isOrderRefused) return puts("FAIL P-256 range"), 1;
    puts("ok   P-256");
}
