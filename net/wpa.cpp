/**
 * @file wpa.cpp
 * @brief WPA2 handshake implementation (API documented in wpa.h).
 * @author Érick Radmann
 */

#include "wpa.h"
#include "sha1.h"

/* offsets in an EAPOL-Key message */
#define AT_KIND        1u
#define AT_BODY_LENGTH 2u
#define AT_DESCRIPTOR  4u
#define AT_INFO        5u
#define AT_COUNTER     9u
#define AT_NONCE       17u
#define AT_GROUP_USED  65u
#define AT_MIC         81u
#define AT_DATA_LENGTH 97u
#define AT_DATA        99u

#define KIND_KEY       3u
#define DESCRIPTOR_RSN 2u

#define INFO_VERSION_MASK 0x0007u
#define INFO_VERSION_AES  0x0002u
#define INFO_PAIRWISE     0x0008u
#define INFO_ACK          0x0080u
#define INFO_MIC          0x0100u
#define INFO_SECURE       0x0200u
#define INFO_ENCRYPTED    0x1000u

#define ELEMENT_RSN    48u
#define ELEMENT_VENDOR 221u
#define SUITE_TKIP     2u
#define SUITE_CCMP     4u
#define SUITE_PASSWORD 2u
#define RSN_MFP_REQUIRED 0x40u

static const u8 suitePrefix[3] = { 0x00, 0x0F, 0xAC };

static const u8 clientElement[22] = { ELEMENT_RSN, 20, 1, 0, 0x00, 0x0F, 0xAC, SUITE_CCMP, 1, 0, 0x00, 0x0F, 0xAC, SUITE_CCMP,
                                      1, 0, 0x00, 0x0F, 0xAC, SUITE_PASSWORD, 0, 0 };
#define AT_GROUP_SUITE 7u

/**
 * @brief Copies bytes.
 * @param to destination
 * @param from source
 * @param length number of bytes
 * @author Érick Radmann
 */
static void copy(u8* to, const u8* from, u32 length) {
    for (u32 i = 0; i < length; i++) to[i] = from[i];
}

/**
 * @brief Compares secrets in constant time.
 * @param a bytes
 * @param b bytes
 * @param length number of bytes
 * @return true if they are equal
 * @author Érick Radmann
 */
static bool same(const u8* a, const u8* b, u32 length) {
    u8 difference = 0;
    for (u32 i = 0; i < length; i++) difference |= a[i] ^ b[i];
    return difference == 0;
}

/**
 * @brief Reads a big-endian number.
 * @param p first byte
 * @param length number of bytes, up to 8
 * @return value
 * @author Érick Radmann
 */
static u64 bigEndian(const u8* p, u32 length) {
    u64 value = 0;
    for (u32 i = 0; i < length; i++) value = value << 8 | p[i];
    return value;
}

void Wpa::begin(const u8 key[32], const u8 accessPoint[6], const u8 client[6], const u8* element, const u8 random[32]) {
    pairwise.valid = derived = finished = counterKnown = false;
    for (Key& k : group) k.valid = false;
    sent = 0;
    copy(passwordKey, key, 32);
    copy(ownNonce, random, 32);
    copy(announced, element, element[1] + 2u);
    copy(ownElement, clientElement, sizeof(ownElement));
    ownElement[AT_GROUP_SUITE] = element[AT_GROUP_SUITE];
    groupIsTkip = element[AT_GROUP_SUITE] == SUITE_TKIP;
    bool clientFirst = bigEndian(client, 6) < bigEndian(accessPoint, 6);
    copy(addresses, clientFirst ? client : accessPoint, 6);
    copy(addresses + 6, clientFirst ? accessPoint : client, 6);
}

const char* Wpa::unsupported(const u8* element) {
    static const char malformed[] = "the network announces unknown security";
    u32 length = element[1];
    const u8* p = element + 2;
    if (length < 10 || length + 2 > RSN_ELEMENT_MAX || p[0] != 1 || p[1] != 0) return malformed;
    if (!same(p + 2, suitePrefix, 3) || (p[5] != SUITE_CCMP && p[5] != SUITE_TKIP)) return malformed;
    u32 at = 6;
    static const u8 needed[2] = { SUITE_CCMP, SUITE_PASSWORD };
    for (u8 wanted : needed) {
        if (at + 2 > length) return malformed;
        u32 count = p[at] | (u32)p[at + 1] << 8;
        at += 2;
        if (count > (length - at) / 4) return malformed;
        bool found = false;
        for (u32 i = 0; i < count; i++, at += 4) found = found || (same(p + at, suitePrefix, 3) && p[at + 3] == wanted);
        if (!found) return wanted == SUITE_CCMP ? "the network does not offer AES" : "only WPA2 with a password is supported, not WPA3 or company logins";
    }
    if (at + 2 <= length && (p[at] & RSN_MFP_REQUIRED) != 0) return "the network requires protected management frames, which are not supported";
    return nullptr;
}

void Wpa::derive(const u8* accessPointNonce) {
    static const char label[] = "Pairwise key expansion";
    copy(otherNonce, accessPointNonce, 32);
    bool ownFirst = false;
    for (u32 i = 0; i < 32; i++) {
        if (ownNonce[i] == otherNonce[i]) continue;
        ownFirst = ownNonce[i] < otherNonce[i];
        break;
    }
    u8 input[sizeof(label) + 12 + 64 + 1]; /* the label goes with its final zero */
    copy(input, (const u8*)label, sizeof(label));
    copy(input + sizeof(label), addresses, 12);
    copy(input + sizeof(label) + 12, ownFirst ? ownNonce : otherNonce, 32);
    copy(input + sizeof(label) + 44, ownFirst ? otherNonce : ownNonce, 32);
    HmacSha1 hmac(passwordKey, 32);
    for (u32 part = 0; part * 20 < sizeof(pending); part++) {
        u8 digest[20];
        input[sizeof(input) - 1] = (u8)part;
        hmac.compute(input, sizeof(input), digest);
        u32 left = sizeof(pending) - part * 20;
        copy(pending + part * 20, digest, left < 20 ? left : 20);
    }
    derived = true;
}

bool Wpa::readKeyData(const u8* data, u32 length, const u8* used, bool checkElement) {
    bool elementOk = !checkElement, keyOk = false;
    u32 keySize = groupIsTkip ? TKIP_KEY_SIZE : 16;
    for (u32 at = 0; at + 2 <= length;) {
        u32 type = data[at], size = data[at + 1];
        const u8* value = data + at + 2;
        if (type == ELEMENT_VENDOR && size == 0) break; /* padding */
        if (size > length - at - 2) return false;
        if (type == ELEMENT_RSN && checkElement) {
            /* SECURITY: a different element means somebody forged the announcement to weaken the network */
            if (size != announced[1] || !same(data + at, announced, size + 2)) return false;
            elementOk = true;
            checkElement = false;
        } else if (type == ELEMENT_VENDOR && size == 6 + keySize && same(value, suitePrefix, 3) && value[3] == 1) {
            Key& key = group[value[4] & 3];
            if (!key.valid || !same(key.secret, value + 6, keySize)) { /* the same key again keeps its counter */
                copy(key.secret, value + 6, keySize);
                key.cipher.setKey(key.secret);
                key.received = 0;
                for (u32 i = 6; i > 0; i--) key.received = key.received << 8 | used[i - 1];
                key.valid = true;
            }
            keyOk = true;
        }
        at += 2 + size;
    }
    return elementOk && keyOk;
}

u32 Wpa::build(u8* reply, u32 info, const u8* counter, const u8* nonce, const u8* confirmation, const u8* data, u32 dataLength) {
    u32 length = AT_DATA + dataLength;
    for (u32 i = 0; i < length; i++) reply[i] = 0;
    reply[0] = 1;
    reply[AT_KIND] = KIND_KEY;
    reply[AT_BODY_LENGTH + 1] = (u8)(length - 4);
    reply[AT_DESCRIPTOR] = DESCRIPTOR_RSN;
    reply[AT_INFO] = (u8)(info >> 8);
    reply[AT_INFO + 1] = (u8)info;
    copy(reply + AT_COUNTER, counter, 8);
    if (nonce != nullptr) copy(reply + AT_NONCE, nonce, 32);
    reply[AT_DATA_LENGTH + 1] = (u8)dataLength;
    copy(reply + AT_DATA, data, dataLength);
    u8 digest[20];
    HmacSha1(confirmation, 16).compute(reply, length, digest);
    copy(reply + AT_MIC, digest, 16);
    return length;
}

u32 Wpa::handle(u8* m, u32 available, bool wasEncrypted, u8* reply) {
    finished = false;
    if (available < AT_DATA || m[AT_KIND] != KIND_KEY || m[AT_DESCRIPTOR] != DESCRIPTOR_RSN) return 0;
    u32 length = 4 + (u32)bigEndian(m + AT_BODY_LENGTH, 2);
    u32 dataLength = (u32)bigEndian(m + AT_DATA_LENGTH, 2);
    if (length > available || length < AT_DATA || dataLength > length - AT_DATA) return 0;
    u32 info = (u32)bigEndian(m + AT_INFO, 2);
    if ((info & INFO_VERSION_MASK) != INFO_VERSION_AES || (info & INFO_ACK) == 0) return 0;

    if ((info & INFO_MIC) == 0) { /* message 1 */
        /* SECURITY: it is not authenticated, so a stranger must not restart a finished handshake */
        if ((info & INFO_PAIRWISE) == 0 || (pairwise.valid && !wasEncrypted)) return 0;
        if (!derived || !same(otherNonce, m + AT_NONCE, 32)) derive(m + AT_NONCE);
        return build(reply, INFO_VERSION_AES | INFO_PAIRWISE | INFO_MIC, m + AT_COUNTER, ownNonce, pending,
                     ownElement, sizeof(ownElement));
    }

    if (!derived) return 0;
    if (counterKnown && bigEndian(m + AT_COUNTER, 8) <= bigEndian(counter, 8)) return 0;
    u8 mic[16], digest[20];
    copy(mic, m + AT_MIC, 16);
    for (u32 i = 0; i < 16; i++) m[AT_MIC + i] = 0;
    HmacSha1(pending, 16).compute(m, length, digest);
    if (!same(mic, digest, 16)) return 0;
    copy(counter, m + AT_COUNTER, 8);
    counterKnown = true;

    if ((info & INFO_ENCRYPTED) == 0) return 0;
    Aes128 encryption;
    encryption.setKey(pending + 16);
    if (!encryption.unwrap(m + AT_DATA, dataLength)) return 0;
    bool isPairwise = (info & INFO_PAIRWISE) != 0;
    if (isPairwise && !same(otherNonce, m + AT_NONCE, 32)) return 0;
    if (!readKeyData(m + AT_DATA + 8, dataLength - 8, m + AT_GROUP_USED, isPairwise)) return 0;
    finished = isPairwise;
    return build(reply, INFO_VERSION_AES | INFO_MIC | INFO_SECURE | (isPairwise ? INFO_PAIRWISE : 0), m + AT_COUNTER,
                 nullptr, pending, nullptr, 0);
}

void Wpa::installPairwise() {
    /* SECURITY: installing the same key again would reuse packet numbers (KRACK) */
    if (!finished || (pairwise.valid && same(pairwise.secret, pending + 32, 16))) return;
    copy(pairwise.secret, pending + 32, 16);
    pairwise.cipher.setKey(pairwise.secret);
    pairwise.received = 0;
    sent = 0;
    pairwise.valid = true;
}
