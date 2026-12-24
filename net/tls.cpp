/**
 * @file tls.cpp
 * @brief TLS 1.3 implementation (API documented in tls.h).
 * @author Érick Radmann
 */

#include "tls.h"
#include "hmac.h"
#include "monocypher.h"
#include "p256.h"
#include "random.h"
#include "scheduler.h"

/* kinds of record */
#define CHANGE_CIPHER 20u
#define ALERT         21u
#define HANDSHAKE     22u
#define DATA          23u

/* alerts */
#define CLOSE_NOTIFY       0u
#define UNEXPECTED_MESSAGE 10u
#define BAD_RECORD         20u
#define RECORD_OVERFLOW    22u
#define HANDSHAKE_FAILURE  40u
#define ILLEGAL_PARAMETER  47u
#define DECODE_ERROR       50u
#define DECRYPT_ERROR      51u
#define PROTOCOL_VERSION   70u

#define HEADER   5u
#define MAC      16u
#define FINISHED 36u /* bytes of the message */

/**
 * @brief Copies bytes.
 * @param to destination
 * @param from source
 * @param length number of bytes
 * @return first byte after the copy
 * @author Érick Radmann
 */
static u8* put(u8* to, const void* from, u32 length) {
    for (u32 i = 0; i < length; i++) *to++ = ((const u8*)from)[i];
    return to;
}

/* ------------------------------------------------------------- certificate */

/**
 * @brief Writes a signature as DER: a sequence of two integers.
 * @param to destination, up to 72 bytes
 * @param signature r and s
 * @return bytes written
 * @author Érick Radmann
 */
static u32 putSignature(u8* to, const u8 signature[64]) {
    u8* p = to + 2;
    for (u32 part = 0; part < 64; part += 32) {
        const u8* number = signature + part;
        u32 skip = 0;
        while (skip < 31 && number[skip] == 0) skip++;
        bool isPadded = number[skip] >= 0x80; /* or it would be negative */
        *p++ = 0x02;
        *p++ = (u8)(32 - skip + isPadded);
        if (isPadded) *p++ = 0;
        p = put(p, number + skip, 32 - skip);
    }
    to[0] = 0x30;
    to[1] = (u8)(p - to - 2);
    return (u32)(p - to);
}

void Tls::identify(const u8 secret[SECRET_BYTES], u32 address, Identity* identity) {
    static const u8 version[] = { 0x30, 0x81, 217, 0xA0, 3, 2, 1, 2, 0x02, 16 }; /* 217 bytes to sign, version 3, serial number */
    static const u8 algorithm[] = { 0x30, 10, 0x06, 8, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 4, 3, 2 }; /* ECDSA with SHA-256 */
    static const u8 name[] = { 0x30, 17, 0x31, 15, 0x30, 13, 0x06, 3, 0x55, 4, 3, 0x0C, 6, 'M', 'o', 'r', 'l', 'e', 'y' };
    static const u8 validity[] = "\x30\x1E\x17\x0D" "250101000000Z" "\x17\x0D" "491231235959Z";
    static const u8 publicKey[] = { 0x30, 89, 0x30, 19, 0x06, 7, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 2, 1,
                                    0x06, 8, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 3, 1, 7, 0x03, 66, 0, 4 }; /* a point of P-256 */
    static const u8 extensions[] = { 0xA3, 19, 0x30, 17, 0x30, 15, 0x06, 3, 0x55, 29, 17, 0x04, 8, 0x30, 6, 0x87, 4 }; /* it belongs to an address */

    const u8 addressBytes[4] = { (u8)(address >> 24), (u8)(address >> 16), (u8)(address >> 8), (u8)address };
    u8 point[64], digest[32], signature[64];
    P256::publicKey(secret, point);
    Sha256 serial; /* browsers refuse two different certificates with the same number */
    serial.update(point, sizeof(point));
    serial.update(addressBytes, sizeof(addressBytes));
    serial.finish(digest);
    digest[0] = (u8)((digest[0] & 0x3F) | 0x40);

    identity->length = 0;
    put(identity->secret, secret, SECRET_BYTES);
    u8 *start = identity->certificate + 4, *p = start;
    p = put(p, version, sizeof(version));
    p = put(p, digest, 16);
    p = put(p, algorithm, sizeof(algorithm));
    p = put(p, name, sizeof(name));
    p = put(p, validity, sizeof(validity) - 1);
    p = put(p, name, sizeof(name));
    p = put(p, publicKey, sizeof(publicKey));
    p = put(p, point, sizeof(point));
    p = put(p, extensions, sizeof(extensions));
    p = put(p, addressBytes, sizeof(addressBytes));

    Sha256 hash;
    hash.update(start, (u32)(p - start));
    hash.finish(digest);
    P256::sign(secret, digest, signature);
    p = put(p, algorithm, sizeof(algorithm));
    u32 length = putSignature(p + 3, signature);
    p[0] = 0x03;
    p[1] = (u8)(length + 1);
    p[2] = 0;
    p += 3 + length;

    u32 whole = (u32)(p - start);
    const u8 header[] = { 0x30, 0x82, (u8)(whole >> 8), (u8)whole };
    put(identity->certificate, header, sizeof(header));
    Sha256 print;
    print.update(identity->certificate, whole + 4);
    print.finish(identity->fingerprint);
    identity->length = whole + 4;
}

/* -------------------------------------------------------------------- keys */

/**
 * @brief HKDF-Expand-Label, for results of up to 32 bytes.
 * @param secret 32 bytes
 * @param label name, without "tls13 "
 * @param context 32 bytes, or nullptr for none
 * @param result receives the bytes; may be the secret itself
 * @param length number of bytes
 * @author Érick Radmann
 */
static void expand(const u8 secret[32], const char* label, const u8* context, u8* result, u32 length) {
    u8 text[64], *p = text + 3;
    p = put(p, "tls13 ", 6);
    while (*label != '\0') *p++ = (u8)*label++;
    text[0] = 0;
    text[1] = (u8)length;
    text[2] = (u8)(p - text - 3);
    *p++ = context != nullptr ? 32 : 0;
    if (context != nullptr) p = put(p, context, 32);
    *p++ = 1;
    u8 block[32];
    Hmac(secret, 32).sign(text, (u32)(p - text), block);
    put(result, block, length);
    crypto_wipe(block, sizeof(block));
}

/**
 * @brief Goes to the next stage of the key schedule.
 * @param secret 32 bytes of this stage; receives those of the next one
 * @param input 32 bytes to mix
 * @author Érick Radmann
 */
static void advance(u8 secret[32], const u8 input[32]) {
    u8 empty[32];
    Sha256().finish(empty);
    expand(secret, "derived", empty, secret, 32);
    Hmac(secret, 32).sign(input, 32, secret);
}

/**
 * @brief Calculates the end of the handshake, which proves that both sides saw the same messages.
 * @param secret secret of who sends it
 * @param transcript messages so far
 * @param message receives FINISHED bytes
 * @author Érick Radmann
 */
static void makeFinished(const u8 secret[32], Sha256 transcript, u8 message[FINISHED]) {
    static const u8 header[] = { 20, 0, 0, 32 };
    u8 key[32], digest[32];
    expand(secret, "finished", nullptr, key, sizeof(key));
    transcript.finish(digest);
    put(message, header, sizeof(header));
    Hmac(key, sizeof(key)).sign(digest, sizeof(digest), message + sizeof(header));
    crypto_wipe(key, sizeof(key));
}

/**
 * @brief Prepares one direction.
 * @param keys receives the keys
 * @param secret traffic secret
 * @author Érick Radmann
 */
void Tls::setKeys(Keys* keys, const u8 secret[32]) {
    expand(secret, "key", nullptr, keys->key, sizeof(keys->key));
    expand(secret, "iv", nullptr, keys->iv, sizeof(keys->iv));
    keys->count = 0;
}

/**
 * @brief Calculates the number used once of the next record.
 * @param keys direction
 * @param result receives 12 bytes
 * @author Érick Radmann
 */
void Tls::nonce(const Keys& keys, u8 result[12]) {
    put(result, keys.iv, 12);
    for (u32 i = 0; i < 4; i++) result[8 + i] ^= (u8)(keys.count >> (24 - 8 * i));
}

/* ----------------------------------------------------------------- records */

/**
 * @brief Sends one record, encrypted if the keys are ready.
 * @param type kind
 * @param data contents; may already be at their place in out
 * @param length up to OUT_MAX
 * @author Érick Radmann
 */
void Tls::send(u8 type, const u8* data, u32 length) {
    u8* body = out + HEADER;
    if (data != body) put(body, data, length);
    bool encrypts = isSealed && type != CHANGE_CIPHER;
    u32 whole = encrypts ? length + 1 + MAC : length;
    const u8 header[HEADER] = { encrypts ? (u8)DATA : type, 3, 3, (u8)(whole >> 8), (u8)whole };
    put(out, header, HEADER);
    if (encrypts) {
        body[length] = type;
        u8 once[12];
        nonce(writing, once);
        crypto_aead_ctx context;
        crypto_aead_init_ietf(&context, writing.key, once);
        crypto_aead_write(&context, body, body + length + 1, out, HEADER, body, length + 1);
        crypto_wipe(&context, sizeof(context));
        writing.count++;
    }
    Ip::write(link, out, HEADER + whole);
}

/**
 * @brief Gives up.
 * @param reason alert for the client
 * @return false
 * @author Érick Radmann
 */
bool Tls::refuse(u8 reason) {
    const u8 alert[2] = { 2, reason };
    if (!isBroken) send(ALERT, alert, sizeof(alert));
    isBroken = true;
    return false;
}

/**
 * @brief Collects a record, without waiting.
 * @return true if it is complete
 * @author Érick Radmann
 */
bool Tls::receive() {
    u8* record = in + base;
    char c;
    while (!isBroken) {
        u32 length = have < HEADER ? 0 : (u32)record[3] << 8 | record[4];
        if (have >= HEADER && (length == 0 || length > IN_MAX - base - HEADER)) return refuse(RECORD_OVERFLOW);
        if (have >= HEADER && have == HEADER + length) return true;
        if (!Ip::read(link, &c)) return false;
        record[have++] = (u8)c;
    }
    return false;
}

/**
 * @brief Waits for a record during the handshake.
 * @param start tick when the handshake started
 * @param limitMs time that the client has
 * @return false if it did not come
 * @author Érick Radmann
 */
bool Tls::waitRecord(u32 start, u32 limitMs) {
    while (!receive()) {
        if (isBroken || !Ip::isOpen(link) || Scheduler::currentTick() - start > limitMs) return false;
        Scheduler::sleepTicks(1);
    }
    return true;
}

/**
 * @brief Decrypts the record received, leaving its contents between at and end.
 * @param type receives the kind
 * @return false if it is not authentic
 * @author Érick Radmann
 */
bool Tls::decrypt(u8* type) {
    u32 length = have - HEADER;
    have = 0;
    if (in[0] != DATA) return refuse(UNEXPECTED_MESSAGE);
    if (length < 1 + MAC) return refuse(BAD_RECORD);
    length -= MAC;
    u8 once[12];
    nonce(reading, once);
    crypto_aead_ctx context;
    crypto_aead_init_ietf(&context, reading.key, once);
    int problem = crypto_aead_read(&context, in + HEADER, in + HEADER + length, in, HEADER, in + HEADER, length);
    crypto_wipe(&context, sizeof(context));
    if (problem != 0) return refuse(BAD_RECORD);
    reading.count++;
    at = HEADER;
    end = HEADER + length;
    while (end > at && in[end - 1] == 0) end--; /* zeros hide the real size; the kind comes before them */
    if (end == at) return refuse(UNEXPECTED_MESSAGE);
    *type = in[--end];
    return true;
}

bool Tls::read(char* c) {
    while (at == end) {
        u8 type;
        if (!receive() || !decrypt(&type)) return false;
        if (type == ALERT) {
            isBroken = true; /* the client leaves; it needs no answer */
        } else if (type != DATA) {
            refuse(UNEXPECTED_MESSAGE); /* a change of keys, which no browser does in such short conversations */
        }
        if (isBroken) at = end = 0;
        if (isBroken) return false;
    }
    *c = (char)in[at++];
    return true;
}

bool Tls::isOpen() const { return at != end || (!isBroken && Ip::isOpen(link)); }

void Tls::write(const u8* data, u32 length) {
    for (u32 n; length > 0 && !isBroken; data += n, length -= n) {
        n = length < OUT_MAX ? length : OUT_MAX;
        send(DATA, data, n);
    }
}

void Tls::close() {
    static const u8 goodbye[2] = { 1, CLOSE_NOTIFY };
    if (!isBroken) send(ALERT, goodbye, sizeof(goodbye));
    crypto_wipe(this, sizeof(*this));
    isBroken = true;
}

/* --------------------------------------------------------------- handshake */

/**
 * @brief Reads numbers and lists from a message, without leaving it.
 * @author Érick Radmann
 */
struct Reader {
    const u8 *at, *end;
    bool isBad;

    /**
     * @brief Takes some bytes.
     * @param count number of bytes
     * @return them; if they are missing, isBad is set and they must not be read
     * @author Érick Radmann
     */
    const u8* take(u32 count) {
        if (count > (u32)(end - at)) {
            isBad = true;
            count = (u32)(end - at);
        }
        at += count;
        return at - count;
    }

    /**
     * @brief Reads a number.
     * @param bytes its size
     * @return number, 0 if it is missing
     * @author Érick Radmann
     */
    u32 number(u32 bytes) {
        const u8* p = take(bytes);
        u32 value = 0;
        for (u32 i = 0; i < bytes && !isBad; i++) value = value << 8 | p[i];
        return value;
    }

    /**
     * @brief Reads a list that comes after its size.
     * @param bytes how many bytes the size has
     * @return reader of the list
     * @author Érick Radmann
     */
    Reader list(u32 bytes) {
        u32 length = number(bytes);
        const u8* p = take(length);
        return { p, at, isBad };
    }

    /**
     * @brief Looks for a number of two bytes in the rest of this list.
     * @param wanted number
     * @return true if it is there
     * @author Érick Radmann
     */
    bool has(u32 wanted) {
        bool found = false;
        while (at != end && !isBad) found |= number(2) == wanted;
        return found && !isBad;
    }
};

/**
 * @brief Reads what the client wants, which is at the start of in.
 * @param share receives its X25519 key
 * @param session receives the number that must be repeated to it
 * @param sessionLength receives the size of that number
 * @return false if there is nothing in common, or the message is broken
 * @author Érick Radmann
 */
bool Tls::readHello(const u8** share, const u8** session, u32* sessionLength) {
    Reader r = { in + 4, in + base, false };
    r.take(2 + 32);
    Reader id = r.list(1);
    *session = id.at;
    *sessionLength = (u32)(id.end - id.at);
    bool hasCipher = r.list(2).has(0x1303); /* ChaCha20-Poly1305 with SHA-256 */
    r.list(1);
    Reader extensions = r.list(2);
    if (r.isBad || extensions.isBad || *sessionLength > 32) return refuse(DECODE_ERROR);
    bool hasVersion = false, hasSignature = false;
    *share = nullptr;
    while (extensions.at != extensions.end) {
        u32 type = extensions.number(2);
        Reader e = extensions.list(2);
        if (extensions.isBad) return refuse(DECODE_ERROR);
        if (type == 43) hasVersion = e.list(1).has(0x0304);
        if (type == 13) hasSignature = e.list(2).has(0x0403); /* P-256 with SHA-256 */
        if (type != 51) continue;
        for (Reader keys = e.list(2); keys.at != keys.end && !keys.isBad;) {
            u32 group = keys.number(2);
            Reader key = keys.list(2);
            if (group == 29 && !key.isBad && key.end - key.at == 32) *share = key.at;
        }
    }
    if (!hasVersion) return refuse(PROTOCOL_VERSION);
    return (hasCipher && hasSignature && *share != nullptr) || refuse(HANDSHAKE_FAILURE);
}

bool Tls::open(Connection* connection, const Identity& identity, u32 limitMs) {
    link = connection;
    u32 start = Scheduler::currentTick();
    do { /* the first message may come in several records: it is put together at the start of the buffer */
        if (!waitRecord(start, limitMs)) return false;
        if (in[base] != HANDSHAKE || in[0 + (base == 0 ? HEADER : 0)] != 1) return refuse(UNEXPECTED_MESSAGE);
        put(in + base, in + base + HEADER, have - HEADER);
        base += have - HEADER;
        have = 0;
    } while (base < 4 || base < 4 + ((u32)in[1] << 16 | (u32)in[2] << 8 | in[3]));
    if (base != 4 + ((u32)in[1] << 16 | (u32)in[2] << 8 | in[3])) return refuse(UNEXPECTED_MESSAGE);

    const u8 *share, *session;
    u32 sessionLength;
    if (!readHello(&share, &session, &sessionLength)) return false;
    Sha256 transcript;
    transcript.update(in, base);

    /* key agreement; the noise is good because the radio is on */
    u8 random[32], own[32], ownShare[32], secret[32], digest[32], client[32], server[32];
    Random::noise(random);
    Random::noise(own);
    crypto_x25519_public_key(ownShare, own);
    crypto_x25519(digest, own, share);
    crypto_wipe(own, sizeof(own));
    static const u8 zeros[32] = {};
    if (crypto_verify32(digest, zeros) == 0) return refuse(ILLEGAL_PARAMETER);
    Hmac(zeros, 32).sign(zeros, 32, secret);
    advance(secret, digest);

    static const u8 choices[] = { 0x13, 0x03, 0, 0, 46, 0, 43, 0, 2, 3, 4, 0, 51, 0, 36, 0, 29, 0, 32 }; /* cipher, TLS 1.3, X25519 */
    u8 *message = out + HEADER, *p = message;
    const u8 helloHeader[] = { 2, 0, 0, (u8)(2 + 32 + 1 + sessionLength + sizeof(choices) + 32), 3, 3 };
    p = put(p, helloHeader, sizeof(helloHeader));
    p = put(p, random, sizeof(random));
    *p++ = (u8)sessionLength;
    p = put(p, session, sessionLength);
    p = put(p, choices, sizeof(choices));
    p = put(p, ownShare, sizeof(ownShare));
    transcript.update(message, (u32)(p - message));
    send(HANDSHAKE, message, (u32)(p - message));
    static const u8 change[] = { 1 };
    send(CHANGE_CIPHER, change, sizeof(change)); /* means nothing; old equipment on the way expects it */

    Sha256 soFar = transcript;
    soFar.finish(digest);
    expand(secret, "c hs traffic", digest, client, 32);
    expand(secret, "s hs traffic", digest, server, 32);
    setKeys(&reading, client);
    setKeys(&writing, server);
    isSealed = true;

    /* no extensions, and the certificate */
    u32 size = identity.length;
    const u8 certificateHeader[] = { 8, 0, 0, 2, 0, 0, 11, 0, (u8)((size + 9) >> 8), (u8)(size + 9), 0,
                                     0, (u8)((size + 5) >> 8), (u8)(size + 5), 0, (u8)(size >> 8), (u8)size };
    p = put(message, certificateHeader, sizeof(certificateHeader));
    p = put(p, identity.certificate, size);
    p = put(p, zeros, 2);
    transcript.update(message, (u32)(p - message));

    /* proof that this side has the key of the certificate */
    Sha256 proof;
    for (u32 i = 0; i < 64; i++) proof.update(" ", 1);
    static const char purpose[] = "TLS 1.3, server CertificateVerify"; /* the final zero is also signed */
    proof.update(purpose, sizeof(purpose));
    soFar = transcript;
    soFar.finish(digest);
    proof.update(digest, sizeof(digest));
    proof.finish(digest);
    u8 signature[64];
    P256::sign(identity.secret, digest, signature);
    u32 length = putSignature(p + 8, signature);
    const u8 proofHeader[] = { 15, 0, 0, (u8)(length + 4), 4, 3, 0, (u8)length };
    put(p, proofHeader, sizeof(proofHeader));
    transcript.update(p, 8 + length);
    p += 8 + length;
    makeFinished(server, transcript, p);
    transcript.update(p, FINISHED);
    p += FINISHED;
    send(HANDSHAKE, message, (u32)(p - message));

    u8 expected[FINISHED];
    makeFinished(client, transcript, expected);
    advance(secret, zeros);
    transcript.finish(digest);
    expand(secret, "s ap traffic", digest, server, 32);
    expand(secret, "c ap traffic", digest, client, 32);
    setKeys(&writing, server);
    crypto_wipe(server, sizeof(server));
    crypto_wipe(secret, sizeof(secret));

    base = 0;
    bool ok;
    while ((ok = waitRecord(start, limitMs)) && in[0] == CHANGE_CIPHER) have = 0;
    u8 type = 0;
    ok = ok && decrypt(&type);
    if (ok && type == ALERT) { /* what happens until the person accepts the certificate */
        isBroken = true;
        ok = false;
    }
    if (ok && (type != HANDSHAKE || end - at != FINISHED)) ok = refuse(UNEXPECTED_MESSAGE);
    if (ok) {
        u8 difference = 0;
        for (u32 i = 0; i < FINISHED; i++) difference |= in[at + i] ^ expected[i];
        if (difference != 0) ok = refuse(DECRYPT_ERROR);
    }
    at = end = 0;
    if (ok) setKeys(&reading, client);
    crypto_wipe(client, sizeof(client));
    return ok;
}
