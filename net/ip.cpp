/**
 * @file ip.cpp
 * @brief IPv4 stack implementation (API documented in ip.h).
 * @author Érick Radmann
 */

#include "ip.h"
#include "kernelHeap.h"
#include "kernelLog.h"
#include "random.h"
#include "scheduler.h"
#include "station.h"

#define TYPE_IPV4 0x0800u
#define TYPE_ARP  0x0806u

#define PROTOCOL_ICMP 1u
#define PROTOCOL_TCP  6u
#define PROTOCOL_UDP  17u

#define IP_HEADER   20u
#define UDP_HEADER  8u
#define TCP_HEADER  20u
#define BROADCAST   0xFFFFFFFFu

static const u8 everyone[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static u8 self[6];
static bool linked;
static volatile u32 ownAddress;      /* 0 until the network gives one */
static u32 lastAddress;              /* the one before, which an open connection may still be using */
static u8 packet[Station::PACKET_MAX]; /* packet being built */
static u32 packetId;

/**
 * @brief Reads a big-endian 16-bit number.
 * @param p first byte
 * @return value
 * @author Érick Radmann
 */
static u32 read16(const u8* p) { return (u32)p[0] << 8 | p[1]; }

/**
 * @brief Reads a big-endian 32-bit number.
 * @param p first byte
 * @return value
 * @author Érick Radmann
 */
static u32 read32(const u8* p) { return read16(p) << 16 | read16(p + 2); }

/**
 * @brief Stores a big-endian 16-bit number.
 * @param p first byte
 * @param value value
 * @author Érick Radmann
 */
static void write16(u8* p, u32 value) {
    p[0] = (u8)(value >> 8);
    p[1] = (u8)value;
}

/**
 * @brief Stores a big-endian 32-bit number.
 * @param p first byte
 * @param value value
 * @author Érick Radmann
 */
static void write32(u8* p, u32 value) {
    write16(p, value >> 16);
    write16(p + 2, value);
}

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
 * @brief Internet checksum (RFC 1071).
 * @param data bytes
 * @param length number of bytes
 * @param sum sum of data that comes before
 * @return checksum, or 0 for data that already includes a correct one
 * @author Érick Radmann
 */
static u32 checksum(const u8* data, u32 length, u32 sum) {
    for (u32 i = 0; i + 1 < length; i += 2) sum += read16(data + i);
    if (length % 2 != 0) sum += (u32)data[length - 1] << 8;
    while (sum >> 16 != 0) sum = (sum & 0xFFFF) + (sum >> 16);
    return ~sum & 0xFFFF;
}

/**
 * @brief Part of the TCP checksum that covers the addresses.
 * @param a one address
 * @param b the other address
 * @param length TCP header and data bytes
 * @return sum to start checksum with
 * @author Érick Radmann
 */
static u32 addressSum(u32 a, u32 b, u32 length) {
    return (a >> 16) + (a & 0xFFFF) + (b >> 16) + (b & 0xFFFF) + PROTOCOL_TCP + length;
}

/**
 * @brief Adds the IP header to the contents already in packet, and sends it.
 * @param hardware hardware address of the receiver
 * @param destination address
 * @param protocol protocol of the contents
 * @param length content bytes
 * @author Érick Radmann
 */
static void sendPacket(const u8* hardware, u32 destination, u32 protocol, u32 length) {
    packet[0] = 0x45;
    packet[1] = 0;
    write16(packet + 2, IP_HEADER + length);
    write16(packet + 4, ++packetId);
    write16(packet + 6, 0x4000); /* do not split */
    packet[8] = 64;
    packet[9] = (u8)protocol;
    write16(packet + 10, 0);
    write32(packet + 12, ownAddress);
    write32(packet + 16, destination);
    write16(packet + 10, checksum(packet, IP_HEADER, 0));
    Station::send(hardware, TYPE_IPV4, packet, IP_HEADER + length);
}

/* -------------------------------------------------------------------- TCP */

#define BUFFER_SIZE   4096u /* power of two */
#define FLAG_FIN      0x01u
#define FLAG_SYN      0x02u
#define FLAG_RST      0x04u
#define FLAG_PSH      0x08u
#define FLAG_ACK      0x10u
#define OPTION_SEGMENT_SIZE 2u
#define DEFAULT_SEGMENT 536u
#define OWN_SEGMENT   1400u
#define FIRST_WAIT_MS 300u
#define LAST_WAIT_MS  4000u
#define RETRIES       10u /* about 30 s, enough for the radio to join again */
#define SYN_RETRIES   4u
#define SYN_KEEP_MS   1000u
#define REQUEST_KEEP_MS 3000u /* a client asks again before this */
#define CLOSE_LIMIT_MS 10000u
#define WRITE_LIMIT_MS 45000u /* without a network, nothing else ends the wait */

/**
 * @brief State of the connection; Received = the client asked to connect and was answered.
 * @author Érick Radmann
 */
enum class Tcp : u32 { Closed, Received, Open };

static volatile Tcp state;
static volatile bool taken;          /* the serving thread is using the connection */
static volatile bool closing;        /* the serving thread has finished */
static volatile bool peerFinished;   /* the client will not send anything else */
static u8 peerHardware[6];
static u32 peerAddress, peerPort;

/* the two buffers are circular; each count is changed by only one thread */
static u8* inData;
static volatile u32 inWritten, inRead;
static u8* outData;
static volatile u32 outWritten, outAcknowledged;

static u32 firstNumber;              /* number of the first byte sent */
static u32 oldest;                   /* first number not acknowledged */
static u32 next;                     /* next number to send */
static u32 highest;                  /* first number never sent */
static u32 peerWindow, segmentSize;
static u32 expected;                 /* next number from the client */
static u32 offeredWindow;
static bool answerDue;
static u32 timer, wait, retries, repeated;
static u32 opened, closed;           /* ticks */

/* last request that arrived while the port was busy, answered when it is free */
static bool requestWaits;
static u8 requestHardware[6];
static u32 requestAddress, requestTick;
static u8 request[60];               /* the largest TCP header */

/**
 * @brief Compares sequence numbers, which wrap around.
 * @param a number
 * @param b number
 * @return true if a comes before b
 * @author Érick Radmann
 */
static bool before(u32 a, u32 b) { return (s32)(a - b) < 0; }

/**
 * @brief Makes the bytes written before visible before a count changes.
 * @author Érick Radmann
 */
static inline void publish() { __asm__ volatile("" ::: "memory"); }

/**
 * @brief Room to receive.
 * @return bytes
 * @author Érick Radmann
 */
static u32 room() { return closing ? BUFFER_SIZE : BUFFER_SIZE - (inWritten - inRead); }

/**
 * @brief Finishes the TCP segment whose data is already in packet, and sends it.
 * @param hardware hardware address of the receiver
 * @param address receiver
 * @param ports own port in the upper half, port of the receiver in the lower half
 * @param number sequence number
 * @param acknowledged next number expected, sent if flags has FLAG_ACK
 * @param flags FLAG_...
 * @param window room to receive
 * @param options bytes of options in packet, a multiple of 4
 * @param length data bytes in packet, after the options
 * @author Érick Radmann
 */
static void sendTcp(const u8* hardware, u32 address, u32 ports, u32 number, u32 acknowledged, u32 flags, u32 window,
                    u32 options, u32 length) {
    u8* t = packet + IP_HEADER;
    write32(t, ports);
    write32(t + 4, number);
    write32(t + 8, acknowledged);
    t[12] = (u8)((TCP_HEADER + options) / 4 << 4);
    t[13] = (u8)flags;
    write16(t + 14, window);
    write32(t + 16, 0);
    u32 total = TCP_HEADER + options + length;
    write16(t + 16, checksum(t, total, addressSum(ownAddress, address, total)));
    sendPacket(hardware, address, PROTOCOL_TCP, total);
}

/**
 * @brief Sends a segment of the current connection.
 * @param number sequence number of the first byte
 * @param flags FLAG_...
 * @param length data bytes, taken from outData
 * @author Érick Radmann
 */
static void sendSegment(u32 number, u32 flags, u32 length) {
    u8* data = packet + IP_HEADER + TCP_HEADER;
    u32 options = 0;
    if ((flags & FLAG_SYN) != 0) {
        data[0] = OPTION_SEGMENT_SIZE;
        data[1] = options = 4;
        write16(data + 2, OWN_SEGMENT);
    }
    for (u32 i = 0; i < length; i++) data[i] = outData[(number - firstNumber + i) % BUFFER_SIZE];
    offeredWindow = room();
    sendTcp(peerHardware, peerAddress, Ip::PORT << 16 | peerPort, number, expected, flags | FLAG_ACK, offeredWindow, options, length);
    answerDue = false;
}

/**
 * @brief Forgets the connection.
 * @author Érick Radmann
 */
static void drop() {
    state = Tcp::Closed;
}

/**
 * @brief Refuses a segment that belongs to no connection.
 * @param hardware hardware address of the sender
 * @param address sender
 * @param t TCP segment
 * @param length data bytes, counting the start and the end of the connection
 * @author Érick Radmann
 */
static void refuse(const u8* hardware, u32 address, const u8* t, u32 length) {
    if ((t[13] & FLAG_RST) != 0) return;
    bool hasAck = (t[13] & FLAG_ACK) != 0;
    sendTcp(hardware, address, read16(t + 2) << 16 | read16(t), hasAck ? read32(t + 8) : 0, read32(t + 4) + length,
            hasAck ? FLAG_RST : FLAG_RST | FLAG_ACK, 0, 0, 0);
}

/**
 * @brief Accepts a request to connect.
 * @param hardware hardware address of the client
 * @param address client
 * @param t TCP segment
 * @param header bytes of the TCP header
 * @author Érick Radmann
 */
static void open(const u8* hardware, u32 address, const u8* t, u32 header) {
    copy(peerHardware, hardware, 6);
    peerAddress = address;
    peerPort = read16(t);
    expected = read32(t + 4) + 1;
    peerWindow = read16(t + 14);
    segmentSize = DEFAULT_SEGMENT;
    for (u32 at = TCP_HEADER; at < header && t[at] != 0;) {
        if (t[at] == 1) {
            at++;
            continue;
        }
        if (at + 1 >= header || t[at + 1] < 2 || at + t[at + 1] > header) break;
        if (t[at] == OPTION_SEGMENT_SIZE && t[at + 1] == 4) segmentSize = read16(t + at + 2);
        at += t[at + 1];
    }
    if (segmentSize < 64) segmentSize = 64;
    if (segmentSize > OWN_SEGMENT) segmentSize = OWN_SEGMENT;

    u8 random[32];
    Random::noise(random); /* numbers that a stranger cannot guess */
    firstNumber = read32(random) + 1;
    oldest = next = highest = firstNumber - 1;
    inWritten = inRead = outWritten = outAcknowledged = 0;
    closing = peerFinished = false;
    repeated = retries = 0;
    wait = FIRST_WAIT_MS;
    opened = Scheduler::currentTick();
    state = Tcp::Received;
}

/**
 * @brief Handles the acknowledgement in a segment.
 * @param t TCP segment
 * @param length data bytes
 * @return false if the segment must be ignored
 * @author Érick Radmann
 */
static bool acknowledge(const u8* t, u32 length) {
    u32 number = read32(t + 8), window = read16(t + 14);
    if (before(highest, number)) { /* never sent */
        if (state == Tcp::Received) refuse(peerHardware, peerAddress, t, 0);
        else answerDue = true;
        return false;
    }
    if (state == Tcp::Received) {
        if (before(number, firstNumber)) return false;
        state = Tcp::Open;
    }
    if (before(oldest, number)) {
        oldest = number;
        if (before(next, oldest)) next = oldest;
        u32 data = oldest - firstNumber;
        outAcknowledged = data < outWritten ? data : outWritten; /* the end of the connection also has a number */
        retries = repeated = 0;
        wait = FIRST_WAIT_MS;
        timer = Scheduler::currentTick();
    } else if (number == oldest && length == 0 && window == peerWindow && oldest != highest) {
        /* the client keeps asking for the same data: a segment was lost */
        if (++repeated == 3) {
            next = oldest;
            timer = Scheduler::currentTick();
        }
    }
    if (!before(number, oldest)) peerWindow = window;
    return true;
}

/**
 * @brief Handles a TCP segment.
 * @param hardware hardware address of the sender
 * @param address sender
 * @param t segment; untrusted
 * @param length segment bytes
 * @author Érick Radmann
 */
static void receiveTcp(const u8* hardware, u32 address, const u8* t, u32 length) {
    if (length < TCP_HEADER || checksum(t, length, addressSum(address, ownAddress, length)) != 0) return;
    u32 header = (t[12] >> 4) * 4u;
    if (header < TCP_HEADER || header > length) return;
    u32 flags = t[13], number = read32(t + 4);
    const u8* data = t + header;
    length -= header;
    u32 occupied = length + ((flags & FLAG_SYN) != 0) + ((flags & FLAG_FIN) != 0);

    bool current = state != Tcp::Closed && address == peerAddress && read16(t) == peerPort && read16(t + 2) == Ip::PORT;
    if (!current) {
        bool isRequest = (flags & (FLAG_SYN | FLAG_ACK | FLAG_RST | FLAG_FIN)) == FLAG_SYN && read16(t + 2) == Ip::PORT;
        if (!isRequest) return refuse(hardware, address, t, occupied);
        u32 now = Scheduler::currentTick();
        bool isFree = (state == Tcp::Closed && !taken) ||
                      (state == Tcp::Received && now - opened > SYN_KEEP_MS) ||
                      (closing && oldest - firstNumber >= outWritten); /* only the goodbye is missing */
        requestWaits = !isFree;
        if (isFree) return open(hardware, address, t, header);
        /* refusing would also reject whoever comes right after a client whose goodbye got lost */
        copy(requestHardware, hardware, 6);
        requestAddress = address;
        requestTick = now;
        copy(request, t, header);
        return;
    }

    if ((flags & FLAG_RST) != 0) {
        /* SECURITY: only the exact number, so that strangers cannot guess it */
        if (number == expected) drop();
        else if (number - expected < BUFFER_SIZE) answerDue = true;
        return;
    }
    if ((flags & FLAG_SYN) != 0) {
        if (state == Tcp::Received && number + 1 == expected) next = oldest; /* the answer was lost: repeat it */
        else answerDue = true;
        return;
    }
    u32 old = expected - number; /* bytes received before */
    if (before(expected, number) || (old > 0 && old >= occupied)) {
        answerDue = true; /* tells the client what is expected */
        /* a repeated segment can still acknowledge new data */
        if (before(expected, number) || old > BUFFER_SIZE) return;
    }
    if ((flags & FLAG_ACK) == 0 || !acknowledge(t, length)) return;
    copy(peerHardware, hardware, 6);
    if (peerFinished || old >= occupied) return;

    u32 fresh = length > old ? length - old : 0;
    u32 taking = fresh < room() ? fresh : room();
    if (!closing) {
        for (u32 i = 0; i < taking; i++) inData[(inWritten + i) % BUFFER_SIZE] = data[old + i];
        publish();
        inWritten = inWritten + taking;
    }
    expected += taking;
    if (taking == fresh && (flags & FLAG_FIN) != 0) {
        expected++;
        peerFinished = true;
    }
    answerDue = true;
}

/**
 * @brief Sends what the connection has to send now.
 * @author Érick Radmann
 */
static void pollTcp() {
    u32 now = Scheduler::currentTick();
    if (requestWaits && now - requestTick > REQUEST_KEEP_MS) requestWaits = false;
    if (requestWaits && state == Tcp::Closed && !taken) {
        requestWaits = false;
        open(requestHardware, requestAddress, request, (request[12] >> 4) * 4u);
    }
    if (state == Tcp::Closed) return;
    if (oldest != next && now - timer >= wait) {
        if (++retries > (state == Tcp::Received ? SYN_RETRIES : RETRIES)) return drop();
        next = oldest;
        wait = wait * 2 < LAST_WAIT_MS ? wait * 2 : LAST_WAIT_MS;
    }
    if (state == Tcp::Received) {
        if (next != oldest) return;
        timer = now;
        next = highest = firstNumber;
        sendSegment(firstNumber - 1, FLAG_SYN, 0);
        return;
    }

    u32 end = firstNumber + outWritten;
    while (before(next, end)) {
        u32 waiting = next - oldest;
        u32 allowed = peerWindow > waiting ? peerWindow - waiting : 0;
        if (allowed == 0) {
            if (waiting != 0) break;
            allowed = 1; /* asks a client without room whether it has some now */
        }
        u32 length = end - next;
        if (length > segmentSize) length = segmentSize;
        if (length > allowed) {
            if (waiting != 0) break; /* a full segment later is better than a small one now */
            length = allowed;
        }
        if (waiting == 0) timer = now;
        sendSegment(next, FLAG_PSH, length);
        next += length;
        if (before(highest, next)) highest = next;
    }
    if (closing && next == end) {
        if (next == oldest) timer = now;
        sendSegment(next, FLAG_FIN, 0);
        next++;
        if (before(highest, next)) highest = next;
    }
    if (closing && ((oldest == end + 1 && peerFinished) || now - closed > CLOSE_LIMIT_MS)) {
        if (answerDue) sendSegment(next, 0, 0);
        return drop();
    }
    /* the client stops when the buffer fills up, and must know when there is room again */
    if (offeredWindow < BUFFER_SIZE / 2 && room() >= BUFFER_SIZE / 2) answerDue = true;
    if (answerDue) sendSegment(next, 0, 0);
}

bool Ip::accept() {
    if (taken || closing || state != Tcp::Open) return false;
    taken = true;
    return true;
}

u32 Ip::peer() { return peerAddress; }

bool Ip::isOpen() { return state == Tcp::Open && !(peerFinished && inWritten == inRead); }

bool Ip::read(char* out) {
    if (inWritten == inRead) return false;
    *out = (char)inData[inRead % BUFFER_SIZE];
    publish();
    inRead = inRead + 1;
    return true;
}

void Ip::write(const u8* data, u32 length) {
    u32 progress = Scheduler::currentTick();
    while (length > 0 && state == Tcp::Open) {
        u32 n = BUFFER_SIZE - (outWritten - outAcknowledged);
        if (n > length) n = length;
        for (u32 i = 0; i < n; i++) outData[(outWritten + i) % BUFFER_SIZE] = data[i];
        publish();
        outWritten = outWritten + n;
        data += n;
        length -= n;
        if (n > 0) progress = Scheduler::currentTick();
        else if (Scheduler::currentTick() - progress > WRITE_LIMIT_MS) return drop();
        if (length > 0) Scheduler::yield();
    }
}

void Ip::close() {
    closed = Scheduler::currentTick();
    closing = true;
    taken = false;
}

/* ------------------------------------------------------------------- DHCP */

#define DHCP_CLIENT_PORT 68u
#define DHCP_SERVER_PORT 67u
#define DHCP_COOKIE      0x63825363u
#define DHCP_FIXED       240u /* bytes before the options */
#define DHCP_RETRY_MS    2000u
#define DHCP_ATTEMPTS    4u
#define DHCP_MIN_LEASE_S 60u
#define DHCP_MAX_LEASE_S 604800u /* a week: fits in the millisecond counter */

enum DhcpOption : u8 { OPTION_PAD = 0, OPTION_HOSTNAME = 12, OPTION_ADDRESS = 50, OPTION_LEASE = 51, OPTION_TYPE = 53,
                       OPTION_SERVER = 54, OPTION_WANTED = 55, OPTION_END = 255 };
enum DhcpType : u8 { DISCOVER = 1, OFFER = 2, REQUEST = 3, ACK = 5, NAK = 6 };

/**
 * @brief State of the address; Searching = asking who has one, Asking = requested the one offered, Bound = using it.
 * @author Érick Radmann
 */
enum class Dhcp { Searching, Asking, Bound };

static Dhcp dhcp;
static u32 transaction;
static u32 offered, server;          /* address offered and who did it */
static u32 dhcpSent, dhcpAttempts;
static u32 leaseStart, leaseMs;

/**
 * @brief Sends a DHCP message to everyone.
 * @param type DISCOVER or REQUEST
 * @author Érick Radmann
 */
static void sendDhcp(u8 type) {
    u8* u = packet + IP_HEADER;
    u8* d = u + UDP_HEADER;
    for (u32 i = 0; i < DHCP_FIXED; i++) d[i] = 0;
    d[0] = 1; /* request, over Ethernet, 6-byte addresses */
    d[1] = 1;
    d[2] = 6;
    write32(d + 4, transaction);
    write32(d + 12, ownAddress); /* set while renewing */
    copy(d + 28, self, 6);
    write32(d + 236, DHCP_COOKIE);
    u8* o = d + DHCP_FIXED;
    *o++ = OPTION_TYPE;
    *o++ = 1;
    *o++ = type;
    if (dhcp == Dhcp::Asking) {
        *o++ = OPTION_ADDRESS;
        *o++ = 4;
        write32(o, offered);
        o += 4;
        *o++ = OPTION_SERVER;
        *o++ = 4;
        write32(o, server);
        o += 4;
    }
    static const u8 fixed[] = { OPTION_HOSTNAME, 6, 'm', 'o', 'r', 'l', 'e', 'y', OPTION_WANTED, 2, 1, 3, OPTION_END };
    copy(o, fixed, sizeof(fixed));
    o += sizeof(fixed);
    while (o < d + 300) *o++ = 0; /* some servers ignore shorter messages */
    u32 length = (u32)(o - u);
    write16(u, DHCP_CLIENT_PORT);
    write16(u + 2, DHCP_SERVER_PORT);
    write16(u + 4, length);
    write16(u + 6, 0); /* no checksum */
    sendPacket(everyone, BROADCAST, PROTOCOL_UDP, length);
    dhcpSent = Scheduler::currentTick();
}

/**
 * @brief Starts looking for an address again.
 * @author Érick Radmann
 */
static void restartDhcp() {
    u8 random[32];
    Random::noise(random);
    transaction = read32(random);
    ownAddress = 0;
    dhcp = Dhcp::Searching;
    dhcpAttempts = 0;
    sendDhcp(DISCOVER);
}

/**
 * @brief Handles a DHCP answer.
 * @param d message; untrusted
 * @param length message bytes
 * @author Érick Radmann
 */
static void receiveDhcp(const u8* d, u32 length) {
    if (length < DHCP_FIXED || d[0] != 2 || read32(d + 4) != transaction || read32(d + 236) != DHCP_COOKIE) return;
    for (u32 i = 0; i < 6; i++) {
        if (d[28 + i] != self[i]) return;
    }
    u32 type = 0, from = 0, lease = 0;
    for (u32 at = DHCP_FIXED; at < length && d[at] != OPTION_END;) {
        if (d[at] == OPTION_PAD) {
            at++;
            continue;
        }
        if (at + 2 > length || at + 2 + d[at + 1] > length) return;
        const u8* value = d + at + 2;
        if (d[at] == OPTION_TYPE && d[at + 1] == 1) type = value[0];
        if (d[at] == OPTION_SERVER && d[at + 1] == 4) from = read32(value);
        if (d[at] == OPTION_LEASE && d[at + 1] == 4) lease = read32(value);
        at += 2 + d[at + 1];
    }
    u32 given = read32(d + 16);
    if (type == OFFER && dhcp == Dhcp::Searching && given != 0 && given != BROADCAST) {
        offered = given;
        server = from;
        dhcp = Dhcp::Asking;
        dhcpAttempts = 0;
        sendDhcp(REQUEST);
    } else if (type == ACK && ((dhcp == Dhcp::Asking && given == offered) || (dhcp == Dhcp::Bound && given == ownAddress))) {
        if (lease < DHCP_MIN_LEASE_S) lease = DHCP_MIN_LEASE_S;
        if (lease > DHCP_MAX_LEASE_S) lease = DHCP_MAX_LEASE_S;
        leaseMs = lease * 1000;
        leaseStart = Scheduler::currentTick();
        if (dhcp == Dhcp::Bound) return;
        dhcp = Dhcp::Bound;
        if (lastAddress != given) drop(); /* a connection cannot change address */
        lastAddress = given;
        ownAddress = given;
        KernelLog::Line("net") << "address " << (given >> 24) << "." << (given >> 16 & 0xFF) << "." << (given >> 8 & 0xFF)
                               << "." << (given & 0xFF);
    } else if (type == NAK && dhcp != Dhcp::Searching) {
        restartDhcp();
    }
}

/**
 * @brief Repeats lost DHCP messages and renews the address.
 * @author Érick Radmann
 */
static void pollDhcp() {
    u32 now = Scheduler::currentTick();
    if (dhcp == Dhcp::Bound) {
        u32 age = now - leaseStart;
        if (age > leaseMs) {
            KernelLog::Line("net", KernelLog::Level::Warning) << "the address expired";
            restartDhcp();
        } else if (age > leaseMs / 2 && now - dhcpSent > leaseMs / 16) {
            sendDhcp(REQUEST);
        }
        return;
    }
    if (now - dhcpSent < DHCP_RETRY_MS) return;
    if (dhcp == Dhcp::Asking && ++dhcpAttempts >= DHCP_ATTEMPTS) restartDhcp();
    else sendDhcp(dhcp == Dhcp::Asking ? REQUEST : DISCOVER);
}

/* ---------------------------------------------------------------- network */

/**
 * @brief Answers who has our address.
 * @param p ARP packet; untrusted
 * @param length packet bytes
 * @author Érick Radmann
 */
static void receiveArp(const u8* p, u32 length) {
    static const u8 request[8] = { 0, 1, 0x08, 0x00, 6, 4, 0, 1 };
    if (length < 28 || ownAddress == 0 || read32(p + 24) != ownAddress) return;
    for (u32 i = 0; i < sizeof(request); i++) {
        if (p[i] != request[i]) return;
    }
    copy(packet, p, 8);
    packet[7] = 2; /* answer */
    copy(packet + 8, self, 6);
    write32(packet + 14, ownAddress);
    copy(packet + 18, p + 8, 10);
    Station::send(p + 8, TYPE_ARP, packet, 28);
}

void Ip::receive(const u8 source[6], u32 type, const u8* p, u32 length) {
    if (type == TYPE_ARP) return receiveArp(p, length);
    if (type != TYPE_IPV4 || length < IP_HEADER || p[0] >> 4 != 4) return;
    u32 header = (p[0] & 0x0F) * 4u, total = read16(p + 2);
    if (header < IP_HEADER || total < header || total > length || checksum(p, header, 0) != 0) return;
    if ((read16(p + 6) & 0x3FFF) != 0) return; /* shortcut: packets in pieces are dropped, SSH never needs them */
    u32 from = read32(p + 12), to = read32(p + 16);
    const u8* content = p + header;
    length = total - header;

    if (p[9] == PROTOCOL_UDP && length >= UDP_HEADER && read16(content + 2) == DHCP_CLIENT_PORT &&
        read16(content) == DHCP_SERVER_PORT) {
        u32 size = read16(content + 4);
        if (size >= UDP_HEADER && size <= length) receiveDhcp(content + UDP_HEADER, size - UDP_HEADER);
        return;
    }
    if (ownAddress == 0 || to != ownAddress || from == ownAddress || from >> 28 >= 0xE || from == 0) return;
    if (p[9] == PROTOCOL_TCP) {
        receiveTcp(source, from, content, length);
    } else if (p[9] == PROTOCOL_ICMP && length >= 8 && content[0] == 8 && IP_HEADER + length <= sizeof(packet) &&
               checksum(content, length, 0) == 0) { /* ping */
        u8* answer = packet + IP_HEADER;
        copy(answer, content, length);
        answer[0] = 0;
        write16(answer + 2, 0);
        write16(answer + 2, checksum(answer, length, 0));
        sendPacket(source, from, PROTOCOL_ICMP, length);
    }
}

void Ip::poll() {
    if (!linked) return;
    pollDhcp();
    if (ownAddress != 0) pollTcp();
}

bool Ip::prepare() {
    if (inData == nullptr) inData = kernelHeapAlloc(2 * BUFFER_SIZE, 4);
    outData = inData + BUFFER_SIZE;
    return inData != nullptr;
}

void Ip::linkUp(const u8 address[6]) {
    copy(self, address, 6);
    linked = true;
    restartDhcp();
}

void Ip::linkDown(bool keepConnection) {
    linked = false;
    if (!keepConnection) drop();
}

u32 Ip::address() { return linked ? ownAddress : 0; }
