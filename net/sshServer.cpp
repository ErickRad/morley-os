/**
 * @file sshServer.cpp
 * @brief SSH server implementation (API documented in sshServer.h).
 * @author Érick Radmann
 */

#include "sshServer.h"
#include "kernelHeap.h"
#include "monocypher.h"
#include "monocypher-ed25519.h"
#include "persist.h"
#include "random.h"
#include "scheduler.h"
#include "sha256.h"
#include "uartDriver.h"
#include "vfs.h"

/* tools/morley-ssh.py depends on these two strings */
#define READY_MARKER "\r\nMORLEY-SSH-READY\r\n"
#define END_MARKER   "\r\nMORLEY-SSH-END\r\n"

#define SERVER_VERSION "SSH-2.0-Morley_" MORLEY_VERSION
#define KEX_NAMES "curve25519-sha256,curve25519-sha256@libssh.org,kex-strict-s-v00@openssh.com"
#define HOST_KEY_NAME "ssh-ed25519"
#define CIPHER_NAME "chacha20-poly1305@openssh.com"
#define STRICT_CLIENT_NAME "kex-strict-c-v00@openssh.com"
#define KEEPALIVE_NAME "keepalive@openssh.com"

#define MAX_PACKET 4096u      /* packet_length field */
#define MAX_DATA 1024u        /* data per channel message */
#define WINDOW_SIZE 2048u     /* fits in the UART receive buffer */
#define MAC_SIZE 16u
#define LOGIN_TIMEOUT_MS 30000u /* the console waits meanwhile */
#define KEX_TIMEOUT_MS 15000u
#define OUTPUT_WAIT_MS 5u /* a command that writes many short lines fills the packets */
#define KEEPALIVE_MS 15000u
#define DEAD_PEER_MS 45000u
#define MAX_AUTH_ATTEMPTS 10u

enum Message : u8 {
    MSG_NONE = 0, MSG_DISCONNECT = 1, MSG_IGNORE = 2, MSG_UNIMPLEMENTED = 3, MSG_DEBUG = 4,
    MSG_SERVICE_REQUEST = 5, MSG_SERVICE_ACCEPT = 6, MSG_EXT_INFO = 7, MSG_KEXINIT = 20, MSG_NEWKEYS = 21,
    MSG_ECDH_INIT = 30, MSG_ECDH_REPLY = 31, MSG_AUTH_REQUEST = 50, MSG_AUTH_FAILURE = 51,
    MSG_AUTH_SUCCESS = 52, MSG_AUTH_PK_OK = 60, MSG_GLOBAL_REQUEST = 80, MSG_REQUEST_SUCCESS = 81,
    MSG_REQUEST_FAILURE = 82, MSG_CHANNEL_OPEN = 90, MSG_CHANNEL_CONFIRM = 91, MSG_CHANNEL_OPEN_FAILURE = 92,
    MSG_WINDOW_ADJUST = 93, MSG_CHANNEL_DATA = 94, MSG_CHANNEL_EXT_DATA = 95, MSG_CHANNEL_EOF = 96,
    MSG_CHANNEL_CLOSE = 97, MSG_CHANNEL_REQUEST = 98, MSG_CHANNEL_SUCCESS = 99, MSG_CHANNEL_FAILURE = 100
};

/**
 * @brief Keys and counter for one direction of the connection.
 * @author Érick Radmann
 */
struct Direction {
    u8 mainKey[32];
    u8 headerKey[32];
    u32 sequence;
    bool encrypted;
};

/**
 * @brief Piece of received text (without a final zero).
 * @author Érick Radmann
 */
struct Slice {
    const u8* data;
    u32 length;

    /**
     * @brief Compares with a string.
     * @param s zero-terminated text
     * @return true if they are equal
     * @author Érick Radmann
     */
    bool is(const char* s) const {
        u32 i = 0;
        while (i < length && s[i] != '\0' && data[i] == (u8)s[i]) i++;
        return i == length && s[i] == '\0';
    }
};

/**
 * @brief Bounds-checked message reader.
 * @author Érick Radmann
 */
struct Reader {
    const u8* p;
    u32 left;
    bool ok;

    /**
     * @brief Reads one byte.
     * @return value, or 0 if the message ended
     * @author Érick Radmann
     */
    u8 byte() {
        if (left < 1) {
            ok = false;
            return 0;
        }
        left--;
        return *p++;
    }

    /**
     * @brief Reads a 32-bit integer.
     * @return value, or 0 if the message ended
     * @author Érick Radmann
     */
    u32 word() {
        u32 v = 0;
        for (u32 i = 0; i < 4; i++) v = v << 8 | byte();
        return ok ? v : 0;
    }

    /**
     * @brief Reads a length-prefixed string.
     * @return piece inside the message, empty if invalid
     * @author Érick Radmann
     */
    Slice string() {
        u32 n = word();
        if (!ok || n > left) {
            ok = false;
            return { p, 0 };
        }
        Slice s = { p, n };
        p += n;
        left -= n;
        return s;
    }
};

/**
 * @brief What only exists during a session, in the heap.
 * @author Érick Radmann
 */
struct Buffers {
    u8 rx[4 + MAX_PACKET + MAC_SIZE];
    u8 tx[4 + 1 + MAX_DATA + 512 + MAC_SIZE];
    u8 input[WINDOW_SIZE];
    u8 output[MAX_DATA];
    char clientVersion[256];
    char command[SHELL_LINE_MAX];
};

static Buffers* buffers;
static Direction in, out;
static u32 rxHave;
static u32 rxLength;                 /* packet_length already decrypted; 0 = not read yet */
static Reader message;               /* received message, after the type byte */
static u32 txLength;

/**
 * @brief Sends bytes through the UART, even when muted.
 * @param data bytes
 * @param length number of bytes
 * @author Érick Radmann
 */
static void putSerial(const u8* data, u32 length) {
    for (u32 i = 0; i < length; i++) UartDriver::putRaw(data[i]);
}

static const SshServer::Transport serial = { UartDriver::tryGetChar, putSerial, [] { return true; } };
static SshServer::Transport transport;

static bool connected;
static bool firstKexDone;
static u8 sessionId[32];
static u8 hostSecret[64];
static u8 hostPublic[32];
static u32 lastReceived;
static bool keepaliveSent;

static bool channelOpen;
static bool channelClosing;          /* EOF or CLOSE received */
static bool started;                 /* asked for shell or exec */
static bool hasTerminal;
static bool hasCommand;
static u32 peerChannel, peerWindow, peerMaxData;
static u32 inputRead, inputWritten;
static u32 consumed;                 /* bytes read and not yet returned to the client's window */
static u32 outputSince; /* when the first byte waiting was written */
static u32 outputLength;

/**
 * @brief Length of a string.
 * @param s zero-terminated text
 * @return characters, without the final zero
 * @author Érick Radmann
 */
static u32 textLength(const char* s) {
    u32 n = 0;
    while (s[n] != '\0') n++;
    return n;
}

/**
 * @brief Copies bytes.
 * @param dst destination
 * @param src source
 * @param length number of bytes
 * @author Érick Radmann
 */
static void copyBytes(u8* dst, const u8* src, u32 length) {
    for (u32 i = 0; i < length; i++) dst[i] = src[i];
}

/* ---------------------------------------------------------------- packets */

/**
 * @brief Stores an integer in big-endian.
 * @param at destination (4 bytes)
 * @param value value
 * @author Érick Radmann
 */
static void storeWord(u8* at, u32 value) {
    for (u32 i = 0; i < 4; i++) at[i] = (u8)(value >> (24 - 8 * i));
}

/**
 * @brief Starts a message.
 * @param type message type
 * @author Érick Radmann
 */
static void begin(u8 type) {
    buffers->tx[5] = type;
    txLength = 6;
}

/**
 * @brief Appends bytes to the message.
 * @param data bytes
 * @param length number of bytes
 * @author Érick Radmann
 */
static void addBytes(const u8* data, u32 length) {
    if (txLength + length > sizeof(buffers->tx) - 64) { /* room for padding and MAC; never happens with the current limits */
        connected = false;
        return;
    }
    copyBytes(buffers->tx + txLength, data, length);
    txLength += length;
}

/**
 * @brief Appends one byte.
 * @param value value
 * @author Érick Radmann
 */
static void addByte(u8 value) {
    addBytes(&value, 1);
}

/**
 * @brief Appends an integer.
 * @param value value
 * @author Érick Radmann
 */
static void addWord(u32 value) {
    u8 b[4];
    storeWord(b, value);
    addBytes(b, 4);
}

/**
 * @brief Appends bytes preceded by their length.
 * @param data bytes
 * @param length number of bytes
 * @author Érick Radmann
 */
static void addString(const u8* data, u32 length) {
    addWord(length);
    addBytes(data, length);
}

/**
 * @brief Appends a string preceded by its length.
 * @param s zero-terminated text
 * @author Érick Radmann
 */
static void addText(const char* s) {
    addString((const u8*)s, textLength(s));
}

/**
 * @brief Builds the packet nonce: the counter as 64 big-endian bits.
 * @param nonce receives 8 bytes
 * @param sequence packet counter
 * @author Érick Radmann
 */
static void makeNonce(u8 nonce[8], u32 sequence) {
    storeWord(nonce, 0);
    storeWord(nonce + 4, sequence);
}

/**
 * @brief Computes the Poly1305 authenticator of a packet.
 * @param mac receives 16 bytes
 * @param packet encrypted packet, including the length
 * @param length packet bytes
 * @param d direction of the connection
 * @param nonce packet nonce
 * @author Érick Radmann
 */
static void packetMac(u8 mac[MAC_SIZE], const u8* packet, u32 length, const Direction& d, const u8 nonce[8]) {
    u8 polyKey[32];
    crypto_chacha20_djb(polyKey, nullptr, sizeof(polyKey), d.mainKey, nonce, 0);
    crypto_poly1305(mac, packet, length, polyKey);
    crypto_wipe(polyKey, sizeof(polyKey));
}

/**
 * @brief Pads, encrypts and sends the message built in tx.
 * @author Érick Radmann
 */
static void send() {
    if (!connected) return;
    /* the length only counts for alignment when there is no cipher */
    u32 aligned = out.encrypted ? txLength - 4 : txLength;
    u32 padding = 8 - aligned % 8;
    if (padding < 4) padding += 8;
    Random::fill(buffers->tx + txLength, padding);
    buffers->tx[4] = (u8)padding;
    txLength += padding;
    u32 bodyLength = txLength - 4;
    storeWord(buffers->tx, bodyLength);

    if (out.encrypted) {
        u8 nonce[8];
        makeNonce(nonce, out.sequence);
        crypto_chacha20_djb(buffers->tx, buffers->tx, 4, out.headerKey, nonce, 0);
        crypto_chacha20_djb(buffers->tx + 4, buffers->tx + 4, bodyLength, out.mainKey, nonce, 1);
        packetMac(buffers->tx + txLength, buffers->tx, txLength, out, nonce);
        txLength += MAC_SIZE;
    }
    out.sequence++;
    transport.put(buffers->tx, txLength);
}

/**
 * @brief Ends the connection, telling the client.
 * @param reason RFC 4253 code
 * @param text description
 * @author Érick Radmann
 */
static void disconnect(u32 reason, const char* text) {
    if (!connected) return;
    begin(MSG_DISCONNECT);
    addWord(reason);
    addText(text);
    addText("");
    send();
    connected = false;
}

/**
 * @brief Fills rx up to a size with what has already arrived.
 * @param wanted bytes wanted
 * @return true if they are all in rx
 * @author Érick Radmann
 */
static bool fillTo(u32 wanted) {
    char c;
    while (rxHave < wanted && transport.get(&c)) buffers->rx[rxHave++] = (u8)c;
    if (rxHave >= wanted) return true;
    if (!transport.isOpen()) connected = false;
    return false;
}

/**
 * @brief Receives a message, without waiting.
 * @return message type (contents in message), or MSG_NONE
 * @author Érick Radmann
 */
static u8 tryReceive() {
    if (!connected || !fillTo(4)) return MSG_NONE;
    u8 nonce[8];
    makeNonce(nonce, in.sequence);

    if (rxLength == 0) {
        u8 header[4];
        copyBytes(header, buffers->rx, 4);
        if (in.encrypted) crypto_chacha20_djb(header, header, 4, in.headerKey, nonce, 0);
        Reader r = { header, 4, true };
        u32 length = r.word();
        u32 aligned = in.encrypted ? length : length + 4;
        if (length < 8 || length > MAX_PACKET || aligned % 8 != 0) {
            disconnect(2, "invalid packet length");
            return MSG_NONE;
        }
        rxLength = length;
    }
    if (!fillTo(4 + rxLength + (in.encrypted ? MAC_SIZE : 0))) return MSG_NONE;

    if (in.encrypted) {
        u8 mac[MAC_SIZE];
        packetMac(mac, buffers->rx, 4 + rxLength, in, nonce);
        if (crypto_verify16(mac, buffers->rx + 4 + rxLength) != 0) {
            disconnect(5, "invalid MAC");
            return MSG_NONE;
        }
        crypto_chacha20_djb(buffers->rx + 4, buffers->rx + 4, rxLength, in.mainKey, nonce, 1);
    }
    in.sequence++;
    u32 length = rxLength;
    rxHave = 0;
    rxLength = 0;

    u32 padding = buffers->rx[4];
    if (padding < 4 || padding + 2 > length) {
        disconnect(2, "invalid padding");
        return MSG_NONE;
    }
    lastReceived = Scheduler::currentTick();
    keepaliveSent = false;
    message = { buffers->rx + 6, length - padding - 2, true };
    if (buffers->rx[5] == MSG_DISCONNECT) {
        connected = false;
        return MSG_NONE;
    }
    if (buffers->rx[5] == MSG_IGNORE || buffers->rx[5] == MSG_DEBUG || buffers->rx[5] == MSG_UNIMPLEMENTED) {
        /* strict kex: none of these may appear before encryption */
        if (!firstKexDone) disconnect(3, "unexpected message during key exchange");
        return MSG_NONE;
    }
    return buffers->rx[5];
}

/**
 * @brief Waits for a message.
 * @param timeoutMs time limit
 * @return message type, or MSG_NONE if the connection ended
 * @author Érick Radmann
 */
static u8 receive(u32 timeoutMs) {
    u32 start = Scheduler::currentTick();
    while (connected) {
        u8 type = tryReceive();
        if (type != MSG_NONE) return type;
        if (Scheduler::currentTick() - start > timeoutMs) disconnect(11, "timeout");
        else Scheduler::yield();
    }
    return MSG_NONE;
}

/* ---------------------------------------------------------- key exchange */

/**
 * @brief Adds length-prefixed bytes to a hash.
 * @param h hash
 * @param data bytes
 * @param length number of bytes
 * @author Érick Radmann
 */
static void hashString(Sha256& h, const u8* data, u32 length) {
    u8 size[4];
    storeWord(size, length);
    h.update(size, 4);
    h.update(data, length);
}

/**
 * @brief Looks for a name in a comma-separated list.
 * @param list list
 * @param name name to find
 * @param first true to check only the first item
 * @return true if found
 * @author Érick Radmann
 */
static bool listHas(Slice list, const char* name, bool first = false) {
    u32 start = 0;
    while (start < list.length) {
        u32 end = start;
        while (end < list.length && list.data[end] != ',') end++;
        if (Slice{ list.data + start, end - start }.is(name)) return true;
        if (first) return false;
        start = end + 1;
    }
    return false;
}

/**
 * @brief Derives the keys of one direction (RFC 4253, section 7.2).
 * @param d direction of the connection
 * @param secret secret encoded as an mpint
 * @param secretLength secret bytes
 * @param hash hash of this exchange
 * @param letter 'C' client to server, 'D' server to client
 * @author Érick Radmann
 */
static void deriveKeys(Direction* d, const u8* secret, u32 secretLength, const u8 hash[32], char letter) {
    Sha256 first;
    first.update(secret, secretLength);
    first.update(hash, 32);
    first.update(&letter, 1);
    first.update(sessionId, 32);
    first.finish(d->mainKey);
    Sha256 second;
    second.update(secret, secretLength);
    second.update(hash, 32);
    second.update(d->mainKey, 32);
    second.finish(d->headerKey);
}

/**
 * @brief Performs the key exchange from the KEXINIT held in message.
 * @return false on failure (the connection was ended)
 * @author Érick Radmann
 */
static bool exchangeKeys() {
    Sha256 transcript;
    hashString(transcript, (const u8*)buffers->clientVersion, textLength(buffers->clientVersion));
    hashString(transcript, (const u8*)SERVER_VERSION, textLength(SERVER_VERSION));
    hashString(transcript, message.p - 1, message.left + 1);

    Reader r = message;
    for (u32 i = 0; i < 16; i++) r.byte();
    Slice kex = r.string(), hostKeys = r.string(), cipherIn = r.string(), cipherOut = r.string();
    r.string(); /* MACs: do not apply to this cipher */
    r.string();
    Slice compressionIn = r.string(), compressionOut = r.string();
    r.string(); /* languages */
    r.string();
    bool guessed = r.byte() != 0;

    bool kexOk = listHas(kex, "curve25519-sha256") || listHas(kex, "curve25519-sha256@libssh.org");
    if (!r.ok || !kexOk || !listHas(hostKeys, HOST_KEY_NAME) || !listHas(cipherIn, CIPHER_NAME) ||
        !listHas(cipherOut, CIPHER_NAME) || !listHas(compressionIn, "none") || !listHas(compressionOut, "none")) {
        disconnect(3, "no common algorithms");
        return false;
    }
    if (!firstKexDone && !listHas(kex, STRICT_CLIENT_NAME)) {
        disconnect(3, "client must support strict key exchange");
        return false;
    }
    bool wrongGuess = guessed && !((listHas(kex, "curve25519-sha256", true) ||
                                    listHas(kex, "curve25519-sha256@libssh.org", true)) &&
                                   listHas(hostKeys, HOST_KEY_NAME, true));

    begin(MSG_KEXINIT);
    u8 cookie[16];
    Random::fill(cookie, sizeof(cookie));
    addBytes(cookie, sizeof(cookie));
    addText(KEX_NAMES);
    addText(HOST_KEY_NAME);
    addText(CIPHER_NAME);
    addText(CIPHER_NAME);
    addText("hmac-sha2-256");
    addText("hmac-sha2-256");
    addText("none");
    addText("none");
    addText("");
    addText("");
    addByte(0);
    addWord(0);
    hashString(transcript, buffers->tx + 5, txLength - 5);
    send();

    u8 type = receive(KEX_TIMEOUT_MS);
    if (wrongGuess && type != MSG_NONE) type = receive(KEX_TIMEOUT_MS);
    Slice clientPublic = message.string();
    if (type != MSG_ECDH_INIT || !message.ok || clientPublic.length != 32) {
        disconnect(3, "expected ECDH init");
        return false;
    }

    u8 ephemeral[32], serverPublic[32], shared[32];
    Random::fill(ephemeral, sizeof(ephemeral));
    crypto_x25519_public_key(serverPublic, ephemeral);
    crypto_x25519(shared, ephemeral, clientPublic.data);
    crypto_wipe(ephemeral, sizeof(ephemeral));
    static const u8 zero[32] = { 0 };
    if (crypto_verify32(shared, zero) == 0) {
        disconnect(3, "invalid public key");
        return false;
    }

    /* secret as an mpint: no leading zeros, with an extra 0 if the high bit is 1 */
    u8 secret[4 + 1 + 32];
    u32 skip = 0;
    while (shared[skip] == 0) skip++;
    u32 extra = shared[skip] >> 7;
    u32 secretLength = 4 + extra + 32 - skip;
    storeWord(secret, secretLength - 4);
    secret[4] = 0;
    copyBytes(secret + 4 + extra, shared + skip, 32 - skip);
    crypto_wipe(shared, sizeof(shared));

    u8 hostBlob[4 + 11 + 4 + 32];
    storeWord(hostBlob, 11);
    copyBytes(hostBlob + 4, (const u8*)HOST_KEY_NAME, 11);
    storeWord(hostBlob + 15, 32);
    copyBytes(hostBlob + 19, hostPublic, 32);

    hashString(transcript, hostBlob, sizeof(hostBlob));
    hashString(transcript, clientPublic.data, 32);
    hashString(transcript, serverPublic, 32);
    transcript.update(secret, secretLength);
    u8 hash[32], signature[64];
    transcript.finish(hash);
    crypto_ed25519_sign(signature, hostSecret, hash, sizeof(hash));
    if (!firstKexDone) copyBytes(sessionId, hash, 32);

    begin(MSG_ECDH_REPLY);
    addString(hostBlob, sizeof(hostBlob));
    addString(serverPublic, 32);
    addWord(4 + 11 + 4 + 64);
    addText(HOST_KEY_NAME);
    addString(signature, 64);
    send();
    begin(MSG_NEWKEYS);
    send();
    deriveKeys(&out, secret, secretLength, hash, 'D');
    out.encrypted = true;
    out.sequence = 0; /* strict kex */

    type = receive(KEX_TIMEOUT_MS);
    if (type != MSG_NEWKEYS) {
        disconnect(3, "expected new keys");
        crypto_wipe(secret, sizeof(secret));
        return false;
    }
    deriveKeys(&in, secret, secretLength, hash, 'C');
    in.encrypted = true;
    in.sequence = 0;
    crypto_wipe(secret, sizeof(secret));
    firstKexDone = true;
    return true;
}

/**
 * @brief Answers an unknown message.
 * @author Érick Radmann
 */
static void sendUnimplemented() {
    begin(MSG_UNIMPLEMENTED);
    addWord(in.sequence - 1);
    send();
}

/* ------------------------------------------------------------------ login */

static u8 loginUser;
static bool isLoggedIn;

u8 SshServer::user() { return loginUser; }
bool SshServer::loggedIn() { return isLoggedIn; }

/**
 * @brief Value of a base64 character.
 * @param c character
 * @return 0 to 63, or -1 if it is not base64
 * @author Érick Radmann
 */
static s32 base64Value(u8 c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '+' ? 62 : c == '/' ? 63 : -1;
}

/**
 * @brief Looks for a key in a file of authorized keys.
 * @param path file
 * @param blob public key in SSH format
 * @return true if it is authorized
 * @author Érick Radmann
 */
static bool isAuthorized(const char* path, Slice blob) {
    VfsNode* file = Vfs::resolvePath(Vfs::getRoot(), path);
    if (file == nullptr || file->type != VfsNodeType::File) return false;
    static const char prefix[] = "ssh-ed25519 ";
    const u32 prefixLength = sizeof(prefix) - 1;

    for (u32 at = 0; at < file->dataSize;) {
        const u8* line = file->dataBuffer + at;
        u32 length = 0;
        while (at + length < file->dataSize && line[length] != '\n') length++;
        at += length + 1;

        u32 i = 0;
        while (i < prefixLength && i < length && line[i] == (u8)prefix[i]) i++;
        if (i < prefixLength) continue; /* another key type, options or a comment */

        u32 bits = 0, bitCount = 0, decoded = 0;
        bool same = true;
        for (; i < length && base64Value(line[i]) >= 0; i++) {
            bits = bits << 6 | (u32)base64Value(line[i]);
            bitCount += 6;
            if (bitCount >= 8) {
                bitCount -= 8;
                if (decoded >= blob.length || blob.data[decoded] != (u8)(bits >> bitCount)) same = false;
                decoded++;
            }
        }
        if (same && decoded == blob.length) return true;
    }
    return false;
}

/**
 * @brief Verifies the signature of a login request.
 * @param user user
 * @param algorithm algorithm
 * @param blob public key
 * @param key 32 key bytes
 * @param signatureBlob signature in SSH format
 * @return true if it is valid
 * @author Érick Radmann
 */
static bool isSignatureValid(Slice user, Slice algorithm, Slice blob, const u8* key, Slice signatureBlob) {
    Reader r = { signatureBlob.data, signatureBlob.length, true };
    Slice type = r.string(), signature = r.string();
    if (!r.ok || !type.is(HOST_KEY_NAME) || signature.length != 64) return false;

    /* signed data (RFC 4252, section 7), built in tx */
    begin(MSG_AUTH_REQUEST);
    txLength = 5;
    addString(sessionId, 32);
    addByte(MSG_AUTH_REQUEST);
    addString(user.data, user.length);
    addText("ssh-connection");
    addText("publickey");
    addByte(1);
    addString(algorithm.data, algorithm.length);
    addString(blob.data, blob.length);
    return connected && crypto_ed25519_check(signature.data, key, buffers->tx + 5, txLength - 5) == 0;
}

/**
 * @brief Authenticates the client by public key.
 * @return false if it failed (the connection was ended)
 * @author Érick Radmann
 */
static bool authenticate() {
    u32 start = Scheduler::currentTick();
    bool serviceAccepted = false;
    for (u32 attempts = 0; attempts < MAX_AUTH_ATTEMPTS;) {
        u32 elapsed = Scheduler::currentTick() - start;
        u8 type = receive(elapsed < LOGIN_TIMEOUT_MS ? LOGIN_TIMEOUT_MS - elapsed : 0);
        if (type == MSG_NONE) return false;
        if (type == MSG_EXT_INFO) continue;
        if (type == MSG_SERVICE_REQUEST && message.string().is("ssh-userauth")) {
            serviceAccepted = true;
            begin(MSG_SERVICE_ACCEPT);
            addText("ssh-userauth");
            send();
            continue;
        }
        if (type != MSG_AUTH_REQUEST || !serviceAccepted) {
            disconnect(2, "unexpected message before login");
            return false;
        }

        attempts++;
        Slice user = message.string(), service = message.string(), method = message.string();
        if (message.ok && service.is("ssh-connection") && method.is("publickey")) {
            bool isSigned = message.byte() != 0;
            Slice algorithm = message.string(), blob = message.string();
            Reader r = { blob.data, blob.length, true };
            Slice keyType = r.string(), key = r.string();
            bool acceptable = message.ok && r.ok && (user.is("root") || user.is("morley")) && algorithm.is(HOST_KEY_NAME) &&
                              keyType.is(HOST_KEY_NAME) && key.length == 32 && r.left == 0 &&
                              (isAuthorized("/etc/ssh/authorized_keys", blob) ||
                               (user.is("morley") && isAuthorized("/home/.ssh/authorized_keys", blob)));
            if (acceptable && !isSigned) {
                begin(MSG_AUTH_PK_OK);
                addString(algorithm.data, algorithm.length);
                addString(blob.data, blob.length);
                send();
                continue;
            }
            if (acceptable) {
                Slice signature = message.string();
                u8 who = user.is("root") ? Vfs::ROOT : Vfs::MORLEY; /* the check below reuses the memory of the message */
                if (message.ok && isSignatureValid(user, algorithm, blob, key.data, signature)) {
                    loginUser = who;
                    isLoggedIn = true;
                    begin(MSG_AUTH_SUCCESS);
                    send();
                    return true;
                }
            }
        }
        begin(MSG_AUTH_FAILURE);
        addText("publickey");
        addByte(0);
        send();
    }
    disconnect(14, "too many login attempts");
    return false;
}

/* ---------------------------------------------------------------- channel */

/**
 * @brief Handles a channel request: terminal, shell or command.
 * @author Érick Radmann
 */
static void handleChannelRequest() {
    message.word();
    Slice type = message.string();
    bool wantReply = message.byte() != 0;
    bool ok = false;
    if (type.is("pty-req")) {
        ok = hasTerminal = true;
    } else if (type.is("shell") && !started) {
        ok = started = true;
    } else if (type.is("exec") && !started) {
        Slice text = message.string();
        if (message.ok && text.length < sizeof(buffers->command)) {
            copyBytes((u8*)buffers->command, text.data, text.length);
            buffers->command[text.length] = '\0';
            ok = started = hasCommand = true;
        }
    }
    if (wantReply) {
        begin(ok ? MSG_CHANNEL_SUCCESS : MSG_CHANNEL_FAILURE);
        addWord(peerChannel);
        send();
    }
}

/**
 * @brief Handles a message received after login.
 * @param type message type
 * @author Érick Radmann
 */
static void handleMessage(u8 type) {
    if (type == MSG_KEXINIT) {
        exchangeKeys();
    } else if (type == MSG_GLOBAL_REQUEST) {
        message.string();
        if (message.byte() != 0) {
            begin(MSG_REQUEST_FAILURE);
            send();
        }
    } else if (type == MSG_CHANNEL_OPEN) {
        Slice kind = message.string();
        u32 sender = message.word(), window = message.word(), maxData = message.word();
        if (message.ok && !channelOpen && !channelClosing && kind.is("session") && maxData > 0) {
            channelOpen = true;
            peerChannel = sender;
            peerWindow = window;
            peerMaxData = maxData;
            begin(MSG_CHANNEL_CONFIRM);
            addWord(sender);
            addWord(0);
            addWord(WINDOW_SIZE);
            addWord(MAX_DATA);
        } else {
            begin(MSG_CHANNEL_OPEN_FAILURE);
            addWord(sender);
            addWord(1);
            addText("only one session is supported");
            addText("");
        }
        send();
    } else if (type == MSG_REQUEST_SUCCESS || type == MSG_REQUEST_FAILURE || type == MSG_EXT_INFO) {
        /* answer to a keepalive */
    } else if (!channelOpen || type < MSG_WINDOW_ADJUST || type > MSG_CHANNEL_FAILURE) {
        sendUnimplemented();
    } else if (type == MSG_WINDOW_ADJUST) {
        message.word();
        u32 more = message.word();
        peerWindow = more > 0xFFFFFFFFu - peerWindow ? 0xFFFFFFFFu : peerWindow + more;
    } else if (type == MSG_CHANNEL_DATA) {
        message.word();
        Slice data = message.string();
        if (!message.ok || data.length > WINDOW_SIZE - (inputWritten - inputRead)) {
            disconnect(2, "window exceeded");
            return;
        }
        for (u32 i = 0; i < data.length; i++) buffers->input[inputWritten++ % WINDOW_SIZE] = data.data[i];
    } else if (type == MSG_CHANNEL_REQUEST) {
        handleChannelRequest();
    } else if (type == MSG_CHANNEL_CLOSE) {
        channelClosing = true;
        channelOpen = false;
        begin(MSG_CHANNEL_CLOSE);
        addWord(peerChannel);
        send();
    } else if (type == MSG_CHANNEL_EOF) {
        channelClosing = true;
    }
}

/**
 * @brief Handles the messages that have arrived and watches the connection.
 * @author Érick Radmann
 */
static void pump() {
    u8 type;
    while ((type = tryReceive()) != MSG_NONE) handleMessage(type);

    u32 silence = Scheduler::currentTick() - lastReceived;
    if (silence > DEAD_PEER_MS) {
        connected = false;
    } else if (silence > KEEPALIVE_MS && !keepaliveSent && connected) {
        keepaliveSent = true;
        begin(MSG_GLOBAL_REQUEST);
        addText(KEEPALIVE_NAME);
        addByte(1);
        send();
    }
}

bool SshServer::isOpen() {
    return connected && channelOpen;
}

void SshServer::flush() {
    u32 sent = 0;
    while (sent < outputLength && isOpen()) {
        u32 n = outputLength - sent;
        if (n > peerMaxData) n = peerMaxData;
        if (n > peerWindow) n = peerWindow;
        if (n == 0) {
            pump(); /* waits for the client to open the window */
            Scheduler::yield();
            continue;
        }
        begin(MSG_CHANNEL_DATA);
        addWord(peerChannel);
        addString(buffers->output + sent, n);
        send();
        peerWindow -= n;
        sent += n;
    }
    outputLength = 0;
}

void SshServer::putChar(char c) {
    if (outputLength == 0) outputSince = Scheduler::currentTick();
    buffers->output[outputLength++] = (u8)c;
    if (outputLength == sizeof(buffers->output)) flush();
}

bool SshServer::tryGetChar(char* c) {
    if (inputRead == inputWritten) {
        if (outputLength > 0 && Scheduler::currentTick() - outputSince >= OUTPUT_WAIT_MS) flush();
        pump();
        if (inputRead == inputWritten) {
            *c = 0x04; /* EOF acts as Ctrl+D: a running command can still write its output */
            return channelClosing && isOpen();
        }
    }
    *c = (char)buffers->input[inputRead++ % WINDOW_SIZE];
    if (++consumed >= WINDOW_SIZE / 2 && isOpen()) {
        begin(MSG_WINDOW_ADJUST);
        addWord(peerChannel);
        addWord(consumed);
        send();
        consumed = 0;
    }
    return true;
}

/* ------------------------------------------------------------- connection */

/**
 * @brief Reads the client's version line.
 * @return false if it is invalid or takes too long
 * @author Érick Radmann
 */
static bool readClientVersion() {
    u32 start = Scheduler::currentTick();
    u32 length = 0;
    while (Scheduler::currentTick() - start < KEX_TIMEOUT_MS) {
        char c;
        if (!transport.get(&c)) {
            if (!transport.isOpen()) return false;
            Scheduler::yield();
            continue;
        }
        if (c == '\n') {
            if (length > 0 && buffers->clientVersion[length - 1] == '\r') length--;
            buffers->clientVersion[length] = '\0';
            static const char prefix[] = "SSH-2.0-";
            for (u32 i = 0; i < 8; i++) {
                if (i >= length || buffers->clientVersion[i] != prefix[i]) return false;
            }
            return true;
        }
        if (length == sizeof(buffers->clientVersion) - 1) return false;
        buffers->clientVersion[length++] = c;
    }
    return false;
}

/**
 * @brief Prepares the random generator and the server key.
 * @return nullptr, or the reason for the failure
 * @author Érick Radmann
 */
static const char* prepareKeys() {
    VfsNode* root = Vfs::getRoot();
    VfsNode* directory = Vfs::resolvePath(root, "/etc/ssh");
    VfsNode* seed = Vfs::resolvePath(root, "/etc/ssh/seed");
    if (seed == nullptr || seed->type != VfsNodeType::File || seed->dataSize < 32) {
        return "no random seed: run tools/morley-ssh.py --setup on the PC";
    }
    if (Vfs::resolvePath(root, "/etc/ssh/authorized_keys") == nullptr) {
        return "no authorized key: run tools/morley-ssh.py --setup on the PC";
    }

    static bool seeded; /* once per boot is enough: strangers connecting must not wear out the flash */
    bool ok = true, save = !seeded;
    if (!seeded) {
        u8 next[32];
        Random::init(seed->dataBuffer, seed->dataSize, next);
        ok = Vfs::writeFile(seed, next, sizeof(next), false) == (s32)sizeof(next);
        crypto_wipe(next, sizeof(next));
    }

    VfsNode* hostKey = Vfs::resolvePath(root, "/etc/ssh/host_key");
    if (hostKey == nullptr) {
        u8 secret[32];
        Random::fill(secret, sizeof(secret));
        hostKey = Vfs::createFile(directory, "host_key");
        if (hostKey != nullptr) hostKey->mode = 0600;
        ok = ok && Vfs::writeFile(hostKey, secret, sizeof(secret), false) == (s32)sizeof(secret);
        crypto_wipe(secret, sizeof(secret));
        save = true;
    }
    if (!ok || hostKey->type != VfsNodeType::File || hostKey->dataSize != 32) return "invalid /etc/ssh/host_key";
    /* the new seed must be in flash before use: reusing the old one
       after a reset could repeat keys */
    if (save && Persist::save() != Persist::Result::Ok) return "could not save the seed to flash";
    seeded = true;

    u8 secret[32];
    copyBytes(secret, hostKey->dataBuffer, 32);
    crypto_ed25519_key_pair(hostSecret, hostPublic, secret); /* also erases secret */
    return nullptr;
}

/**
 * @brief Sends text straight to the client.
 * @param s zero-terminated text
 * @author Érick Radmann
 */
static void putRawText(const char* s) {
    transport.put((const u8*)s, textLength(s));
}

/**
 * @brief Discards input until there is a period of silence.
 * @param quietMs length of the silence
 * @author Érick Radmann
 */
static void discardInput(u32 quietMs) {
    u32 last = Scheduler::currentTick();
    char c;
    while (Scheduler::currentTick() - last < quietMs) {
        if (UartDriver::tryGetChar(&c)) last = Scheduler::currentTick();
        else Scheduler::yield();
    }
}

const char* SshServer::serve(SessionFn session, const Transport* network) {
    isLoggedIn = false;
    const char* problem = prepareKeys();
    if (problem != nullptr) return problem;

    buffers = (Buffers*)kernelHeapAlloc(sizeof(Buffers), 4);
    if (buffers == nullptr) return "out of memory";
    in = {};
    out = {};
    rxHave = rxLength = 0;
    firstKexDone = false;
    channelOpen = channelClosing = started = hasTerminal = hasCommand = false;
    inputRead = inputWritten = consumed = outputLength = 0;
    keepaliveSent = false;
    lastReceived = Scheduler::currentTick();

    transport = network != nullptr ? *network : serial;
    if (network == nullptr) {
        UartDriver::setMuted(true);
        putRawText(READY_MARKER);
    }
    connected = readClientVersion();
    if (connected) {
        putRawText(SERVER_VERSION "\r\n");
        if (receive(KEX_TIMEOUT_MS) != MSG_KEXINIT) disconnect(3, "expected key exchange");
        else if (exchangeKeys() && authenticate()) {
            lastReceived = Scheduler::currentTick();
            while (connected && !channelClosing && !started) {
                pump();
                Scheduler::yield();
            }
            if (isOpen() && started) {
                u32 status = session(hasCommand ? buffers->command : nullptr, hasTerminal);
                flush();
                if (isOpen()) {
                    begin(MSG_CHANNEL_REQUEST);
                    addWord(peerChannel);
                    addText("exit-status");
                    addByte(0);
                    addWord(status);
                    send();
                    begin(MSG_CHANNEL_EOF);
                    addWord(peerChannel);
                    send();
                    begin(MSG_CHANNEL_CLOSE);
                    addWord(peerChannel);
                    send();
                }
                /* gives the client time to say goodbye */
                u32 start = Scheduler::currentTick();
                while (connected && Scheduler::currentTick() - start < 1000) {
                    tryReceive();
                    Scheduler::yield();
                }
            }
        }
    }
    connected = channelOpen = false;
    crypto_wipe(&in, sizeof(in));
    crypto_wipe(&out, sizeof(out));
    crypto_wipe(hostSecret, sizeof(hostSecret));
    crypto_wipe(buffers, sizeof(*buffers));
    kernelHeapFree((u8*)buffers);
    buffers = nullptr;
    if (network != nullptr) return nullptr;

    /* SECURITY: the UART becomes a console without a password again. The bridge on the PC
       cuts the client off when it sees END_MARKER; anything it had already sent is discarded. */
    putRawText(END_MARKER);
    discardInput(1000);
    UartDriver::setMuted(false);
    return nullptr;
}
