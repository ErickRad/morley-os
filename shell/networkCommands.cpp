/**
 * @file networkCommands.cpp
 * @brief Commands for the network: ping, names, configuration, downloads and others.
 * @author Érick Radmann
 */

#include "commands.h"
#include "dns.h"
#include "hwRegs.h"
#include "bluetooth.h"
#include "ip.h"
#include "kernelHeap.h"
#include "shellCore.h"
#include "station.h"

#define PING_BYTES     56u
#define ANSWER_WAIT_MS 2000u

/**
 * @brief Refuses a command without a network.
 * @param cmd command name, used in the error message
 * @return false if there is no address (the error was already shown)
 * @author Érick Radmann
 */
static bool requireNetwork(const char* cmd) {
    if (Ip::address() != 0) return true;
    fail(cmd, "no network (see wifi status)");
    return false;
}

/**
 * @brief Sends a question and waits for the answer.
 * @param q question
 * @return false after Ctrl+C or a closed session
 * @author Érick Radmann
 */
static bool askAndWait(Ip::Question* q) {
    terminal.flush();
    Ip::ask(q);
    u32 start = Scheduler::currentTick();
    bool proceed = true;
    while (proceed && q->answer == Ip::Answer::Waiting && Scheduler::currentTick() - start < ANSWER_WAIT_MS) {
        Scheduler::sleepTicks(1);
        proceed = !interrupted();
    }
    Ip::giveUp();
    return proceed;
}

/**
 * @brief Parses an address such as 192.168.0.1.
 * @param text text
 * @param address receives the address
 * @return false if it is not one
 * @author Érick Radmann
 */
static bool parseAddress(const char* text, u32* address) {
    u32 value = 0;
    for (u32 part = 0; part < 4; part++) {
        u32 number = 0, digits = 0;
        for (; *text >= '0' && *text <= '9' && digits < 4; digits++) number = number * 10 + (u32)(*text++ - '0');
        if (digits == 0 || number > 255 || *text++ != (part < 3 ? '.' : '\0')) return false;
        value = value << 8 | number;
    }
    *address = value;
    return true;
}

/**
 * @brief Finds the address of a machine.
 * @param cmd command name, used in the error message
 * @param name name or address
 * @param address receives the address
 * @return false on failure (the error was already shown)
 * @author Érick Radmann
 */
static bool findHost(const char* cmd, const char* name, u32* address) {
    if (!requireNetwork(cmd)) return false;
    if (parseAddress(name, address)) return true;
    Ip::Status network = Ip::status();
    const char* problem = network.nameServer == 0 ? "the network has no name server" : "the name server did not answer";
    u8* message = kernelHeapAlloc(2 * Dns::MESSAGE_MAX, 4);
    if (message == nullptr) {
        fail(cmd, "out of memory");
        return false;
    }
    u8* reply = message + Dns::MESSAGE_MAX;
    for (u32 attempt = 0; attempt < 3 && network.nameServer != 0; attempt++) {
        u32 id = readReg32(RNG_DATA_REG) & 0xFFFF;
        u32 length = Dns::question(name, id, message);
        if (length == 0) {
            problem = "invalid name";
            break;
        }
        Ip::Question q = { network.nameServer, true, Dns::PORT, 64, message, length, reply, Dns::MESSAGE_MAX, {}, 0, 0, 0 };
        if (!askAndWait(&q)) {
            problem = "cancelled";
            break;
        }
        if (q.answer != Ip::Answer::Arrived) continue;
        problem = Dns::answer(reply, q.replyLength, id, address);
        break;
    }
    kernelHeapFree(message);
    if (problem != nullptr) fail(cmd, problem);
    return problem == nullptr;
}

/**
 * @brief Writes a time in milliseconds, with two decimals.
 * @param micros microseconds
 * @author Érick Radmann
 */
static void outMillis(u32 micros) {
    outU32(micros / 1000);
    outChar('.');
    outU32(micros / 100 % 10);
    outU32(micros / 10 % 10);
    out(" ms");
}

/**
 * @brief Writes a hardware address.
 * @param hardware 6 bytes
 * @author Érick Radmann
 */
static void outHardware(const u8* hardware) {
    for (u32 i = 0; i < 6; i++) {
        if (i > 0) outChar(':');
        outHex(hardware[i], 2);
    }
}

/**
 * @brief Writes "label address".
 * @param label label
 * @param address address
 * @param after text that follows
 * @author Érick Radmann
 */
static void outLabelled(const char* label, u32 address, const char* after) {
    out(label);
    outAddress(address);
    out(after);
}

/* ------------------------------------------------------------- questions */

/**
 * @brief ping command: -c changes the number of pings.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdPing(u32 argc, char* argv[]) {
    u32 count = 4, address, received = 0, sent = 0, total = 0;
    const char* name = argv[argc - 1];
    if (argc != 2 && !(argc == 4 && strEqual(argv[1], "-c") && parseU32(argv[2], &count) && count > 0)) {
        return fail("usage", "ping [-c count] <host>");
    }
    if (!findHost("ping", name, &address)) return;
    if (address == Ip::address()) return fail("ping", "this is the address of the board");
    out("PING ");
    out(name);
    outLabelled(" (", address, "): 56 bytes of data\n");
    u8 data[PING_BYTES], reply[PING_BYTES];
    for (u32 i = 0; i < sizeof(data); i++) data[i] = (u8)i;
    while (sent < count) {
        u32 start = Scheduler::currentTick();
        sent++;
        Ip::Question q = { address, false, sent & 0xFFFF, 64, data, sizeof(data), reply, sizeof(reply), {}, 0, 0, 0 };
        if (!askAndWait(&q)) break;
        if (q.answer == Ip::Answer::Arrived) {
            received++;
            total += q.micros;
            outU32(q.replyLength + 8);
            outLabelled(" bytes from ", q.from, ": seq=");
            outU32(sent);
            out(" ttl=");
            outU32(q.hops);
            out(" time=");
            outMillis(q.micros);
            outChar('\n');
        } else if (q.answer == Ip::Answer::Waiting) {
            outField("no answer: seq=", sent, "");
        } else {
            outLabelled("from ", q.from, q.answer == Ip::Answer::Expired ? ": too many routers\n" : ": unreachable\n");
        }
        u32 spent = Scheduler::currentTick() - start;
        if (sent < count && spent < 1000 && !pauseFor(1000 - spent)) break;
    }
    outU32(sent);
    out(" sent, ");
    outU32(received);
    out(" received, ");
    outU32((sent - received) * 100 / sent);
    out("% lost");
    if (received > 0) {
        out(", average ");
        outMillis(total / received);
    }
    outChar('\n');
    commandFailed = received == 0;
}

/**
 * @brief traceroute command: routers on the way to a machine.
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdTraceroute(u32, char* argv[]) {
    u32 address;
    if (!findHost("traceroute", argv[1], &address)) return;
    u8 data[PING_BYTES] = {}, reply[4];
    for (u32 hops = 1; hops <= 30; hops++) {
        outAligned(hops, 2);
        out("  ");
        Ip::Question q = {};
        for (u32 attempt = 0; attempt < 2 && q.answer == Ip::Answer::Waiting; attempt++) {
            q = { address, false, hops << 1 | attempt, hops, data, sizeof(data), reply, sizeof(reply), {}, 0, 0, 0 };
            if (!askAndWait(&q)) return outLine("^C");
        }
        if (q.answer == Ip::Answer::Waiting) {
            outLine("* (no answer)");
            continue;
        }
        outAddress(q.from);
        out("  ");
        outMillis(q.micros);
        outLine(q.answer == Ip::Answer::Unreachable ? "  unreachable" : "");
        if (q.answer != Ip::Answer::Expired) return;
    }
}

/**
 * @brief host and nslookup commands: address of a name.
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdHost(u32, char* argv[]) {
    u32 address;
    if (!findHost(argv[0], argv[1], &address)) return;
    out(argv[1]);
    outLabelled(" has address ", address, "\n");
}

#define NTP_PORT  123u
#define NTP_BYTES 48u
#define NTP_1970  2208988800u /* seconds from 1900 to 1970 */

/**
 * @brief ntpdate command: sets the clock from a time server.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdNtpdate(u32 argc, char* argv[]) {
    u32 address;
    if (!findHost("ntpdate", argc > 1 ? argv[1] : "pool.ntp.org", &address)) return;
    u8 request[NTP_BYTES] = { 0x23 }, reply[NTP_BYTES]; /* version 4, client */
    /* the server repeats this number, which only it has seen */
    for (u32 i = 40; i < 48; i++) request[i] = (u8)readReg32(RNG_DATA_REG);
    Ip::Question q = { address, true, NTP_PORT, 64, request, sizeof(request), reply, sizeof(reply), {}, 0, 0, 0 };
    if (!askAndWait(&q)) return outLine("^C");
    bool valid = q.answer == Ip::Answer::Arrived && q.replyLength == NTP_BYTES && (reply[0] & 7) == 4 && reply[1] != 0;
    for (u32 i = 0; valid && i < 8; i++) valid = reply[24 + i] == request[40 + i];
    if (!valid) return fail("ntpdate", "the server did not answer with the time");
    setClock(((u32)reply[40] << 24 | (u32)reply[41] << 16 | (u32)reply[42] << 8 | reply[43]) - NTP_1970);
    char* date[] = { (char*)"date" };
    cmdDate(1, date);
}

/* --------------------------------------------------------- configuration */

/**
 * @brief ifconfig command, and ip addr.
 * @author Érick Radmann
 */
void cmdIfconfig(u32, char*[]) {
    Ip::Status s = Ip::status();
    outLine(s.address != 0 ? "wlan0: up" : "wlan0: down");
    out("    hardware ");
    outHardware(s.hardware);
    outChar('\n');
    if (s.address != 0) {
        outLabelled("    address  ", s.address, "");
        outLabelled(", mask ", s.mask, "");
        outLabelled(", router ", s.router, "\n");
        outLabelled("    names    ", s.nameServer, "\n");
        outField("    lease    ", s.leaseSeconds, " s left");
    }
    out("    received ");
    outU32(s.packetsIn);
    outField(" packets, ", s.bytesIn, " bytes");
    out("    sent     ");
    outU32(s.packetsOut);
    outField(" packets, ", s.bytesOut, " bytes");
}

/**
 * @brief arp command, and ip neigh: machines of the local network that are known.
 * @author Érick Radmann
 */
void cmdArp(u32, char*[]) {
    u32 address;
    u8 hardware[6];
    for (u32 i = 0; Ip::neighbour(i, &address, hardware); i++) {
        if (address == 0) continue;
        outHardware(hardware);
        outLabelled("  ", address, "\n");
    }
}

/**
 * @brief route and ip commands.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdRoute(u32 argc, char* argv[]) {
    if (strEqual(argv[0], "ip")) {
        char kind = argc > 1 ? argv[1][0] : 'a';
        if (kind == 'a' || kind == 'l') return cmdIfconfig(argc, argv);
        if (kind == 'n') return cmdArp(argc, argv);
        if (kind != 'r') return fail("usage", "ip [addr|route|neigh]");
    }
    if (!requireNetwork("route")) return;
    Ip::Status s = Ip::status();
    outLabelled("default via ", s.router, " dev wlan0\n");
    outLabelled("", s.address & s.mask, "/");
    u32 bits = 0;
    for (u32 mask = s.mask; mask != 0; mask <<= 1) bits++;
    outField("", bits, " dev wlan0");
}

/**
 * @brief netstat and ss commands: open ports and connections.
 * @author Érick Radmann
 */
void cmdNetstat(u32, char*[]) {
    outLine("STATE      LOCAL PORT  REMOTE");
    Ip::Status s = Ip::status();
    if (s.address == 0) return;
    outLine("LISTEN     22          (ssh)");
    Ip::Peer peer;
    for (u32 i = 0; Ip::connection(i, &peer); i++) {
        if (!peer.isOpen) continue;
        out("CONNECTED  ");
        outU32(peer.ownPort);
        out(peer.ownPort < 100 ? "          " : "       ");
        outAddress(peer.address);
        outField(":", peer.port, "");
    }
}

/* ----------------------------------------------------------- connections */

#define SILENCE_MS 15000u

static Connection* link; /* of the running command */

/**
 * @brief Connects to a machine, leaving the connection in link.
 * @param cmd command name, used in the error message
 * @param host name or address
 * @param port port
 * @return false on failure (the error was already shown)
 * @author Érick Radmann
 */
static bool connectTo(const char* cmd, const char* host, u32 port) {
    u32 address;
    if (!findHost(cmd, host, &address)) return false;
    u32 start = Scheduler::currentTick();
    while ((link = Ip::dial(address, port)) == nullptr) { /* the previous ones may still be saying goodbye */
        if (!pauseFor(10) || Scheduler::currentTick() - start > SILENCE_MS) {
            fail(cmd, "no free connection, or out of memory");
            return false;
        }
    }
    bool proceed = true;
    while (proceed && Ip::dialState(link) == Ip::Dial::Waiting && Scheduler::currentTick() - start < 2 * SILENCE_MS) proceed = pauseFor(5);
    if (Ip::dialState(link) == Ip::Dial::Open) return true;
    Ip::Dial result = Ip::dialState(link);
    Ip::close(link);
    fail(cmd, !proceed ? "cancelled" : result == Ip::Dial::Refused ? "connection refused" : "the host did not answer");
    return false;
}

/**
 * @brief Waits for a byte of the connection.
 * @param c receives the byte
 * @param problem receives the reason of a failure
 * @return false at the end or on failure
 * @author Érick Radmann
 */
static bool readByte(char* c, const char** problem) {
    u32 start = Scheduler::currentTick();
    while (!Ip::read(link, c)) {
        if (!Ip::isOpen(link)) return false;
        if (interrupted()) *problem = "cancelled";
        else if (Scheduler::currentTick() - start > SILENCE_MS) *problem = "the server stopped answering";
        if (*problem != nullptr) return false;
        Scheduler::sleepTicks(1);
    }
    return true;
}

/**
 * @brief Finds the value of a line of the HTTP header.
 * @param header zero-terminated header
 * @param name name in small letters, with the ':'
 * @return start of the value, or nullptr
 * @author Érick Radmann
 */
static const char* headerValue(const char* header, const char* name) {
    for (const char* line = header; *line != '\0'; line++) {
        if (line != header && line[-1] != '\n') continue;
        u32 n = 0;
        while (name[n] != '\0' && (line[n] == name[n] || (line[n] >= 'A' && line[n] <= 'Z' && line[n] + 32 == name[n]))) n++;
        if (name[n] != '\0') continue;
        line += n;
        while (*line == ' ') line++;
        return line;
    }
    return nullptr;
}

/**
 * @brief Downloads a page to the command output.
 * @param cmd command name, used in the error message
 * @param url address, such as http://host:port/path
 * @return false on failure (the error was already shown)
 * @author Érick Radmann
 */
static bool download(const char* cmd, const char* url) {
    if (contains((const u8*)url, strLength(url) < 8 ? strLength(url) : 8, "https://", true)) {
        fail(cmd, "https is not supported, only http");
        return false;
    }
    if (contains((const u8*)url, strLength(url) < 7 ? strLength(url) : 7, "http://", true)) url += 7;
    char host[128], number[8] = "80";
    u32 n = 0, digits = 0, port;
    while (*url != '\0' && *url != '/' && *url != ':' && n < sizeof(host) - 1) host[n++] = *url++;
    host[n] = '\0';
    if (*url == ':') {
        for (url++; *url != '\0' && *url != '/' && digits < sizeof(number) - 1; digits++) number[digits] = *url++;
        number[digits] = '\0';
    }
    if (n == 0 || (*url != '\0' && *url != '/') || !parseU32(number, &port) || port == 0 || port > 65535) {
        fail(cmd, "invalid address (http://host:port/path)");
        return false;
    }
    if (!connectTo(cmd, host, port)) return false;
    static char header[2048]; /* first the request, which must leave in one piece, and then the answer */
    /* with 1.0 the server closes the connection at the end, and does not split the page */
    const char* const parts[] = {
        "GET ", *url == '/' ? url : "/",
        " HTTP/1.0\r\nHost: ", host, port != 80 ? ":" : "", port != 80 ? number : "",
        "\r\nAccept: */*\r\nConnection: close\r\n\r\n" };
    u32 size = 0;
    for (const char* part : parts) {
        for (; *part != '\0' && size < sizeof(header); part++) header[size++] = *part;
    }
    Ip::write(link, (const u8*)header, size);

    const char* problem = nullptr;
    char c = '\0';
    u32 length = 0, lineBreaks = 0;
    while (lineBreaks < 2 && readByte(&c, &problem)) { /* an empty line ends the header */
        if (c == '\r') continue;
        lineBreaks = c == '\n' ? lineBreaks + 1 : 0;
        if (length < sizeof(header) - 1) header[length++] = c;
    }
    header[length] = '\0';
    u32 received = 0, expected = 0;
    bool hasLength = false;
    const char* value = headerValue(header, "content-length:");
    if (value != nullptr) {
        for (; *value >= '0' && *value <= '9' && expected < 100000000; value++) expected = expected * 10 + (u32)(*value - '0');
        hasLength = true;
    }
    if (problem == nullptr && (lineBreaks < 2 || !contains((const u8*)header, 5, "HTTP/"))) problem = "this is not a web server";
    const char* status = header;
    while (*status != '\0' && *status != ' ') status++;
    if (problem == nullptr && status[1] != '2') { /* shows the reason, such as "404 Not Found" */
        for (char* p = header; *p != '\0'; p++) {
            if (*p == '\n') *p = '\0';
        }
        fail(cmd, *status != '\0' ? status + 1 : header);
        for (u32 i = 0; i < length; i++) {
            const char* target = i == 0 || header[i - 1] == '\0' ? headerValue(header + i, "location:") : nullptr;
            if (target != nullptr) fail("the page moved to", target);
        }
        Ip::close(link);
        return false;
    }
    while (problem == nullptr && (!hasLength || received < expected) && readByte(&c, &problem)) {
        outChar(c);
        received++;
        if (capture == nullptr && received % 512 == 0) terminal.flush();
        if (capture != nullptr && capture->outOfMemory) problem = "out of memory: the page does not fit in RAM";
    }
    if (capture == nullptr && received > 0 && c != '\n') outChar('\n'); /* the prompt needs its own line */
    Ip::close(link);
    if (problem == nullptr && hasLength && received < expected) problem = "the connection ended before the end of the page";
    if (problem != nullptr) fail(cmd, problem);
    return problem == nullptr;
}

/**
 * @brief wget and curl commands: download a page to a file, or to the output.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdWget(u32 argc, char* argv[]) {
    bool isOption = argc == 4 && (strEqual(argv[1], "-O") || strEqual(argv[1], "-o"));
    if (argc != 2 && !isOption) return fail("usage", "wget [-O file] <http://host/path>, or curl [-o file] <http://host/path>");
    const char* url = argv[argc - 1];
    if (argv[0][0] == 'c' && !isOption) {
        download("curl", url);
        return;
    }
    const char* name = "index.html"; /* or the last part of the path */
    u32 slashes = 0;
    bool hasScheme = contains((const u8*)url, strLength(url), "://");
    for (const char* p = url; *p != '\0'; p++) {
        if (*p == '/' && ++slashes > (hasScheme ? 2u : 0u) && p[1] != '\0') name = p + 1;
    }
    if (isOption) name = argv[2];

    Capture page = {};
    Capture* previous = capture;
    capture = &page;
    bool ok = download(argv[0], url);
    capture = previous;
    u32 length = page.length;
    if (ok && saveCapture(argv[0], name, &page, false)) {
        out(name);
        outField(": ", length, " bytes saved");
    }
    kernelHeapFree(page.data);
}

/**
 * @brief nc command: sends what is typed, or the pipe, and shows what arrives.
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdNc(u32, char* argv[]) {
    u32 port;
    if (!parseU32(argv[2], &port) || port == 0 || port > 65535) return fail("nc", "invalid port");
    if (!connectTo("nc", argv[1], port)) return;
    if (hasPipe) Ip::write(link, pipeData, pipeLength);
    else fail("connected", "Ctrl+C leaves");
    commandFailed = false;
    u32 heard = Scheduler::currentTick();
    while (Ip::isOpen(link) && terminal.isOpen()) {
        char c;
        bool isIdle = true;
        while (Ip::read(link, &c)) {
            outChar(c);
            isIdle = false;
        }
        if (!isIdle) heard = Scheduler::currentTick();
        if (terminal.get(&c)) {
            isIdle = false;
            if (c == CTRL_C || c == CTRL_D) break;
            if (!hasPipe) {
                if (c == '\r') c = '\n';
                Ip::write(link, (const u8*)&c, 1);
                if (capture == nullptr) outChar(c);
            }
        }
        if (hasPipe && Scheduler::currentTick() - heard > 3000) break; /* everything was answered */
        if (isIdle) {
            terminal.flush();
            Scheduler::sleepTicks(1);
        }
    }
    Ip::close(link);
}

/* ------------------------------------------------------------- bluetooth */

#define BLUETOOTH_SCAN_MS 10000u

/**
 * @brief Writes a Bluetooth address.
 * @param address 6 bytes
 * @author Érick Radmann
 */
static void outBluetoothAddress(const u8 address[6]) {
    for (u32 i = 0; i < 6; i++) {
        if (i > 0) outChar(':');
        outHex(address[i], 2);
    }
}

/**
 * @brief Shows the state of the Bluetooth.
 * @author Érick Radmann
 */
static void bluetoothStatus() {
    Bluetooth::Status s = Bluetooth::status();
    if (!s.on) return outLine("off");
    outLine(s.open ? "in use by an SSH session" : s.connected ? "connected" : "on, waiting for a connection");
    out("address  ");
    outBluetoothAddress(s.address);
    outChar('\n');
    if (!s.connected) return;
    out("peer     ");
    outBluetoothAddress(s.peer);
    out("\nexchange every ");
    outU32(s.intervalUs / 1000);
    out(" ms, up to ");
    outU32(s.packetMax);
    out(" bytes in a packet\ntraffic  ");
    outU32(s.sent);
    out(" bytes sent, ");
    outU32(s.received);
    outLine(" received");
}

/**
 * @brief bluetooth command: turns it on or off, shows its state and lists the devices around.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdBluetooth(u32 argc, char* argv[]) {
    if (argc == 2 && strEqual(argv[1], "status")) return bluetoothStatus();
    if (!requireRoot("bluetooth")) return;
    const char* problem = nullptr;
    if (argc == 2 && strEqual(argv[1], "on")) {
        if (Bluetooth::status().on) return outLine("already on");
        if (overNetwork) return fail("bluetooth", "it turns the Wi-Fi off, and this session depends on it; use the serial console");
        VfsNode* file = Vfs::resolvePath(Vfs::getRoot(), "/etc/hostname");
        char name[30] = "morley";
        for (u32 i = 0; file != nullptr && i < file->dataSize && i + 1 < sizeof(name); i++) {
            u8 c = file->dataBuffer[i];
            name[i] = c > ' ' ? (char)c : '\0';
            name[i + 1] = '\0';
            if (c <= ' ') break;
        }
        problem = Bluetooth::start(name);
        if (problem != nullptr) return fail("bluetooth", problem);
        out("Bluetooth on, Wi-Fi off. The board is announced as ");
        outLine(name);
        return;
    }
    if (argc == 2 && strEqual(argv[1], "off")) {
        if (overBluetooth) return fail("bluetooth", "this session depends on it; use the serial console");
        return Bluetooth::stop();
    }
    if (argc != 2 || !strEqual(argv[1], "scan")) return fail("bluetooth", "usage: bluetooth on | off | status | scan");
    if (!Bluetooth::status().on) return fail("bluetooth", "it is off; run bluetooth on first");
    static Bluetooth::Device devices[24];
    u32 count = 0;
    problem = Bluetooth::scan(devices, sizeof(devices) / sizeof(devices[0]), &count, BLUETOOTH_SCAN_MS, pauseFor);
    if (problem != nullptr) return fail("bluetooth", problem);
    outLine("SIGNAL    ADDRESS            KIND    NAME");
    for (u32 i = 0; i < count; i++) {
        const Bluetooth::Device& d = devices[i];
        out(d.rssi > 0 ? " " : "-");
        outU32((u32)(d.rssi > 0 ? d.rssi : -d.rssi));
        out(d.rssi > -10 ? "   dBm  " : d.rssi > -100 ? "  dBm  " : " dBm  ");
        outBluetoothAddress(d.address);
        out(d.randomAddress ? "  random  " : "  fixed   ");
        outLine(d.name[0] != '\0' ? d.name : "-");
    }
}
