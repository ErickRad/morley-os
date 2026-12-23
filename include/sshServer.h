/**
 * @file sshServer.h
 * @brief SSH server.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief SSH-2 server for one session at a time, over the UART or the network.
 * | Accepts only curve25519-sha256, ssh-ed25519, chacha20-poly1305 and public
 * key login as root. Requires "strict kex" (protection against Terrapin).
 * Written for Morley, without an external audit; the primitives are Monocypher's.
 * @author Érick Radmann
 */
class SshServer {
public:
    /**
     * @brief Runs the authenticated session.
     * @param command command from "ssh host command", or nullptr for an interactive shell
     * @param hasTerminal true if the client asked for a terminal
     * @return exit code sent to the client
     * @author Érick Radmann
     */
    typedef u32 (*SessionFn)(const char* command, bool hasTerminal);

    /**
     * @brief Way to reach the client.
     * @author Érick Radmann
     */
    struct Transport {
        bool (*get)(char* c);
        void (*put)(const u8* data, u32 length);
        bool (*isOpen)();
    };

    /**
     * @brief Serves one connection.
     * @param session function that runs the session
     * @param network connection to use, or nullptr to borrow the UART from the console
     * @return nullptr, or the reason it did not start
     * @author Érick Radmann
     */
    static const char* serve(SessionFn session, const Transport* network = nullptr);

    /**
     * @brief User of the current or last session.
     * @return Vfs::ROOT or Vfs::MORLEY
     * @author Érick Radmann
     */
    static u8 user();

    /**
     * @brief Tells whether the last client served had an authorized key.
     * @return true if it logged in
     * @author Érick Radmann
     */
    static bool loggedIn();

    /**
     * @brief Reads one session byte without waiting; sends pending output first.
     * @param out receives the byte, or Ctrl+D (4) on every call after the client's end of input
     * @return false if there was nothing
     * @author Érick Radmann
     */
    static bool tryGetChar(char* out);

    /**
     * @brief Sends one byte through the session (buffered).
     * @param c character
     * @author Érick Radmann
     */
    static void putChar(char c);

    /**
     * @brief Sends the buffer contents.
     * @author Érick Radmann
     */
    static void flush();

    /**
     * @brief Tells whether the session is still open.
     * @return false after the client left or the connection failed
     * @author Érick Radmann
     */
    static bool isOpen();
};
