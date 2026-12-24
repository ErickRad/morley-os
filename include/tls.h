/**
 * @file tls.h
 * @brief Server side of TLS 1.3 (RFC 8446), for one connection at a time.
 * @author Érick Radmann
 */

#pragma once

#include "ip.h"
#include "sha256.h"

/**
 * @brief Encrypted connection with a client.
 *
 * Only what current browsers use: X25519, ChaCha20-Poly1305 and a certificate signed with P-256. There is no
 * resumption, so every connection makes a full handshake.
 * shortcut: a client that supports X25519 but does not offer it at once is refused; ask again (HelloRetryRequest) if one appears.
 * It uses about 5 KB: keep it in the heap, filled with zeros before open.
 * @author Érick Radmann
 */
class Tls {
public:
    static const u32 SECRET_BYTES = 32;

    /**
     * @brief Who the server is: a certificate signed by itself, always the same for the same key and address.
     * @author Érick Radmann
     */
    struct Identity {
        u8 secret[SECRET_BYTES];
        u8 certificate[320];
        u32 length;
        u8 fingerprint[32]; /* SHA-256 of the certificate, which browsers show */
    };

    /**
     * @brief Builds the certificate.
     * @param secret key accepted by P256::publicKey
     * @param address address of the board, which goes in the certificate
     * @param identity receives it
     * @author Érick Radmann
     */
    static void identify(const u8 secret[SECRET_BYTES], u32 address, Identity* identity);

    /**
     * @brief Makes the handshake.
     * @param link accepted connection; stays open on failure
     * @param identity certificate to present
     * @param limitMs time that the client has
     * @return false if it failed, with the reason already sent to the client
     * @author Érick Radmann
     */
    bool open(Connection* link, const Identity& identity, u32 limitMs);

    /**
     * @brief Reads one byte, without waiting.
     * @param c receives it
     * @return false if there is none now
     * @author Érick Radmann
     */
    bool read(char* c);

    /**
     * @brief Tells whether the client can still send something.
     * @return false after the end or an error
     * @author Érick Radmann
     */
    bool isOpen() const;

    /**
     * @brief Sends bytes.
     * @param data bytes
     * @param length number of bytes
     * @author Érick Radmann
     */
    void write(const u8* data, u32 length);

    /**
     * @brief Says goodbye and erases the keys. The connection stays open.
     * @author Érick Radmann
     */
    void close();

private:
    static const u32 IN_MAX = 4096;  /* browsers send less than half of this in a request */
    static const u32 OUT_MAX = 1024;

    /**
     * @brief Keys of one direction.
     * @author Érick Radmann
     */
    struct Keys {
        u8 key[32], iv[12];
        u32 count; /* records */
    };

    bool receive();
    bool waitRecord(u32 start, u32 limitMs);
    bool decrypt(u8* type);
    void send(u8 type, const u8* data, u32 length);
    bool refuse(u8 reason);
    bool readHello(const u8** share, const u8** session, u32* sessionLength);
    static void setKeys(Keys* keys, const u8 secret[32]);
    static void nonce(const Keys& keys, u8 result[12]);

    Connection* link;
    bool isSealed, isBroken;
    Keys reading, writing;
    u32 base, have;  /* where the record being received starts in the buffer, and its bytes */
    u32 at, end;     /* data that was not read yet */
    u8 in[IN_MAX];
    u8 out[5 + OUT_MAX + 1 + 16];
};
