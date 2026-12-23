/**
 * @file station.cpp
 * @brief Wi-Fi client implementation (API documented in station.h).
 * @author Érick Radmann
 */

#include "station.h"
#include "ip.h"
#include "kernelLog.h"
#include "random.h"
#include "scheduler.h"
#include "wifi.h"
#include "wpa.h"

#define FRAME_DATA            0x08
#define FRAME_NULL            0x48
#define FRAME_QOS_BIT         0x80
#define FRAME_NO_DATA_BIT     0x40
#define FRAME_AUTHENTICATION  0xB0
#define FRAME_JOIN_REQUEST    0x00
#define FRAME_JOIN_RESPONSE   0x10
#define FRAME_DISCONNECTED    0xC0 /* deauthentication */
#define FRAME_LEFT            0xA0 /* disassociation */

/* second byte of a frame */
#define FLAG_TO_NETWORK    0x01
#define FLAG_FROM_NETWORK  0x02
#define FLAG_MORE_PARTS    0x04
#define FLAG_ENCRYPTED     0x40
#define FLAG_HT_CONTROL    0x80
#define FLAGS_AUTHENTICATED 0x47 /* bits covered by the packet MAC (IEEE 802.11, 12.5.3.3.3) */

#define HEADER_BYTES       24u
#define ENCRYPTION_HEADER_BYTES 8u
#define SNAP_BYTES         8u
#define CCMP_KEY_PRESENT   0x20
#define TYPE_EAPOL         0x888Eu

#define CHANNELS           13u
#define LISTEN_MS          250u
#define ANSWER_MS          300u
#define ATTEMPTS           4u
#define HANDSHAKE_MS       4000u
#define SILENCE_MS         6000u /* access points announce themselves about 10 times per second */
#define KEEPALIVE_MS       20000u
#define RETRY_FIRST_MS     1000u
#define RETRY_LAST_MS      60000u
#define SUSPEND_MS         5000u

/**
 * @brief Network to join.
 * @author Érick Radmann
 */
struct Target {
    char name[33];
    u8 key[32];
    bool secured;
    bool persistent;
    bool active;
};

/**
 * @brief Answer of the access point to a request.
 * @author Érick Radmann
 */
enum class Answer { None, Accepted, Refused };

/* written by the shell; the network thread copies it when the version changes. That thread has a higher
   priority on the same core, so the shell never runs in the middle of the copy */
static Target wanted;
static volatile u32 wantedVersion;
static bool threadCreated;

static Target target;
static volatile Station::State currentState = Station::State::Off;
static const char* volatile lastProblem;
static volatile s8 lastSignal;

static u8 self[6];
static u8 bssid[6];
static u32 channel;                  /* 0 = access point not found yet */
static u8 rsn[RSN_ELEMENT_MAX];
static s8 bestSignal;
static const char* searchProblem;
static Answer authentication, association;
static const char* lost;             /* reason the access point ended the connection */
static bool authorized;              /* data may flow */
static u32 lastHeard;
static Wpa wpa;
static ATTR_ALIGN(4) u8 frame[HEADER_BYTES + ENCRYPTION_HEADER_BYTES + SNAP_BYTES + Station::PACKET_MAX + CCMP_MAC_SIZE + 4];

static const u8 snap[6] = { 0xAA, 0xAA, 0x03, 0, 0, 0 };

/**
 * @brief Copies bytes.
 * @param to destination
 * @param from source
 * @param length number of bytes
 * @author Érick Radmann
 */
static void copy(u8* to, const u8* from, u32 length) {
    for (u32 i = 0; i < length; i++) to[i] = from[i];
}

/**
 * @brief Compares bytes.
 * @param a bytes
 * @param b bytes
 * @param length number of bytes
 * @return true if they are equal
 * @author Érick Radmann
 */
static bool same(const u8* a, const u8* b, u32 length) {
    for (u32 i = 0; i < length; i++) {
        if (a[i] != b[i]) return false;
    }
    return true;
}

/* ----------------------------------------------------------------- frames */

/**
 * @brief Writes the header of a frame to the access point.
 * @param type first byte of the frame
 * @param flags second byte
 * @param destination third address
 * @author Érick Radmann
 */
static void startFrame(u8 type, u8 flags, const u8* destination) {
    frame[0] = type;
    frame[1] = flags;
    frame[2] = 60; /* microseconds reserved for the acknowledgement */
    frame[3] = 0;
    copy(frame + 4, bssid, 6);
    copy(frame + 10, self, 6);
    copy(frame + 16, destination, 6);
    frame[22] = frame[23] = 0;
}

/**
 * @brief Builds the data that the packet MAC covers besides the contents, and the nonce.
 * @param f frame
 * @param packetNumber number of the packet
 * @param nonce receives 13 bytes
 * @param covered receives up to 24 bytes
 * @return bytes in covered
 * @author Érick Radmann
 */
static u32 describePacket(const u8* f, u64 packetNumber, u8 nonce[13], u8 covered[24]) {
    bool qos = (f[0] & FRAME_QOS_BIT) != 0;
    nonce[0] = qos ? f[24] & 0x0F : 0;
    copy(nonce + 1, f + 10, 6);
    for (u32 i = 0; i < 6; i++) nonce[7 + i] = (u8)(packetNumber >> (40 - 8 * i));
    covered[0] = f[0] & 0x8F;
    covered[1] = f[1] & FLAGS_AUTHENTICATED;
    copy(covered + 2, f + 4, 18);
    covered[20] = f[22] & 0x0F;
    covered[21] = 0;
    if (!qos) return 22;
    covered[22] = f[24] & 0x0F;
    covered[23] = 0;
    return 24;
}

/**
 * @brief Sends a data frame.
 * @param destination final receiver
 * @param type Ethernet type
 * @param data packet
 * @param length packet bytes
 * @param encrypted true to protect it with the pairwise key
 * @return false if the access point did not acknowledge it
 * @author Érick Radmann
 */
static bool sendData(const u8* destination, u32 type, const u8* data, u32 length, bool encrypted) {
    startFrame(FRAME_DATA, FLAG_TO_NETWORK | (encrypted ? FLAG_ENCRYPTED : 0), destination);
    u8* p = frame + HEADER_BYTES + (encrypted ? ENCRYPTION_HEADER_BYTES : 0);
    copy(p, snap, 6);
    p[6] = (u8)(type >> 8);
    p[7] = (u8)type;
    copy(p + SNAP_BYTES, data, length);
    u32 total = (u32)(p - frame) + SNAP_BYTES + length;
    if (encrypted) {
        u64 number = ++wpa.sent;
        u8* header = frame + HEADER_BYTES;
        header[0] = (u8)number;
        header[1] = (u8)(number >> 8);
        header[2] = 0;
        header[3] = CCMP_KEY_PRESENT;
        for (u32 i = 0; i < 4; i++) header[4 + i] = (u8)(number >> (16 + 8 * i));
        u8 nonce[13], covered[24];
        u32 coveredLength = describePacket(frame, number, nonce, covered);
        wpa.pairwise.cipher.seal(nonce, covered, coveredLength, p, SNAP_BYTES + length);
        total += CCMP_MAC_SIZE;
    }
    return Wifi::transmit(frame, total);
}

bool Station::send(const u8 destination[6], u32 type, const u8* data, u32 length) {
    return authorized && length <= PACKET_MAX && sendData(destination, type, data, length, target.secured);
}

/**
 * @brief Decrypts a frame in place.
 * @param f frame
 * @param header bytes before the encryption header
 * @param length bytes after header; receives the size of the decrypted contents
 * @return false if the frame is forged, repeated or for an unknown key
 * @author Érick Radmann
 */
static bool decrypt(u8* f, u32 header, u32* length) {
    u8* p = f + header;
    if (*length < ENCRYPTION_HEADER_BYTES + CCMP_MAC_SIZE || (p[3] & CCMP_KEY_PRESENT) == 0) return false;
    bool isGroup = (f[4] & 1) != 0, isTkip = isGroup && wpa.groupIsTkip;
    u64 number = 0;
    for (u32 i = 0; i < 4; i++) number = number << 8 | p[7 - i];
    number = number << 16 | (isTkip ? (u32)p[0] << 8 | p[2] : (u32)p[1] << 8 | p[0]);
    Wpa::Key& key = isGroup ? wpa.group[p[3] >> 6] : wpa.pairwise;
    if (!key.valid || number <= key.received) return false;
    if (isTkip) {
        if (*length < ENCRYPTION_HEADER_BYTES + TKIP_TRAILER_SIZE) return false;
        *length -= ENCRYPTION_HEADER_BYTES + TKIP_TRAILER_SIZE;
        if (!tkipOpen(key.secret, number, f + 10, f + 4, f + 16, p + ENCRYPTION_HEADER_BYTES, *length)) return false;
        key.received = number;
        return true;
    }
    u8 nonce[13], covered[24];
    u32 coveredLength = describePacket(f, number, nonce, covered);
    *length -= ENCRYPTION_HEADER_BYTES + CCMP_MAC_SIZE;
    if (!key.cipher.open(nonce, covered, coveredLength, p + ENCRYPTION_HEADER_BYTES, *length)) return false;
    key.received = number;
    return true;
}

/**
 * @brief Handles a data frame from the access point.
 * @param f frame; untrusted
 * @param length frame bytes
 * @author Érick Radmann
 */
static void handleData(u8* f, u32 length) {
    if ((f[0] & FRAME_NO_DATA_BIT) != 0 || (f[1] & (FLAG_TO_NETWORK | FLAG_FROM_NETWORK)) != FLAG_FROM_NETWORK) return;
    /* SECURITY: frames in parts or with several packets are refused; accepting them safely takes more code (FragAttacks) */
    if ((f[1] & FLAG_MORE_PARTS) != 0 || (f[22] & 0x0F) != 0) return;
    u32 header = HEADER_BYTES;
    if ((f[0] & FRAME_QOS_BIT) != 0) {
        header += 2;
        if (length < header || (f[24] & 0x80) != 0 || (f[1] & FLAG_HT_CONTROL) != 0) return;
    }
    bool encrypted = (f[1] & FLAG_ENCRYPTED) != 0;
    u8* p = f + header;
    length -= header;
    if (encrypted) {
        if (!decrypt(f, header, &length)) return;
        p += ENCRYPTION_HEADER_BYTES;
    }
    if (length < SNAP_BYTES || !same(p, snap, 6)) return;
    u32 type = (u32)p[6] << 8 | p[7];
    p += SNAP_BYTES;
    length -= SNAP_BYTES;

    if (type == TYPE_EAPOL) {
        if (!target.secured || association != Answer::Accepted || (f[4] & 1) != 0) return;
        u8 reply[Wpa::REPLY_MAX];
        u32 replyLength = wpa.handle(p, length, encrypted, reply);
        if (replyLength == 0) return;
        sendData(bssid, TYPE_EAPOL, reply, replyLength, encrypted);
        wpa.installPairwise();
        if (wpa.pairwise.valid) authorized = true;
        return;
    }
    if (!authorized || encrypted != target.secured) return;
    if (same(f + 16, self, 6)) return; /* own broadcast, repeated by the access point */
    Ip::receive(f + 16, type, p, length);
}

/**
 * @brief Handles a frame received while joining or joined.
 * @param f frame; untrusted
 * @param length frame bytes
 * @param rssi signal
 * @author Érick Radmann
 */
static void handleFrame(u8* f, u32 length, s8 rssi) {
    if (length < HEADER_BYTES || !same(f + 10, bssid, 6)) return;
    if ((f[4] & 1) == 0 && !same(f + 4, self, 6)) return;
    lastHeard = Scheduler::currentTick();
    lastSignal = rssi;
    const u8* body = f + HEADER_BYTES;
    u32 bodyLength = length - HEADER_BYTES;
    if ((f[0] & 0x0F) == FRAME_DATA) {
        handleData(f, length);
    } else if (f[0] == FRAME_AUTHENTICATION && bodyLength >= 6) {
        if (body[0] == 0 && body[1] == 0 && body[2] == 2) authentication = (body[4] | body[5]) == 0 ? Answer::Accepted : Answer::Refused;
    } else if (f[0] == FRAME_JOIN_RESPONSE && bodyLength >= 6) {
        if (authentication == Answer::Accepted) association = (body[2] | body[3]) == 0 ? Answer::Accepted : Answer::Refused;
    } else if (f[0] == FRAME_DISCONNECTED || f[0] == FRAME_LEFT) {
        lost = "the access point ended the connection";
    }
}

/**
 * @brief Looks for the wanted network in a frame.
 * @param f frame; untrusted
 * @param length frame bytes
 * @param rssi signal
 * @author Érick Radmann
 */
static void handleBeacon(u8* f, u32 length, s8 rssi) {
    Wifi::Network n;
    if (!Wifi::parseBeacon(f, length, &n)) return;
    u32 i = 0;
    while (n.name[i] != '\0' && n.name[i] == target.name[i]) i++;
    if (n.name[i] != target.name[i]) return;

    const char* reason = nullptr;
    if (!target.secured) reason = n.secured ? "the network needs a password" : nullptr;
    /* SECURITY: never fall back to an open network with the same name */
    else if (!n.secured) reason = "the network is open: join it without a password";
    else reason = n.rsn == nullptr ? "the network uses old security (WEP or WPA)" : Wpa::unsupported(n.rsn);
    if (reason != nullptr) {
        searchProblem = reason;
        return;
    }
    if (channel != 0 && rssi <= bestSignal) return;
    channel = n.channel;
    bestSignal = rssi;
    copy(bssid, n.bssid, 6);
    if (n.rsn != nullptr) copy(rsn, n.rsn, n.rsn[1] + 2u);
}

/* -------------------------------------------------------------- connection */

static u32 version; /* request being served */

/**
 * @brief Receives frames for some time.
 * @param milliseconds time limit
 * @param handler receives the frames
 * @param finished tells when to stop earlier, or nullptr
 * @return false if the user asked for something else meanwhile
 * @author Érick Radmann
 */
static bool listen(u32 milliseconds, Wifi::FrameFn handler, bool (*finished)()) {
    u32 start = Scheduler::currentTick();
    while (Scheduler::currentTick() - start < milliseconds && (finished == nullptr || !finished())) {
        if (version != wantedVersion) return false;
        while (Wifi::receive(handler)) {}
        Wifi::wait(5);
    }
    return true;
}

/**
 * @brief Finds the access point with the strongest signal.
 * @return nullptr, or the reason it failed
 * @author Érick Radmann
 */
static const char* search() {
    channel = 0;
    searchProblem = "network not found";
    Wifi::listenTo(nullptr);
    for (u32 c = 1; c <= CHANNELS; c++) {
        Wifi::tune(c);
        if (!listen(LISTEN_MS, handleBeacon, nullptr)) return "cancelled";
    }
    return channel != 0 ? nullptr : searchProblem;
}

/**
 * @brief Sends a request until it is answered.
 * @param length bytes of the request, already in frame
 * @param answer changed by handleFrame
 * @param finished tells whether answer arrived
 * @param refused text for a refusal
 * @return nullptr if it was accepted, or the reason it failed
 * @author Érick Radmann
 */
static const char* request(u32 length, const Answer* answer, bool (*finished)(), const char* refused) {
    for (u32 attempt = 0; attempt < ATTEMPTS && !finished(); attempt++) {
        frame[1] = 0;
        Wifi::transmit(frame, length);
        if (!listen(ANSWER_MS, handleFrame, finished)) return "cancelled";
    }
    if (*answer == Answer::None) return "the access point does not answer";
    return *answer == Answer::Accepted ? nullptr : refused;
}

/**
 * @brief Joins the network.
 * @return nullptr, or the reason it failed
 * @author Érick Radmann
 */
static const char* connect() {
    const char* reason = Wifi::start();
    if (reason != nullptr) return reason;
    Wifi::ownAddress(self);
    reason = search();
    if (reason != nullptr) return reason;

    authentication = association = Answer::None;
    authorized = false;
    lost = nullptr;
    if (target.secured) {
        u8 nonce[32];
        Random::noise(nonce);
        wpa.begin(target.key, bssid, self, rsn, nonce);
    }
    Wifi::listenTo(bssid);
    Wifi::tune(channel);

    startFrame(FRAME_AUTHENTICATION, 0, bssid);
    static const u8 openSystem[6] = { 0, 0, 1, 0, 0, 0 };
    copy(frame + HEADER_BYTES, openSystem, 6);
    reason = request(HEADER_BYTES + 6, &authentication, [] { return authentication != Answer::None; },
                     "the access point refused this device");
    if (reason != nullptr) return reason;

    startFrame(FRAME_JOIN_REQUEST, 0, bssid);
    u8* p = frame + HEADER_BYTES;
    *p++ = target.secured ? 0x31 : 0x21; /* client of a network, short preamble, encryption */
    *p++ = 0x04;                         /* short slots */
    *p++ = 10;                           /* listen interval */
    *p++ = 0;
    u32 nameLength = 0;
    while (target.name[nameLength] != '\0') nameLength++;
    *p++ = 0;
    *p++ = (u8)nameLength;
    copy(p, (const u8*)target.name, nameLength);
    p += nameLength;
    /* rates in units of 500 kbit/s: 1, 2, 5.5, 11, 6, 9, 12, 18 and 24, 36, 48, 54 */
    static const u8 rates[] = { 1, 8, 0x82, 0x84, 0x8B, 0x96, 12, 18, 24, 36, 50, 4, 48, 72, 96, 108 };
    copy(p, rates, sizeof(rates));
    p += sizeof(rates);
    if (target.secured) {
        copy(p, wpa.ownElement, sizeof(wpa.ownElement));
        p += sizeof(wpa.ownElement);
    }
    reason = request((u32)(p - frame), &association, [] { return association != Answer::None || lost != nullptr; },
                     "the access point refused the connection");
    if (reason != nullptr) return reason;

    if (!target.secured) authorized = true;
    if (!listen(HANDSHAKE_MS, handleFrame, [] { return authorized || lost != nullptr; })) return "cancelled";
    if (authorized) return nullptr;
    return wpa.started() ? "wrong password" : "the access point did not start the key exchange";
}

/**
 * @brief Keeps the connection working until it ends.
 * @return reason it ended
 * @author Érick Radmann
 */
static const char* stay() {
    u32 lastSent = Scheduler::currentTick();
    lastHeard = lastSent;
    while (version == wantedVersion) {
        while (Wifi::receive(handleFrame)) {}
        if (lost != nullptr) return lost;
        Ip::poll();
        u32 now = Scheduler::currentTick();
        if (now - lastHeard > SILENCE_MS) return "the signal was lost";
        if (now - lastSent > KEEPALIVE_MS) {
            lastSent = now;
            startFrame(FRAME_NULL, FLAG_TO_NETWORK, bssid);
            Wifi::transmit(frame, HEADER_BYTES);
        }
        Wifi::wait(1);
    }
    return "disconnected";
}

/**
 * @brief Tells the access point that this client is leaving.
 * @author Érick Radmann
 */
static void sayGoodbye() {
    startFrame(FRAME_DISCONNECTED, 0, bssid);
    frame[HEADER_BYTES] = 3; /* leaving the network */
    frame[HEADER_BYTES + 1] = 0;
    Wifi::transmit(frame, HEADER_BYTES + 2);
}

/**
 * @brief Network thread: serves the requests of join and leave.
 * @author Érick Radmann
 */
static void run(void*) {
    for (;;) {
        version = wantedVersion;
        target = wanted;
        lastProblem = nullptr;
        bool persistent = target.persistent;
        u32 wait = RETRY_FIRST_MS;
        while (target.active && version == wantedVersion) {
            currentState = Station::State::Joining;
            const char* reason = connect();
            if (version != wantedVersion) break;
            if (reason == nullptr) {
                KernelLog::Line("wifi") << "joined " << target.name << ", channel " << channel;
                persistent = true;
                wait = RETRY_FIRST_MS;
                lastProblem = nullptr;
                currentState = Station::State::Joined;
                Ip::linkUp(self);
                reason = stay();
                Ip::linkDown(version == wantedVersion);
                if (lost == nullptr) sayGoodbye();
                authorized = false;
                if (version != wantedVersion) break;
            }
            if (reason != lastProblem) KernelLog::Line("wifi", KernelLog::Level::Warning) << target.name << ": " << reason;
            lastProblem = reason;
            if (!persistent) break;
            currentState = Station::State::Waiting;
            for (u32 slept = 0; slept < wait && version == wantedVersion; slept += 10) Scheduler::sleepTicks(10);
            wait = wait * 2 < RETRY_LAST_MS ? wait * 2 : RETRY_LAST_MS;
        }
        if (version != wantedVersion) continue;
        currentState = target.active ? Station::State::Failed : Station::State::Off;
        while (version == wantedVersion) Scheduler::sleepTicks(10);
    }
}

const char* Station::join(const char* name, const u8* key, bool persistent) {
    u32 length = 0;
    while (name[length] != '\0') length++;
    if (length == 0 || length > 32) return "the network name must have 1 to 32 characters";
    if (!Ip::prepare()) return "out of memory";
    Target next = {};
    copy((u8*)next.name, (const u8*)name, length);
    if (key != nullptr) copy(next.key, key, 32);
    next.secured = key != nullptr;
    next.persistent = persistent;
    next.active = true;
    wanted = next;
    currentState = State::Joining; /* the radio is busy from now on */
    wantedVersion = wantedVersion + 1;
    if (!threadCreated) threadCreated = Scheduler::createThread("net", run, nullptr, 15, 6144, CORE_PRO, true) > 0;
    if (threadCreated) return nullptr;
    currentState = State::Off;
    return "out of memory";
}

void Station::leave() {
    if (!threadCreated) return;
    wanted.active = false;
    wantedVersion = wantedVersion + 1;
}

static bool isSuspended;

bool Station::suspend() {
    isSuspended = threadCreated && wanted.active;
    leave();
    for (u32 waited = 0; waited < SUSPEND_MS; waited++) {
        if (!threadCreated || (version == wantedVersion && currentState == State::Off)) {
            Ip::release();
            return true;
        }
        Scheduler::sleepTicks(1);
    }
    resume();
    return false;
}

void Station::resume() {
    if (!isSuspended) return;
    isSuspended = false;
    if (wanted.active) return; /* another network was asked for meanwhile */
    wanted.active = true;
    currentState = State::Joining;
    wantedVersion = wantedVersion + 1;
}

void Station::wake() { Wifi::wake(); }
Station::State Station::state() { return currentState; }
const char* Station::problem() { return lastProblem; }
const char* Station::networkName() { return wanted.name; }
s8 Station::signal() { return lastSignal; }
