/**
 * @file web.cpp
 * @brief Web server implementation (API documented in web.h).
 *
 * Port 80 only answers with the address of the encrypted page. On port 443:
 *
 *   GET  /                             the page, net/webPage.html
 *   GET  /api/hello                    salt of the password and a new session
 *   GET  /api/state                    what the board is doing
 *   POST /api/pin?n=PIN&v=0|1          changes an output
 *   POST /api/pwm?n=PIN&hz=HZ&on=N     square wave, on during N thousandths of the time
 *
 * The last three need the header "X-Morley: SESSION NUMBER SIGNATURE". The number grows at each request of the session;
 * the signature is the HMAC-SHA256, with the key of Web::deriveKey, of "SESSION NUMBER METHOD PATH".
 * @author Érick Radmann
 */

#include "web.h"
#include "bluetooth.h"
#include "gpioDriver.h"
#include "hardware.h"
#include "hmac.h"
#include "ip.h"
#include "kernelHeap.h"
#include "kernelLog.h"
#include "monocypher.h"
#include "random.h"
#include "scheduler.h"
#include "sha256.h"
#include "station.h"

#define ROUNDS            10000u
#define SESSIONS          4u
#define SESSION_BYTES     16u
#define HANDSHAKE_MS      4000u
#define IDLE_MS           10000u /* a page that is open asks again before this */
#define FIRST_BYTE_MS     1200u /* time to repeat a lost packet, but no more: browsers open connections that they may not use, and the next client waits */
#define REQUEST_MS        2000u
#define REQUEST_BYTES_MAX 8192u
#define LINE_MAX          192u
#define WRONG_DELAY_MS    300u
#define PRIORITY          10u
#define STACK_BYTES       4608u
#define CHUNK_BYTES       512u
#define PWM_MAX_HZ        312500u

asm(".section .rodata.webPage, \"a\"\n"
    ".global webPage, webPageEnd\n"
    "webPage: .incbin \"net/webPage.html\"\n"
    "webPageEnd:\n"
    ".previous\n");
extern "C" const u8 webPage[], webPageEnd[];

/**
 * @brief Browser that asked for a session.
 * @author Érick Radmann
 */
struct Session {
    u8 id[SESSION_BYTES];
    u32 number;   /* of the last request accepted; 0 = it did not prove that it knows the password */
    u32 usedAt;
    bool isValid;
};

/**
 * @brief What only exists while the server is on.
 * @author Érick Radmann
 */
struct Server {
    Web::Config config;
    Session sessions[SESSIONS];
    u32 wrongCount;
    Tls::Identity identity;
    u32 identityAddress; /* 0 while the certificate is not ready */
};

static Server* server; /* in the heap; the thread frees it */
static volatile bool on, running;

/* ------------------------------------------------------------------ crypto */

void Web::deriveKey(const char* password, const u8 salt[SALT_BYTES], u8 key[KEY_BYTES]) {
    u32 length = 0;
    while (password[length] != '\0' && length < 64) length++;
    Hmac hmac((const u8*)password, length);
    static const u8 first[4] = { 0, 0, 0, 1 };
    u8 block[32];
    Sha256 message = hmac.inner;
    message.update(salt, SALT_BYTES);
    message.update(first, sizeof(first));
    hmac.finish(message, block);
    for (u32 i = 0; i < KEY_BYTES; i++) key[i] = block[i];
    for (u32 round = 1; round < ROUNDS; round++) {
        message = hmac.inner;
        message.update(block, sizeof(block));
        hmac.finish(message, block);
        for (u32 i = 0; i < KEY_BYTES; i++) key[i] ^= block[i];
    }
    crypto_wipe(block, sizeof(block));
    crypto_wipe(&hmac, sizeof(hmac));
}

/* -------------------------------------------------------------------- text */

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
 * @brief Skips a fixed text.
 * @param at position in the line; advances past the text if it is there
 * @param expected text
 * @return false if something else is there
 * @author Érick Radmann
 */
static bool skip(const char** at, const char* expected) {
    const char* p = *at;
    for (; *expected != '\0'; p++, expected++) {
        if (*p != *expected) return false;
    }
    *at = p;
    return true;
}

/**
 * @brief Reads a decimal number.
 * @param at position in the line; advances past the digits
 * @param value receives the number
 * @return false if there is none, or it does not fit
 * @author Érick Radmann
 */
static bool readNumber(const char** at, u32* value) {
    const char* p = *at;
    *value = 0;
    for (; *p >= '0' && *p <= '9'; p++) {
        if (*value > 99999999) return false;
        *value = *value * 10 + (u32)(*p - '0');
    }
    bool ok = p != *at;
    *at = p;
    return ok;
}

/**
 * @brief Reads bytes in lower-case hexadecimal.
 * @param at position in the line; advances past them
 * @param bytes receives them
 * @param count bytes wanted
 * @return false if there are not enough digits
 * @author Érick Radmann
 */
static bool readBytes(const char** at, u8* bytes, u32 count) {
    for (u32 i = 0; i < 2 * count; i++, ++*at) {
        char c = **at;
        u8 digit = c >= '0' && c <= '9' ? (u8)(c - '0') : c >= 'a' && c <= 'f' ? (u8)(c - 'a' + 10) : 255;
        if (digit == 255) return false;
        bytes[i / 2] = (u8)(bytes[i / 2] << 4 | digit);
    }
    return true;
}

/**
 * @brief Connection with or without encryption.
 * @author Érick Radmann
 */
struct Client {
    Connection* link;
    Tls* tls; /* nullptr = without */

    /**
     * @brief Reads one byte, without waiting.
     * @param c receives it
     * @return false if there is none now
     * @author Érick Radmann
     */
    bool read(char* c) { return tls != nullptr ? tls->read(c) : Ip::read(link, c); }

    /**
     * @brief Tells whether the client is still there.
     * @return true if so
     * @author Érick Radmann
     */
    bool isOpen() const { return tls != nullptr ? tls->isOpen() : Ip::isOpen(link); }

    /**
     * @brief Sends bytes.
     * @param data bytes
     * @param length number of bytes
     * @author Érick Radmann
     */
    void write(const u8* data, u32 length) {
        if (tls != nullptr) tls->write(data, length);
        else Ip::write(link, data, length);
    }
};

/**
 * @brief Answer being written, sent in pieces.
 * @author Érick Radmann
 */
struct Reply {
    Client* client;
    u32 length;
    bool isBody;                    /* the contents go in chunks, because their size is only known at the end */
    u8 frame[6 + CHUNK_BYTES + 7];  /* size of the chunk, contents, and the marks after them */

    /**
     * @brief Sends what is waiting.
     * @param isLast true to also end the answer
     * @author Érick Radmann
     */
    void flush(bool isLast = false) {
        u8 *start = frame + 6, *end = start + length;
        if (isBody && length > 0) {
            start = frame;
            for (u32 i = 0; i < 4; i++) frame[i] = (u8)"0123456789abcdef"[length >> (12 - 4 * i) & 15];
            frame[4] = '\r';
            frame[5] = '\n';
            *end++ = '\r';
            *end++ = '\n';
        }
        for (const char* p = "0\r\n\r\n"; isLast && *p != '\0'; p++) *end++ = (u8)*p;
        client->write(start, (u32)(end - start));
        length = 0;
    }

    /**
     * @brief Adds text.
     * @param text text; there is no escaping, so nothing that came from outside may go inside JSON
     * @return this answer
     * @author Érick Radmann
     */
    Reply& operator<<(const char* text) {
        for (; *text != '\0'; text++) {
            if (length == CHUNK_BYTES) flush();
            frame[6 + length++] = (u8)*text;
        }
        return *this;
    }

    /**
     * @brief Adds a number.
     * @param value number
     * @return this answer
     * @author Érick Radmann
     */
    Reply& operator<<(u32 value) {
        char digits[11];
        u32 at = sizeof(digits) - 1;
        digits[at] = '\0';
        do digits[--at] = (char)('0' + value % 10); while ((value /= 10) != 0);
        return *this << digits + at;
    }

    /**
     * @brief Adds bytes in hexadecimal.
     * @param bytes bytes
     * @param count number of bytes
     * @author Érick Radmann
     */
    void hex(const u8* bytes, u32 count) {
        for (u32 i = 0; i < count; i++) {
            const char pair[3] = { "0123456789abcdef"[bytes[i] >> 4], "0123456789abcdef"[bytes[i] & 15], '\0' };
            *this << pair;
        }
    }

    /**
     * @brief Starts the answer.
     * @param status code and its name
     * @param type type of the contents
     * @return this answer
     * @author Érick Radmann
     */
    Reply& begin(const char* status, const char* type = "application/json") {
        /* the page needs nothing from outside, and no other site may show it inside a frame */
        *this << "HTTP/1.1 " << status << "\r\nContent-Type: " << type
                     << "\r\nTransfer-Encoding: chunked\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
                        "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; "
                        "connect-src 'self'; img-src data:; base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\n\r\n";
        flush();
        isBody = true;
        return *this;
    }

    /**
     * @brief Answers with an error.
     * @param status code and its name
     * @param reason text for people
     * @author Érick Radmann
     */
    void refuse(const char* status, const char* reason) { begin(status) << "{\"error\":\"" << reason << "\"}"; }
};

/* ---------------------------------------------------------------- requests */

/**
 * @brief Request, without what is not used.
 * @author Érick Radmann
 */
struct Request {
    char line[LINE_MAX];      /* "METHOD PATH", as it is signed */
    char signature[LINE_MAX]; /* value of X-Morley */
    bool isLast;              /* the connection must not be used again */
};

/**
 * @brief Looks at one line of the header.
 * @param line line
 * @param name lower-case name, with the colon
 * @return the value, or nullptr if the line is another one
 * @author Érick Radmann
 */
static const char* valueOf(const char* line, const char* name) {
    for (; *name != '\0'; line++, name++) {
        if ((*line >= 'A' && *line <= 'Z' ? *line + 32 : *line) != *name) return nullptr;
    }
    while (*line == ' ') line++;
    return line;
}

/**
 * @brief Reads one line of the request.
 * @param client client
 * @param firstMs time that the first byte may take; if the client was here before, only while nobody else waits
 * @param text receives the line without its end; empty if it does not fit
 * @param left bytes that the client may still send
 * @param start tick when the client was accepted
 * @param length receives the bytes of the line, even if it did not fit
 * @return false if the client left, took too long or sent too much
 * @author Érick Radmann
 */
static bool readLine(Client& client, u32 firstMs, char text[LINE_MAX], u32* left, u32 start, u32* length) {
    for (*length = 0; *left > 0;) {
        char c;
        if (!client.read(&c)) {
            u32 waited = Scheduler::currentTick() - start;
            bool isIdle = *left == REQUEST_BYTES_MAX;
            if (!on || !client.isOpen() || waited > (isIdle ? firstMs : firstMs + REQUEST_MS)) return false;
            if (isIdle && firstMs == IDLE_MS && Ip::isWebWanted()) return false;
            Scheduler::sleepTicks(isIdle ? 5 : 1);
            continue;
        }
        --*left;
        if (c == '\n') {
            text[*length < LINE_MAX ? *length : 0] = '\0';
            return true;
        }
        if (c == '\r') continue;
        if (*length < LINE_MAX - 1) text[*length] = c;
        ++*length;
    }
    return false;
}

/**
 * @brief Reads a request up to the end of the header.
 * @param client client
 * @param firstMs as in readLine
 * @param r receives the request
 * @return false if there is nothing to answer
 * @author Érick Radmann
 */
static bool readRequest(Client& client, u32 firstMs, Request* r) {
    u32 left = REQUEST_BYTES_MAX, start = Scheduler::currentTick(), length;
    if (!readLine(client, firstMs, r->line, &left, start, &length)) return false;
    u32 spaces = 0;
    for (char* p = r->line; *p != '\0'; p++) {
        if (*p == ' ' && ++spaces == 2) *p-- = '\0'; /* the version does not matter; the loop ends here */
    }
    r->signature[0] = '\0';
    r->isLast = false;
    for (;;) {
        char line[LINE_MAX];
        if (!readLine(client, firstMs, line, &left, start, &length)) return false;
        if (length == 0) return true;
        const char* value;
        if ((value = valueOf(line, "x-morley:")) != nullptr) {
            u32 n = 0;
            do r->signature[n] = value[n]; while (value[n++] != '\0');
        }
        /* nothing here has a body: what comes after one that is sent anyway is not a request */
        if (valueOf(line, "transfer-encoding:") != nullptr) r->isLast = true;
        if ((value = valueOf(line, "content-length:")) != nullptr && (value[0] != '0' || value[1] != '\0')) r->isLast = true;
        if ((value = valueOf(line, "connection:")) != nullptr && (value[0] | 32) == 'c') r->isLast = true; /* close */
    }
}

/**
 * @brief Creates a session and tells the browser what it needs to sign.
 * @param reply answer
 * @author Érick Radmann
 */
static void hello(Reply& reply) {
    /* who did not prove to know the password leaves first, so that a stranger does not push the others out */
    Session* place = &server->sessions[0];
    u32 now = Scheduler::currentTick();
    for (Session& s : server->sessions) {
        if (!s.isValid) {
            place = &s;
            break;
        }
        bool isStranger = s.number == 0, placeIsStranger = place->number == 0;
        if (isStranger != placeIsStranger ? isStranger : now - s.usedAt > now - place->usedAt) place = &s;
    }
    u8 noise[32];
    Random::noise(noise);
    for (u32 i = 0; i < SESSION_BYTES; i++) place->id[i] = noise[i];
    place->number = 0;
    place->usedAt = now;
    place->isValid = true;
    reply.begin("200 OK") << "{\"salt\":\"";
    reply.hex(server->config.salt, sizeof(server->config.salt));
    reply << "\",\"session\":\"";
    reply.hex(place->id, SESSION_BYTES);
    reply << "\"}";
}

/**
 * @brief Checks who sent a request.
 * @param r request
 * @return true if it was signed with the password and is not a repetition
 * @author Érick Radmann
 */
static bool isSigned(const Request& r) {
    const char* at = r.signature;
    u8 id[SESSION_BYTES], given[32], right[32];
    u32 number;
    if (!readBytes(&at, id, sizeof(id)) || !skip(&at, " ") || !readNumber(&at, &number) || !skip(&at, " ")) return false;
    u32 signedLength = (u32)(at - r.signature);
    if (!readBytes(&at, given, sizeof(given)) || *at != '\0') return false;
    for (Session& s : server->sessions) {
        if (!s.isValid || crypto_verify16(s.id, id) != 0) continue;
        Hmac hmac(server->config.key, sizeof(server->config.key));
        Sha256 message = hmac.inner;
        message.update(r.signature, signedLength);
        message.update(r.line, textLength(r.line));
        hmac.finish(message, right);
        if (crypto_verify32(given, right) != 0) {
            if (server->wrongCount++ % 100 == 0) KernelLog::Line("web", KernelLog::Level::Warning) << "wrong password";
            Scheduler::sleepTicks(WRONG_DELAY_MS);
            return false;
        }
        if (number <= s.number) return false;
        s.number = number;
        s.usedAt = Scheduler::currentTick();
        return true;
    }
    return false;
}

/**
 * @brief Describes the board, in JSON.
 * @param reply answer
 * @author Érick Radmann
 */
static void state(Reply& reply) {
    reply.begin("200 OK") << "{\"version\":\"" MORLEY_VERSION "\",\"uptime\":" << Scheduler::currentTick() / KERNEL_TICK_HZ
                          << ",\"free\":" << kernelHeapFreeBytes() << ",\"used\":" << kernelHeapUsedBytes()
                          << ",\"signal\":-" << (u32)-Station::signal() << ",\"bluetooth\":" << (Bluetooth::status().on ? "true" : "false");
    s32 celsius = chipTemperature();
    reply << ",\"temperature\":";
    if (celsius < 0) reply << "null";
    else reply << (u32)celsius;

    reply << ",\"pins\":[";
    const char* comma = "";
    for (u32 pin = 0; pin < 40; pin++) {
        if (!server->config.allows(pin)) continue;
        reply << comma << "{\"pin\":" << pin << ",\"value\":" << (GpioDriver::read(pin) ? 1u : 0u)
              << ",\"output\":" << (GpioDriver::isOutputCapable(pin) ? "true" : "false") << "}";
        comma = ",";
    }
    reply << "],\"analog\":[";
    comma = "";
    for (u32 pin = 34; pin < 40; pin++) { /* input only: measuring one that may be an output would disturb it */
        u32 raw, millivolts;
        if (!readAnalogPin(pin, &raw, &millivolts)) continue;
        reply << comma << "{\"pin\":" << pin << ",\"raw\":" << raw << ",\"millivolts\":" << millivolts << "}";
        comma = ",";
    }
    reply << "],\"tasks\":[";
    comma = "";
    Thread t;
    for (u32 slot = 0; slot < MAX_THREADS; slot++) {
        if (!Scheduler::snapshotThread(slot, &t) || t.state == ThreadState::Zombie) continue;
        reply << comma << "{\"id\":" << t.threadId << ",\"name\":\"" << t.name << "\",\"priority\":" << t.basePriority
              << ",\"milliseconds\":" << t.cpuTicks << "}";
        comma = ",";
    }
    reply << "]}";
}

/**
 * @brief Changes a pin.
 * @param reply answer
 * @param at request after "POST /api/"
 * @author Érick Radmann
 */
static void control(Reply& reply, const char* at) {
    u32 pin, value, hertz = 0;
    bool isPwm = skip(&at, "pwm?n=");
    bool ok = (isPwm || skip(&at, "pin?n=")) && readNumber(&at, &pin);
    if (isPwm) {
        ok = ok && skip(&at, "&hz=") && readNumber(&at, &hertz) && hertz > 0 && hertz <= PWM_MAX_HZ && skip(&at, "&on=") &&
             readNumber(&at, &value) && value <= 1000;
    } else {
        ok = ok && skip(&at, "&v=") && readNumber(&at, &value) && value <= 1;
    }
    if (!ok || *at != '\0') return reply.refuse("400 Bad Request", "invalid values");
    if (!server->config.allows(pin) || !GpioDriver::isOutputCapable(pin)) return reply.refuse("403 Forbidden", "this pin is not allowed (web pins)");
    const char* problem = nullptr;
    if (isPwm) problem = setPwm(pin, hertz, value);
    else GpioDriver::write(pin, value != 0);
    if (problem != nullptr) return reply.refuse("409 Conflict", problem);
    reply.begin("200 OK") << "{}";
}

/**
 * @brief Answers one request.
 * @param client client
 * @param firstMs as in readLine
 * @return false if the connection must end
 * @author Érick Radmann
 */
static bool serve(Client& client, u32 firstMs) {
    Request r;
    if (!readRequest(client, firstMs, &r)) return false;
    Reply reply;
    reply.client = &client;
    reply.length = 0;
    reply.isBody = false;
    const char* at = r.line;
    if (skip(&at, "GET /") && *at == '\0') {
        reply.begin("200 OK", "text/html; charset=utf-8");
        for (const u8* p = webPage; p != webPageEnd; p++) {
            if (reply.length == CHUNK_BYTES) reply.flush();
            reply.frame[6 + reply.length++] = *p;
        }
        reply.flush(true);
        return !r.isLast && client.isOpen();
    }
    at = r.line;
    bool isGet = skip(&at, "GET /api/"), isPost = !isGet && skip(&at, "POST /api/");
    if (!isGet && !isPost) {
        reply.refuse("404 Not Found", "not found");
    } else if (isGet && skip(&at, "hello") && *at == '\0') {
        hello(reply);
    } else if (!isSigned(r)) {
        reply.refuse("401 Unauthorized", "password needed");
    } else if (isPost) {
        control(reply, at);
    } else if (skip(&at, "state") && *at == '\0') {
        state(reply);
    } else {
        reply.refuse("404 Not Found", "not found");
    }
    reply.flush(true);
    return !r.isLast && client.isOpen();
}

/**
 * @brief Serves a browser that already uses https, until it leaves or another one waits.
 * @param link client
 * @author Érick Radmann
 */
static void serveSecure(Connection* link) {
    Tls* tls = (Tls*)kernelHeapAlloc(sizeof(Tls), 8);
    if (tls == nullptr) return;
    for (u32 i = 0; i < sizeof(Tls); i++) ((u8*)tls)[i] = 0;
    if (tls->open(link, server->identity, HANDSHAKE_MS)) {
        Client client = { link, tls };
        u32 firstMs = FIRST_BYTE_MS;
        while (serve(client, firstMs)) firstMs = IDLE_MS;
    }
    tls->close();
    kernelHeapFree((u8*)tls);
}

/**
 * @brief Tells a browser that came without encryption where the page is.
 * @param link client
 * @author Érick Radmann
 */
static void redirect(Connection* link) {
    Client client = { link, nullptr };
    Request r;
    if (!readRequest(client, FIRST_BYTE_MS, &r)) return;
    Reply reply;
    reply.client = &client;
    reply.length = 0;
    reply.isBody = false;
    u32 a = Ip::address();
    reply << "HTTP/1.1 307 Temporary Redirect\r\nLocation: https://" << (a >> 24) << "." << (a >> 16 & 255) << "." << (a >> 8 & 255) << "."
          << (a & 255) << "/\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    reply.flush();
}

/* ------------------------------------------------------------------ thread */

/**
 * @brief Thread that serves the clients, one at a time.
 * @author Érick Radmann
 */
static void run(void*) {
    while (on) {
        if (Ip::address() != 0 && Ip::address() != server->identityAddress) {
            server->identityAddress = 0;
            Tls::identify(server->config.secret, Ip::address(), &server->identity);
            server->identityAddress = Ip::address();
        }
        bool isSecure = true;
        Connection* link = Ip::accept(Web::PORT);
        if (link == nullptr) {
            isSecure = false;
            link = Ip::accept(Web::OLD_PORT);
        }
        if (link == nullptr) {
            Scheduler::sleepTicks(5);
            continue;
        }
        /* shortcut: a client that reads slowly keeps the others waiting; limit the time of the answer, or serve two at a time, if it happens */
        if (isSecure) serveSecure(link);
        else redirect(link);
        Ip::close(link);
    }
    crypto_wipe(server, sizeof(*server));
    kernelHeapFree((u8*)server);
    running = false;
}

const char* Web::start(const Config& given) {
    stop();
    server = (Server*)kernelHeapAlloc(sizeof(Server), 8);
    if (server == nullptr) return "out of memory";
    for (u32 i = 0; i < sizeof(Server); i++) ((u8*)server)[i] = 0;
    server->config = given;
    on = running = true;
    if (Scheduler::createThread("web", run, nullptr, PRIORITY, STACK_BYTES, CORE_PRO, true, true) <= 0) {
        on = running = false;
        kernelHeapFree((u8*)server);
        return "out of memory or task slots";
    }
    Ip::listenToWeb(true);
    return nullptr;
}

void Web::stop() {
    Ip::listenToWeb(false);
    on = false;
    while (running) Scheduler::sleepTicks(1);
}

bool Web::isOn() { return on; }

const u8* Web::fingerprint() { return on && server->identityAddress != 0 ? server->identity.fingerprint : nullptr; }
