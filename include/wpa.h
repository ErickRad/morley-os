/**
 * @file wpa.h
 * @brief WPA2 key handshakes, client side.
 * @author Érick Radmann
 */

#pragma once

#include "aes.h"
#include "kernelTypes.h"
#include "tkip.h"

#define RSN_ELEMENT_MAX 64u

/**
 * @brief WPA2-Personal client (IEEE 802.11, RSN with AES-CCMP).
 *
 * Many home routers still encrypt broadcasts with TKIP, for old devices; that is accepted,
 * but the traffic of this client always uses AES.
 * Handles the 4-way handshake and later group key changes. It only builds and
 * checks messages; sending them is up to the caller.
 * @author Érick Radmann
 */
class Wpa {
public:
    static const u32 REPLY_MAX = 128;

    /**
     * @brief Keys agreed with the access point.
     * @author Érick Radmann
     */
    struct Key {
        Aes128 cipher;
        u8 secret[TKIP_KEY_SIZE]; /* AES keys use the first 16 bytes */
        bool valid;
        u64 received; /* last packet number accepted: older ones are replays */
    };

    Key pairwise;
    Key group[4];
    u64 sent;         /* last packet number used with the pairwise key */
    bool groupIsTkip;
    u8 ownElement[22]; /* RSN element of this client: version 1, group cipher, AES, password */

    /**
     * @brief Prepares a new association.
     * @param passwordKey 32 bytes from wpaPasswordKey
     * @param accessPoint address of the access point
     * @param client own address
     * @param element RSN element announced by the access point
     * @param random 32 fresh random bytes
     * @author Érick Radmann
     */
    void begin(const u8 passwordKey[32], const u8 accessPoint[6], const u8 client[6], const u8* element, const u8 random[32]);

    /**
     * @brief Handles an EAPOL message from the access point.
     * @param message message; untrusted, and changed while decrypting
     * @param length message bytes
     * @param wasEncrypted true if the frame came encrypted with the pairwise key
     * @param reply receives up to REPLY_MAX bytes to be sent back
     * @return reply bytes, or 0 if there is nothing to send
     * @author Érick Radmann
     */
    u32 handle(u8* message, u32 length, bool wasEncrypted, u8* reply);

    /**
     * @brief Starts using the pairwise key if the handshake has just finished; call after sending the reply.
     * @author Érick Radmann
     */
    void installPairwise();

    /**
     * @brief Tells whether the access point has started the key exchange.
     * @return true after the first message
     * @author Érick Radmann
     */
    bool started() const { return derived; }

    /**
     * @brief Checks that an access point offers what this client supports.
     * @param element RSN element, starting with its number and size; untrusted
     * @return nullptr, or the reason it cannot be used
     * @author Érick Radmann
     */
    static const char* unsupported(const u8* element);

private:
    /**
     * @brief Derives the pairwise keys of a handshake.
     * @param accessPointNonce 32 bytes
     * @author Érick Radmann
     */
    void derive(const u8* accessPointNonce);

    /**
     * @brief Reads the key data of message 3 or of a group key change.
     * @param data decrypted key data
     * @param length bytes
     * @param counter 6 bytes, packet number already used by the group key
     * @param checkElement true to require the element announced by the access point
     * @return false if something is missing or wrong
     * @author Érick Radmann
     */
    bool readKeyData(const u8* data, u32 length, const u8* counter, bool checkElement);

    /**
     * @brief Builds an authenticated reply.
     * @param reply receives the message
     * @param info key information field
     * @param counter 8 bytes, copied from the request
     * @param nonce 32 bytes, or nullptr
     * @param confirmation 16-byte key that authenticates it
     * @param data key data, or nullptr
     * @param dataLength key data bytes
     * @return message bytes
     * @author Érick Radmann
     */
    static u32 build(u8* reply, u32 info, const u8* counter, const u8* nonce, const u8* confirmation, const u8* data, u32 dataLength);

    u8 passwordKey[32];
    u8 addresses[12];           /* smaller, then larger */
    u8 announced[RSN_ELEMENT_MAX];
    u8 ownNonce[32];
    u8 otherNonce[32];
    u8 pending[48];             /* keys of the current handshake: confirmation, encryption, data */
    bool derived;
    bool finished;              /* the last message handled was a valid message 3 */
    bool counterKnown;
    u8 counter[8];              /* last authenticated one */
};
