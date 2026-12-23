/**
 * @file accounts.h
 * @brief Users, their passwords, and who is using the shell.
 * @author Érick Radmann
 */

#pragma once

#include "vfs.h"

/**
 * @brief The two users, root and morley. Only the shell thread uses this class.
 *
 * An account without a password is open, as on a new board; the serial console asks for a login once root has one.
 * The passwords are kept in /etc/shadow as salted Argon2id hashes.
 * @author Érick Radmann
 */
class Accounts {
public:
    /**
     * @brief Finds a user.
     * @param name name
     * @param user receives Vfs::ROOT or Vfs::MORLEY
     * @return false if there is no such user
     * @author Érick Radmann
     */
    static bool find(const char* name, u8* user);

    /**
     * @brief Name of a user.
     * @param user Vfs::ROOT or Vfs::MORLEY
     * @return name
     * @author Érick Radmann
     */
    static const char* name(u8 user);

    /**
     * @brief Tells whether a user has a password. A damaged line of /etc/shadow counts as one that never matches.
     * @param user user
     * @return true if so
     * @author Érick Radmann
     */
    static bool hasPassword(u8 user);

    /**
     * @brief Checks a password. After each wrong one the answer takes longer, up to 30 seconds.
     * @param user user
     * @param password text; erased
     * @return true if it is right
     * @author Érick Radmann
     */
    static bool check(u8 user, char* password);

    /**
     * @brief Starts using the shell as another user, until leave.
     * @param user user
     * @return false if too many were started inside each other
     * @author Érick Radmann
     */
    static bool enter(u8 user);

    /**
     * @brief Goes back to the user before enter.
     * @return false if the session started as this user
     * @author Érick Radmann
     */
    static bool leave();

    /**
     * @brief State of a session, kept while another one runs.
     * @author Érick Radmann
     */
    struct Session {
        u8 user;
        u32 depth;
        u32 base;
    };

    /**
     * @brief Starts a session. What sudo remembers is forgotten.
     * @param user its user
     * @return the previous session, for end
     * @author Érick Radmann
     */
    static Session begin(u8 user);

    /**
     * @brief Ends a session.
     * @param previous what begin returned
     * @author Érick Radmann
     */
    static void end(const Session& previous);
};
