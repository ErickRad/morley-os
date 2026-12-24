/**
 * @file web.h
 * @brief Web page and API to see the state of the board and control its pins.
 * @author Érick Radmann
 */

#pragma once

#include "tls.h"

/**
 * @brief HTTPS server, in a thread that only exists while it is on.
 *
 * SECURITY: the certificate is signed by the board itself, and people may accept a false one without looking. So the
 * password never travels, not even encrypted: each request is signed with a key derived from it and has a number that
 * only grows.
 * @author Érick Radmann
 */
class Web {
public:
    static const u32 PORT = 443;
    static const u32 OLD_PORT = 80; /* only sends the browser to the other one */
    static const u32 SALT_BYTES = 16;
    static const u32 KEY_BYTES = 32;

    /**
     * @brief What the server needs to know.
     * @author Érick Radmann
     */
    struct Config {
        u8 salt[SALT_BYTES];
        u8 key[KEY_BYTES];
        u8 secret[Tls::SECRET_BYTES]; /* of the certificate */
        u32 pins[2]; /* pins that may be controlled, one bit each */

        /**
         * @brief Tells whether a pin may be controlled.
         * @param pin GPIO number
         * @return true if so
         * @author Érick Radmann
         */
        bool allows(u32 pin) const { return pin < 40 && (pins[pin / 32] >> pin % 32 & 1) != 0; }
    };

    /**
     * @brief Turns a password into the key: PBKDF2-HMAC-SHA256, 10,000 rounds.
     * @param password text
     * @param salt random bytes
     * @param key receives the key
     * @author Érick Radmann
     */
    static void deriveKey(const char* password, const u8 salt[SALT_BYTES], u8 key[KEY_BYTES]);

    /**
     * @brief Starts the server, or restarts it with another configuration.
     * @param config copied
     * @return nullptr, or the reason it failed
     * @author Érick Radmann
     */
    static const char* start(const Config& config);

    /**
     * @brief Stops the server. A request being answered is cut.
     * @author Érick Radmann
     */
    static void stop();

    /**
     * @brief Tells whether the server is on.
     * @return true if it is
     * @author Érick Radmann
     */
    static bool isOn();

    /**
     * @brief Fingerprint of the certificate, for people to compare with the one that the browser shows.
     * @return 32 bytes, or nullptr while there is no address or it is being prepared
     * @author Érick Radmann
     */
    static const u8* fingerprint();
};
