/**
 * @file webCommand.cpp
 * @brief The web command, which sets up the web page of the board, and its start at boot.
 * @author Érick Radmann
 */

#include "commands.h"
#include "ip.h"
#include "kernelLog.h"
#include "monocypher.h"
#include "p256.h"
#include "random.h"
#include "shellCore.h"
#include "web.h"

#define WEB_FILE "/etc/web" /* a Saved, in hexadecimal */

/**
 * @brief What is kept between boots.
 * @author Érick Radmann
 */
struct Saved {
    Web::Config config;
    u32 hasPassword;
    u32 hasSecret;
    u32 isOn;
};

/**
 * @brief Reads WEB_FILE.
 * @return its contents, or everything empty if it does not exist or is damaged
 * @author Érick Radmann
 */
static Saved load() {
    Saved s = {};
    VfsNode* file = Vfs::resolvePath(Vfs::getRoot(), WEB_FILE);
    if (file != nullptr && file->type == VfsNodeType::File && !readHex(file->dataBuffer, file->dataSize, (u8*)&s, sizeof(s))) s = {};
    return s;
}

/**
 * @brief Writes WEB_FILE, saves the files, and turns the page on or off as it says.
 * @param s new contents
 * @return false on failure (the error was already shown)
 * @author Érick Radmann
 */
static bool apply(const Saved& s) {
    char text[2 * sizeof(s) + 1];
    for (u32 i = 0; i < sizeof(s); i++) {
        u8 b = ((const u8*)&s)[i];
        text[2 * i] = "0123456789abcdef"[b >> 4];
        text[2 * i + 1] = "0123456789abcdef"[b & 15];
    }
    text[sizeof(text) - 1] = '\n';
    if (!writePath("web", WEB_FILE, (const u8*)text, sizeof(text), false)) return false;
    Vfs::resolvePath(Vfs::getRoot(), WEB_FILE)->mode = 0600;
    if (!saveFiles("web")) return false;
    if (!s.isOn) {
        Web::stop();
        return true;
    }
    const char* problem = Web::start(s.config);
    if (problem != nullptr) fail("web", problem);
    return problem == nullptr;
}

/**
 * @brief Shows whether the page is on, its address and the pins that it controls.
 * @author Érick Radmann
 */
static void showStatus() {
    Saved s = load();
    if (!Web::isOn()) {
        outLine(s.hasPassword ? "off" : "off, without a password (run web password)");
    } else if (Ip::address() == 0) {
        outLine("on, waiting for the Wi-Fi");
    } else {
        out("on: https://");
        outAddress(Ip::address());
        const u8* print;
        for (u32 i = 0; (print = Web::fingerprint()) == nullptr && i < 100; i++) Scheduler::sleepTicks(10);
        if (print != nullptr) out("\nSHA-256 of its certificate, to compare with the browser:\n");
        for (u32 i = 0; print != nullptr && i < 32; i++) {
            if (i > 0) outChar(i == 16 ? '\n' : ' ');
            outHex(print[i], 2);
        }
        outChar('\n');
    }
    out("pins allowed:");
    bool any = false;
    for (u32 pin = 0; pin < 40; pin++) {
        if (!s.config.allows(pin)) continue;
        outChar(any ? ',' : ' ');
        outU32(pin);
        any = true;
    }
    outLine(any ? "" : " none");
}

/**
 * @brief Reads a list of pins separated by commas.
 * @param list text; changed
 * @param pins receives one bit for each
 * @return false if one is not valid (the error was already shown)
 * @author Érick Radmann
 */
static bool readPins(char* list, u32 pins[2]) {
    pins[0] = pins[1] = 0;
    if (strEqual(list, "none")) return true;
    for (char* end = list;; list = end) {
        while (*end != ',' && *end != '\0') end++;
        bool isLast = *end == '\0';
        *end++ = '\0';
        u32 pin;
        if (!parsePin("web", list, false, &pin)) return false;
        pins[pin / 32] |= 1u << pin % 32;
        if (isLast) return true;
    }
}

/**
 * @brief web command: turns the page on or off, shows its state, sets its password and the pins it controls.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdWeb(u32 argc, char* argv[]) {
    if (argc == 2 && strEqual(argv[1], "status")) return showStatus();
    if (!requireRoot("web")) return;
    Saved s = load();
    if (argc == 2 && strEqual(argv[1], "on")) {
        if (!s.hasPassword) return fail("web", "it needs a password first (run web password)");
        u8 ignored[64];
        while (!s.hasSecret) {
            if (Ip::address() == 0) return fail("web", "join a Wi-Fi network first: the random numbers for the key come from the radio");
            Random::noise(s.config.secret);
            s.hasSecret = P256::publicKey(s.config.secret, ignored);
        }
        s.isOn = 1;
        if (apply(s)) showStatus();
    } else if (argc == 2 && strEqual(argv[1], "off")) {
        s.isOn = 0;
        apply(s);
    } else if (argc == 2 && strEqual(argv[1], "password")) {
        char password[PASSWORD_MAX + 1];
        if (!readNewPassword("web", password)) return;
        u8 noise[32];
        Random::noise(noise);
        for (u32 i = 0; i < Web::SALT_BYTES; i++) s.config.salt[i] = noise[i];
        Web::deriveKey(password, s.config.salt, s.config.key);
        crypto_wipe(password, sizeof(password));
        s.hasPassword = 1;
        if (apply(s)) outLine("Password of the page saved.");
    } else if (argc == 3 && strEqual(argv[1], "pins")) {
        if (readPins(argv[2], s.config.pins) && apply(s)) showStatus();
    } else {
        fail("web", "usage: web on | off | status | password | pins <2,4,...|none>");
    }
    crypto_wipe(&s, sizeof(s));
}

void startSavedWeb() {
    Saved s = load();
    const char* problem = s.isOn && s.hasPassword && s.hasSecret ? Web::start(s.config) : nullptr;
    if (problem != nullptr) KernelLog::Line("web", KernelLog::Level::Warning) << problem;
}
