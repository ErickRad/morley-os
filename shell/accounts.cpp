/**
 * @file accounts.cpp
 * @brief Users and passwords (API documented in accounts.h), and the commands su, sudo and passwd.
 * @author Érick Radmann
 */

#include "accounts.h"
#include "commands.h"
#include "kernelHeap.h"
#include "kernelLog.h"
#include "monocypher.h"
#include "random.h"
#include "scheduler.h"
#include "shellCore.h"

#define SHADOW_FILE     "/etc/shadow"
#define USERS           2u
#define SALT_BYTES      16u
#define HASH_BYTES      32u
#define ARGON_BLOCKS    8u  /* KB of memory: the least it accepts, because there is little when the radio is busy */
#define ARGON_PASSES    24u /* makes one check take about a third of a second */
#define TRIES           3u
#define DELAY_LAST_MS   30000u
#define SUDO_MEMORY_MS  300000u
#define NESTED_MAX      8u

/**
 * @brief Line of /etc/shadow: name, salt and hash, in hexadecimal.
 * @author Érick Radmann
 */
struct Shadow {
    bool isSet;
    bool isDamaged;
    u8 salt[SALT_BYTES];
    u8 hash[HASH_BYTES];
};

static const char* const names[USERS] = { "root", "morley" }; /* Vfs::ROOT and Vfs::MORLEY */
static u32 failures;                /* wrong passwords since the last right one */
static u8 previousUsers[NESTED_MAX]; /* who called su, for exit */
static u32 depth, base;             /* used entries; the first one of this session */
static bool sudoRemembered;
static u8 sudoUser;
static u32 sudoAt;

/* --------------------------------------------------------------- passwords */

bool readHex(const u8* text, u32 length, u8* bytes, u32 count) {
    if (length < 2 * count) return false;
    for (u32 i = 0; i < 2 * count; i++) {
        u8 c = text[i];
        u8 digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 255;
        if (digit == 255) return false;
        bytes[i / 2] = (u8)(bytes[i / 2] << 4 | digit);
    }
    return true;
}

/**
 * @brief Reads the password line of a user.
 * @param user user
 * @return the line; isSet is false if there is none
 * @author Érick Radmann
 */
static Shadow readShadow(u8 user) {
    Shadow s = {};
    VfsNode* file = Vfs::resolvePath(Vfs::getRoot(), SHADOW_FILE);
    if (file == nullptr || file->type != VfsNodeType::File) return s;
    Text text = { file->dataBuffer, file->dataSize, nullptr };
    const u8* line;
    u32 at = 0, length, nameLength = strLength(names[user]);
    while (nextLine(text, &at, &line, &length)) {
        u32 i = 0;
        while (i < nameLength && i < length && line[i] == (u8)names[user][i]) i++;
        if (i < nameLength || i >= length || line[i] != ':') continue;
        line += i + 1;
        length -= i + 1;
        s.isSet = true;
        s.isDamaged = length != 2 * (SALT_BYTES + HASH_BYTES) + 1 || line[2 * SALT_BYTES] != ':' ||
                      !readHex(line, length, s.salt, SALT_BYTES) ||
                      !readHex(line + 2 * SALT_BYTES + 1, length - 2 * SALT_BYTES - 1, s.hash, HASH_BYTES);
        return s;
    }
    return s;
}

/**
 * @brief Writes /etc/shadow and saves the files.
 * @param lines one for each user
 * @return false on failure (the error was already shown)
 * @author Érick Radmann
 */
static bool writeShadow(const Shadow lines[USERS]) {
    char text[USERS * (2 * (SALT_BYTES + HASH_BYTES) + 12)];
    u32 length = 0;
    for (u32 user = 0; user < USERS; user++) {
        if (!lines[user].isSet) continue;
        for (const char* n = names[user]; *n != '\0'; n++) text[length++] = *n;
        for (u32 i = 0; i < SALT_BYTES + HASH_BYTES; i++) {
            if (i == 0 || i == SALT_BYTES) text[length++] = ':';
            u8 b = i < SALT_BYTES ? lines[user].salt[i] : lines[user].hash[i - SALT_BYTES];
            text[length++] = "0123456789abcdef"[b >> 4];
            text[length++] = "0123456789abcdef"[b & 15];
        }
        text[length++] = '\n';
    }
    u8 before = Vfs::user;
    Vfs::user = Vfs::ROOT; /* an ordinary user may change their own password */
    VfsNode* file = Vfs::resolvePath(Vfs::getRoot(), SHADOW_FILE);
    if (file == nullptr) file = createAt("passwd", SHADOW_FILE, false);
    if (file != nullptr) file->mode = 0600;
    bool ok = file != nullptr && writePath("passwd", SHADOW_FILE, (const u8*)text, length, false) && saveFiles("passwd");
    Vfs::user = before;
    return ok;
}

/**
 * @brief Turns a password into its hash.
 * @param password text; erased
 * @param salt salt
 * @param hash receives HASH_BYTES
 * @return false without memory
 * @author Érick Radmann
 */
static bool hashPassword(char* password, const u8 salt[SALT_BYTES], u8 hash[HASH_BYTES]) {
    u32 length = strLength(password);
    u8* work = kernelHeapAlloc(ARGON_BLOCKS * 1024, 8);
    if (work != nullptr) {
        crypto_argon2_config config = { CRYPTO_ARGON2_ID, ARGON_BLOCKS, ARGON_PASSES, 1 };
        crypto_argon2_inputs inputs = { (const u8*)password, salt, length, SALT_BYTES };
        crypto_argon2(hash, HASH_BYTES, work, config, inputs, crypto_argon2_no_extras);
        kernelHeapFree(work);
    }
    crypto_wipe(password, length);
    return work != nullptr;
}

bool Accounts::find(const char* name, u8* user) {
    for (u8 i = 0; i < USERS; i++) {
        if (!strEqual(name, names[i])) continue;
        *user = i;
        return true;
    }
    return false;
}

const char* Accounts::name(u8 user) { return names[user]; }

bool Accounts::hasPassword(u8 user) { return readShadow(user).isSet; }

bool Accounts::check(u8 user, char* password) {
    Shadow s = readShadow(user);
    u8 hash[HASH_BYTES];
    if (!hashPassword(password, s.salt, hash)) {
        fail("password", "out of memory");
        return false;
    }
    bool ok = s.isSet && !s.isDamaged && crypto_verify32(hash, s.hash) == 0;
    crypto_wipe(hash, sizeof(hash));
    if (ok) {
        failures = 0;
        return true;
    }
    KernelLog::Line("login", KernelLog::Level::Warning) << "wrong password for " << names[user];
    u32 delay = 1000u << (failures < 5 ? failures : 5);
    failures++;
    Scheduler::sleepTicks(delay < DELAY_LAST_MS ? delay : DELAY_LAST_MS);
    return false;
}

/**
 * @brief Asks for the password of a user, until it is right.
 * @param cmd command that asks
 * @param user user
 * @return false after three wrong ones, or Ctrl+C
 * @author Érick Radmann
 */
static bool askPassword(const char* cmd, u8 user) {
    char password[PASSWORD_MAX + 1], prompt[32] = "Password of ";
    u32 n = strLength(prompt);
    for (const char* p = names[user]; *p != '\0'; p++) prompt[n++] = *p;
    prompt[n++] = ':';
    prompt[n++] = ' ';
    for (u32 i = 0; i < TRIES; i++) {
        if (!readSecret(prompt, password, sizeof(password))) break;
        if (Accounts::check(user, password)) return true;
        if (i + 1 < TRIES) fail(cmd, "wrong password, try again");
    }
    fail(cmd, "authentication failure");
    return false;
}

/* ---------------------------------------------------------------- sessions */

bool Accounts::enter(u8 user) {
    if (depth == NESTED_MAX) return false;
    previousUsers[depth++] = Vfs::user;
    Vfs::user = user;
    return true;
}

bool Accounts::leave() {
    if (depth == base) return false;
    Vfs::user = previousUsers[--depth];
    return true;
}

Accounts::Session Accounts::begin(u8 user) {
    Session previous = { Vfs::user, depth, base };
    base = depth;
    Vfs::user = user;
    sudoRemembered = false;
    return previous;
}

void Accounts::end(const Session& previous) {
    Vfs::user = previous.user;
    depth = previous.depth;
    base = previous.base;
    sudoRemembered = false;
}

/* ---------------------------------------------------------------- commands */

/**
 * @brief su command: changes the user; without a name, to root. Only root is not asked for a password.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdSu(u32 argc, char* argv[]) {
    u32 at = argc > 1 && strEqual(argv[1], "-") ? 2 : 1;
    u8 user = Vfs::ROOT;
    if (argc > at + 1) return fail("su", "usage: su [root|morley]");
    if (argc > at && !Accounts::find(argv[at], &user)) return fail("su", "unknown user (root or morley)");
    if (Vfs::user != Vfs::ROOT && user != Vfs::user && (Accounts::hasPassword(user) || Accounts::hasPassword(Vfs::ROOT)) &&
        !askPassword("su", user)) return;
    if (!Accounts::enter(user)) fail("su", "too many users inside each other (run exit)");
}

/**
 * @brief sudo command: runs one command as root.
 *
 * It asks for the password of who calls it, or the one of root if that user has none, and remembers it for 5 minutes
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdSudo(u32 argc, char* argv[]) {
    u8 user = Vfs::user;
    bool isRemembered = sudoRemembered && sudoUser == user && Scheduler::currentTick() - sudoAt < SUDO_MEMORY_MS;
    if (user != Vfs::ROOT && !isRemembered) {
        u8 owner = Accounts::hasPassword(user) ? user : Vfs::ROOT;
        if (Accounts::hasPassword(owner) && !askPassword("sudo", owner)) return;
        sudoRemembered = true;
        sudoUser = user;
        sudoAt = Scheduler::currentTick();
    }
    bool isShell = strEqual(argv[1], "-i");
    if (isShell || strEqual(argv[1], "su")) { /* stays as that user */
        u8 other = Vfs::ROOT;
        if (argc > 2 && !strEqual(argv[2], "-") && !Accounts::find(argv[2], &other)) return fail("su", "unknown user (root or morley)");
        if (!Accounts::enter(other)) fail("sudo", "too many users inside each other (run exit)");
        return;
    }
    if (user != Vfs::ROOT) KernelLog::Line("sudo") << names[user] << " ran " << argv[1];
    u32 depthBefore = depth, baseBefore = base;
    base = depth; /* an exit inside the command must not change who comes back */
    Vfs::user = Vfs::ROOT;
    runCommand(argc - 1, argv + 1);
    Vfs::user = user;
    depth = depthBefore;
    base = baseBefore;
}

bool readNewPassword(const char* cmd, char password[PASSWORD_MAX + 1]) {
    char again[PASSWORD_MAX + 1];
    if (!readSecret("New password: ", password, PASSWORD_MAX + 1)) return false;
    const char* problem = strLength(password) < PASSWORD_MIN ? "it must have at least 8 characters" : nullptr;
    if (problem == nullptr) {
        bool isRead = readSecret("Type it again: ", again, sizeof(again));
        if (isRead && strEqual(password, again)) {
            crypto_wipe(again, sizeof(again));
            return true;
        }
        crypto_wipe(again, sizeof(again));
        if (isRead) problem = "they are different, nothing was changed";
    }
    crypto_wipe(password, PASSWORD_MAX + 1);
    if (problem != nullptr) fail(cmd, problem);
    return false;
}

/**
 * @brief passwd command: sets, changes or removes (-d) a password.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdPasswd(u32 argc, char* argv[]) {
    u32 flags;
    u8 user = Vfs::user;
    if (!takeOptions(&argc, argv, "d", &flags)) return;
    if (argc > 2) return fail("passwd", "usage: passwd [-d] [root|morley]");
    if (argc == 2 && !Accounts::find(argv[1], &user)) return fail("passwd", "unknown user (root or morley)");
    if (Vfs::user != Vfs::ROOT && (user != Vfs::user || flags != 0)) return fail("passwd", "only root can do this (try sudo)");
    if (Vfs::user != Vfs::ROOT && Accounts::hasPassword(user) && !askPassword("passwd", user)) return;

    Shadow lines[USERS];
    for (u8 i = 0; i < USERS; i++) lines[i] = readShadow(i);
    lines[user] = {};
    if (flags == 0) {
        char password[PASSWORD_MAX + 1];
        if (!readNewPassword("passwd", password)) return;
        u8 noise[32];
        Random::noise(noise);
        for (u32 i = 0; i < SALT_BYTES; i++) lines[user].salt[i] = noise[i];
        lines[user].isSet = true;
        if (!hashPassword(password, lines[user].salt, lines[user].hash)) return fail("passwd", "out of memory, nothing was changed");
    }
    if (!writeShadow(lines)) return;
    outLine(flags != 0 ? "Password removed." : "Password saved.");
    if (!lines[Vfs::ROOT].isSet) outLine("root has no password: the console and su are open to anyone.");
    else if (user == Vfs::ROOT) outLine("The serial console asks for a login after the next exit or reboot.");
}
