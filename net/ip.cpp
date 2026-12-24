/**
 * @file ip.cpp
 * @brief IPv4 stack implementation (API documented in ip.h).
 * @author Érick Radmann
 */

#include "ip.h"
#include "clockDriver.h"
#include "kernelHeap.h"
#include "kernelLog.h"
#include "random.h"
#include "scheduler.h"
#include "station.h"
#include "web.h"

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
static u32 packetsIn, bytesIn, packetsOut, bytesOut;
static u32 mask, router, nameServer; /* given by the network with the address */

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
 * @brief Part of the TCP and UDP checksums that covers the addresses.
 * @param a one address
 * @param b the other address
 * @param protocol PROTOCOL_TCP or PROTOCOL_UDP
 * @param length header and data bytes
 * @return sum to start checksum with
 * @author Érick Radmann
 */
static u32 addressSum(u32 a, u32 b, u32 protocol, u32 length) {
    return (a >> 16) + (a & 0xFFFF) + (b >> 16) + (b & 0xFFFF) + protocol + length;
}

/**
 * @brief Hands a finished packet to the radio.
 * @param hardware hardware address of the receiver
 * @param type Ethernet type
 * @param length bytes in packet
 * @author Érick Radmann
 */
static void sendRaw(const u8* hardware, u32 type, u32 length) {
    packetsOut++;
    bytesOut += length;
    Station::send(hardware, type, packet, length);
}

/**
 * @brief Adds the IP header to the contents already in packet, and sends it.
 * @param hardware hardware address of the receiver
 * @param destination address
 * @param protocol protocol of the contents
 * @param length content bytes
 * @param hops routers it may cross
 * @author Érick Radmann
 */
static void sendPacket(const u8* hardware, u32 destination, u32 protocol, u32 length, u32 hops = 64) {
    packet[0] = 0x45;
    packet[1] = 0;
    write16(packet + 2, IP_HEADER + length);
    write16(packet + 4, ++packetId);
    write16(packet + 6, 0x4000); /* do not split */
    packet[8] = (u8)hops;
    packet[9] = (u8)protocol;
    write16(packet + 10, 0);
    write32(packet + 12, ownAddress);
    write32(packet + 16, destination);
    write16(packet + 10, checksum(packet, IP_HEADER, 0));
    sendRaw(hardware, TYPE_IPV4, IP_HEADER + length);
}

/* -------------------------------------------------------------------- ARP */

#define ARP_BYTES     28u
#define ARP_REPEAT_MS 500u
#define ARP_KEEP_MS   300000u

static const u8 arpHeader[8] = { 0, 1, 0x08, 0x00, 6, 4, 0, 1 }; /* request, IPv4 over Ethernet */

/**
 * @brief Machine of the local network.
 * @author Érick Radmann
 */
struct Neighbour {
    u32 address; /* 0 = free */
    u32 heard;   /* tick */
    u8 hardware[6];
};
static Neighbour neighbours[8];
static u32 arpWanted, arpTick;       /* last question */

/**
 * @brief Keeps the hardware address of a neighbour, in place of the oldest one if there is no room.
 * @param address neighbour
 * @param hardware its hardware address
 * @author Érick Radmann
 */
static void remember(u32 address, const u8* hardware) {
    if (address == 0 || address == ownAddress || (hardware[0] & 1) != 0) return;
    u32 now = Scheduler::currentTick();
    Neighbour* place = neighbours;
    for (Neighbour& n : neighbours) {
        if (n.address == address) {
            place = &n;
            break;
        }
        if (place->address != 0 && (n.address == 0 || now - n.heard > now - place->heard)) place = &n;
    }
    place->address = address;
    place->heard = now;
    copy(place->hardware, hardware, 6);
}

/**
 * @brief Finds where to send a packet, asking the network if necessary.
 * @param destination final address
 * @return hardware address of the neighbour or of the router, or nullptr while it is not known
 * @author Érick Radmann
 */
static const u8* route(u32 destination) {
    u32 hop = ((destination ^ ownAddress) & mask) == 0 ? destination : router;
    u32 now = Scheduler::currentTick();
    for (const Neighbour& n : neighbours) {
        if (n.address == hop && hop != 0 && now - n.heard < ARP_KEEP_MS) return n.hardware;
    }
    if (hop == 0 || (hop == arpWanted && now - arpTick < ARP_REPEAT_MS)) return nullptr;
    arpWanted = hop;
    arpTick = now;
    copy(packet, arpHeader, 8);
    copy(packet + 8, self, 6);
    write32(packet + 14, ownAddress);
    for (u32 i = 18; i < 24; i++) packet[i] = 0;
    write32(packet + 24, hop);
    sendRaw(everyone, TYPE_ARP, ARP_BYTES);
    return nullptr;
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
#define GOODBYE_MS    1500u
#define REQUEST_KEEP_MS 3000u /* a client asks again before this */
#define CLOSE_LIMIT_MS 10000u
#define ROUTE_LIMIT_MS 3000u
#define WRITE_LIMIT_MS 45000u /* without a network, nothing else ends the wait */

/**
 * @brief State of the connection; Received = the client asked to connect and was answered, Requested = asked by this side.
 * @author Érick Radmann
 */
enum class Tcp : u32 { Closed, Received, Requested, Open };

/**
 * @brief One TCP connection. The user thread and the network thread share it: each count is changed by only one of them.
 * @author Érick Radmann
 */
struct Connection {
    volatile Tcp state;
    volatile bool taken;          /* a thread is using the connection */
    volatile bool closing;        /* that thread has finished */
    volatile bool peerFinished;   /* the other side will not send anything else */
    u8 peerHardware[6];
    u32 peerAddress, peerPort, ownPort;

    /* connection wanted by this side */
    volatile bool dialing;
    volatile Ip::Dial dialResult;
    u32 dialTick;

    /* the two buffers are circular */
    u8* inData;
    volatile u32 inWritten, inRead;
    u8* outData;
    volatile u32 outWritten, outAcknowledged;

    u32 firstNumber;              /* number of the first byte sent */
    u32 oldest;                   /* first number not acknowledged */
    u32 next;                     /* next number to send */
    u32 highest;                  /* first number never sent */
    u32 peerWindow, segmentSize;
    u32 expected;                 /* next number from the other side */
    u32 offeredWindow;
    bool answerDue;
    u32 timer, wait, retries, repeated;
    u32 opened, closed;           /* ticks */

    bool allocate();
    bool isFree() const;
    u32 room() const;
    void sendSegment(u32 number, u32 flags, u32 length);
    void drop();
    void readSegmentSize(const u8* t, u32 header);
    u32 begin(const u8* hardware, u32 address, u32 port);
    void open(const u8* hardware, u32 address, const u8* t, u32 header);
    void receiveDialAnswer(const u8* t, u32 header);
    bool acknowledge(const u8* t, u32 length);
    void receive(const u8* hardware, const u8* t, u32 header, u32 length);
    void startDial();
    void poll();
};

/**
 * @brief Port that accepts clients, one at a time. The connection at the same position belongs to it.
 * @author Érick Radmann
 */
struct Listener {
    u32 port;
    volatile bool isOn;

    /* last request that arrived while the port was busy, answered when it is free */
    bool requestWaits;
    u8 hardware[6];
    u32 address, tick;
    u8 request[60];               /* the largest TCP header */
};

#define LISTENERS 3u
static Listener listeners[LISTENERS] = { { Ip::PORT, true, false, {}, 0, 0, {} }, { Web::PORT, false, false, {}, 0, 0, {} },
                                         { Web::OLD_PORT, false, false, {}, 0, 0, {} } };

/* the first ones serve the listeners, the others belong to the commands; one of those may still be saying goodbye */
static Connection connections[LISTENERS + 2];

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
 * @brief Reserves the buffers.
 * @return false if there is not enough memory
 * @author Érick Radmann
 */
bool Connection::allocate() {
    if (inData == nullptr) inData = kernelHeapBorrow(2 * BUFFER_SIZE);
    outData = inData + BUFFER_SIZE;
    return inData != nullptr;
}

/**
 * @brief Room to receive.
 * @return bytes
 * @author Érick Radmann
 */
u32 Connection::room() const { return closing ? BUFFER_SIZE : BUFFER_SIZE - (inWritten - inRead); }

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
    write16(t + 16, checksum(t, total, addressSum(ownAddress, address, PROTOCOL_TCP, total)));
    sendPacket(hardware, address, PROTOCOL_TCP, total);
}

/**
 * @brief Sends a segment.
 * @param number sequence number of the first byte
 * @param flags FLAG_...
 * @param length data bytes, taken from outData
 * @author Érick Radmann
 */
void Connection::sendSegment(u32 number, u32 flags, u32 length) {
    u8* data = packet + IP_HEADER + TCP_HEADER;
    u32 options = 0;
    if ((flags & FLAG_SYN) != 0) {
        data[0] = OPTION_SEGMENT_SIZE;
        data[1] = options = 4;
        write16(data + 2, OWN_SEGMENT);
    }
    for (u32 i = 0; i < length; i++) data[i] = outData[(number - firstNumber + i) % BUFFER_SIZE];
    offeredWindow = room();
    if (state != Tcp::Requested) flags |= FLAG_ACK; /* there is nothing to acknowledge yet */
    sendTcp(peerHardware, peerAddress, ownPort << 16 | peerPort, number, expected, flags, offeredWindow, options, length);
    answerDue = false;
}

/**
 * @brief Forgets the connection.
 * @author Érick Radmann
 */
void Connection::drop() {
    if (state == Tcp::Requested) dialResult = Ip::Dial::NoAnswer;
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
 * @brief Reads the largest segment that the other side accepts.
 * @param t TCP segment that starts a connection
 * @param header bytes of the TCP header
 * @author Érick Radmann
 */
void Connection::readSegmentSize(const u8* t, u32 header) {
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
}

/**
 * @brief Prepares a new connection.
 * @param hardware hardware address of the other side
 * @param address other side
 * @param port port of the other side
 * @return random number
 * @author Érick Radmann
 */
u32 Connection::begin(const u8* hardware, u32 address, u32 port) {
    copy(peerHardware, hardware, 6);
    peerAddress = address;
    peerPort = port;
    u8 random[32];
    Random::noise(random); /* numbers that a stranger cannot guess */
    firstNumber = read32(random) + 1;
    oldest = next = highest = firstNumber - 1;
    inWritten = inRead = outWritten = outAcknowledged = 0;
    closing = peerFinished = false;
    repeated = retries = 0;
    wait = FIRST_WAIT_MS;
    opened = Scheduler::currentTick();
    return read32(random + 4);
}

/**
 * @brief Accepts a request to connect.
 * @param hardware hardware address of the client
 * @param address client
 * @param t TCP segment
 * @param header bytes of the TCP header
 * @author Érick Radmann
 */
void Connection::open(const u8* hardware, u32 address, const u8* t, u32 header) {
    begin(hardware, address, read16(t));
    ownPort = read16(t + 2);
    expected = read32(t + 4) + 1;
    peerWindow = read16(t + 14);
    readSegmentSize(t, header);
    state = Tcp::Received;
}

/**
 * @brief Handles the answer to a connection asked by this side.
 * @param t TCP segment
 * @param header bytes of the TCP header
 * @author Érick Radmann
 */
void Connection::receiveDialAnswer(const u8* t, u32 header) {
    u32 flags = t[13];
    /* SECURITY: only who saw the request knows its number */
    if ((flags & FLAG_ACK) == 0 || read32(t + 8) != firstNumber) return;
    if ((flags & FLAG_RST) != 0) {
        dialResult = Ip::Dial::Refused;
        state = Tcp::Closed;
        return;
    }
    if ((flags & FLAG_SYN) == 0) return;
    expected = read32(t + 4) + 1;
    peerWindow = read16(t + 14);
    readSegmentSize(t, header);
    oldest = next = highest = firstNumber;
    retries = 0;
    wait = FIRST_WAIT_MS;
    answerDue = true;
    state = Tcp::Open;
    dialResult = Ip::Dial::Open;
}

/**
 * @brief Handles the acknowledgement in a segment.
 * @param t TCP segment
 * @param length data bytes
 * @return false if the segment must be ignored
 * @author Érick Radmann
 */
bool Connection::acknowledge(const u8* t, u32 length) {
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
 * @brief Handles a segment of this connection.
 * @param hardware hardware address of the sender
 * @param t segment; untrusted
 * @param header bytes of the TCP header
 * @param length data bytes
 * @author Érick Radmann
 */
void Connection::receive(const u8* hardware, const u8* t, u32 header, u32 length) {
    u32 flags = t[13], number = read32(t + 4);
    const u8* data = t + header;
    u32 occupied = length + ((flags & FLAG_SYN) != 0) + ((flags & FLAG_FIN) != 0);
    if (state == Tcp::Requested) return receiveDialAnswer(t, header);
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
 * @brief Tells whether a listener can give this connection to another client.
 * @return true if so
 * @author Érick Radmann
 */
bool Connection::isFree() const {
    u32 now = Scheduler::currentTick(), arrived = oldest - firstNumber;
    if (state == Tcp::Closed) return !taken;
    if (state == Tcp::Received) return now - opened > SYN_KEEP_MS;
    /* this side's goodbye is repeated for a while: without it the client would keep waiting for more data */
    return closing && (arrived > outWritten || (arrived == outWritten && now - closed > GOODBYE_MS));
}

/**
 * @brief Answers the requests that arrived while the ports were busy, if they are free now.
 * @author Érick Radmann
 */
static void serveWaiting() {
    for (u32 i = 0; i < LISTENERS; i++) {
        Listener& l = listeners[i];
        Connection& c = connections[i];
        if (!l.isOn && c.state != Tcp::Closed) c.drop();
        if (!l.isOn || Scheduler::currentTick() - l.tick > REQUEST_KEEP_MS) l.requestWaits = false;
        if (l.requestWaits && c.isFree() && c.allocate()) {
            l.requestWaits = false;
            c.open(l.hardware, l.address, l.request, (l.request[12] >> 4) * 4u);
        }
    }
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
    if (length < TCP_HEADER || checksum(t, length, addressSum(address, ownAddress, PROTOCOL_TCP, length)) != 0) return;
    u32 header = (t[12] >> 4) * 4u;
    if (header < TCP_HEADER || header > length) return;
    u32 flags = t[13];
    length -= header;
    serveWaiting(); /* who asked before goes first */
    for (Connection& c : connections) {
        if (c.state != Tcp::Closed && address == c.peerAddress && read16(t) == c.peerPort && read16(t + 2) == c.ownPort) {
            return c.receive(hardware, t, header, length);
        }
    }

    u32 i = 0;
    while (i < LISTENERS && (!listeners[i].isOn || listeners[i].port != read16(t + 2))) i++;
    bool isRequest = (flags & (FLAG_SYN | FLAG_ACK | FLAG_RST | FLAG_FIN)) == FLAG_SYN && i < LISTENERS;
    if (!isRequest) return refuse(hardware, address, t, length + ((flags & FLAG_SYN) != 0) + ((flags & FLAG_FIN) != 0));
    Listener& l = listeners[i];
    Connection& c = connections[i];
    bool isFree = c.isFree();
    l.requestWaits = !isFree;
    if (isFree && !c.allocate()) return; /* the client asks again */
    if (isFree) return c.open(hardware, address, t, header);
    /* refusing would also reject whoever comes right after a client whose goodbye got lost */
    copy(l.hardware, hardware, 6);
    l.address = address;
    l.tick = Scheduler::currentTick();
    copy(l.request, t, header);
}

/**
 * @brief Asks for the connection wanted by this side, as soon as it is known where to.
 * @author Érick Radmann
 */
void Connection::startDial() {
    const u8* hardware = route(peerAddress);
    if (hardware != nullptr) {
        ownPort = 0xC000u | (begin(hardware, peerAddress, peerPort) & 0x3FFF); /* the range for temporary ports */
        for (const Connection& c : connections) {
            if (&c != this && c.state != Tcp::Closed && c.ownPort == ownPort) return; /* another number next time */
        }
        expected = 0;
        state = Tcp::Requested;
        dialing = false;
    } else if (Scheduler::currentTick() - dialTick > ROUTE_LIMIT_MS) {
        dialResult = Ip::Dial::NoAnswer;
        dialing = false;
    }
}

/**
 * @brief Sends what the connection has to send now.
 * @author Érick Radmann
 */
void Connection::poll() {
    u32 now = Scheduler::currentTick();
    if (dialing && state == Tcp::Closed) startDial();
    if (state == Tcp::Closed) {
        if (!taken && inData != nullptr) { /* nobody uses it: return the memory */
            kernelHeapFree(inData);
            inData = nullptr;
        }
        return;
    }
    if (state == Tcp::Requested && closing) return drop();
    if (oldest != next && now - timer >= wait) {
        if (++retries > (state == Tcp::Open ? RETRIES : SYN_RETRIES)) return drop();
        next = oldest;
        wait = wait * 2 < LAST_WAIT_MS ? wait * 2 : LAST_WAIT_MS;
    }
    if (state != Tcp::Open) {
        if (next != oldest) return;
        timer = now;
        next = highest = firstNumber;
        sendSegment(firstNumber - 1, FLAG_SYN, 0);
        return;
    }

    /* sending may wait for the radio, and meanwhile the user writes more and closes: what is seen as the end must not change */
    bool isEnding = closing;
    publish();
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
    if (isEnding && next == end) {
        if (next == oldest) timer = now;
        sendSegment(next, FLAG_FIN, 0);
        next++;
        if (before(highest, next)) highest = next;
    }
    if (isEnding && ((oldest == end + 1 && peerFinished) || now - closed > CLOSE_LIMIT_MS)) {
        if (answerDue) sendSegment(next, 0, 0);
        return drop();
    }
    /* the client stops when the buffer fills up, and must know when there is room again */
    if (offeredWindow < BUFFER_SIZE / 2 && room() >= BUFFER_SIZE / 2) answerDue = true;
    if (answerDue) sendSegment(next, 0, 0);
}

/**
 * @brief Does the work of every connection.
 * @author Érick Radmann
 */
static void pollTcp() {
    serveWaiting();
    for (Connection& c : connections) c.poll();
}

void Ip::listenToWeb(bool on) { listeners[1].isOn = listeners[2].isOn = on; }

bool Ip::isWebWanted() {
    for (u32 i = 1; i < LISTENERS; i++) {
        const Connection& c = connections[i];
        if (listeners[i].requestWaits || (c.state == Tcp::Open && !c.taken && !c.closing)) return true;
    }
    return false;
}

Connection* Ip::accept(u32 port) {
    u32 i = 0;
    while (listeners[i].port != port) i++;
    Connection& c = connections[i];
    if (c.taken || c.closing || c.state != Tcp::Open) return nullptr;
    c.taken = true;
    return &c;
}

bool Ip::isOpen(const Connection* c) { return c->state == Tcp::Open && !(c->peerFinished && c->inWritten == c->inRead); }

bool Ip::read(Connection* c, char* out) {
    if (c->inWritten == c->inRead) return false;
    *out = (char)c->inData[c->inRead % BUFFER_SIZE];
    publish();
    c->inRead = c->inRead + 1;
    return true;
}

void Ip::write(Connection* c, const u8* data, u32 length) {
    u32 progress = Scheduler::currentTick();
    while (length > 0 && c->state == Tcp::Open) {
        u32 waiting = c->outWritten - c->outAcknowledged;
        u32 n = BUFFER_SIZE - waiting;
        if (n > length) n = length;
        for (u32 i = 0; i < n; i++) c->outData[(c->outWritten + i) % BUFFER_SIZE] = data[i];
        publish();
        c->outWritten = c->outWritten + n;
        data += n;
        length -= n;
        /* while something travels, the rest waits for the answer or for the next tick and leaves in larger packets */
        if (waiting == 0) Station::wake();
        if (n > 0) progress = Scheduler::currentTick();
        else if (Scheduler::currentTick() - progress > WRITE_LIMIT_MS) return c->drop();
        if (length > 0) Scheduler::yield();
    }
}

Connection* Ip::dial(u32 address, u32 port) {
    for (u32 i = LISTENERS; i < sizeof(connections) / sizeof(connections[0]); i++) {
        Connection& c = connections[i];
        /* the network thread only returns the memory after it is done with the connection */
        if (c.taken || c.inData != nullptr || c.state != Tcp::Closed) continue;
        c.taken = true; /* first: the network thread frees the memory of connections without a user */
        if (!c.allocate()) {
            c.taken = false;
            return nullptr;
        }
        c.peerAddress = address;
        c.peerPort = port;
        c.dialTick = Scheduler::currentTick();
        c.dialResult = Dial::Waiting;
        c.inWritten = c.inRead = 0;
        publish();
        c.dialing = true;
        Station::wake();
        return &c;
    }
    return nullptr;
}

Ip::Dial Ip::dialState(const Connection* c) { return c->dialResult; }

void Ip::close(Connection* c) {
    c->dialing = false;
    c->closed = Scheduler::currentTick();
    c->closing = true;
    c->taken = false;
    Station::wake();
}

bool Ip::connection(u32 index, Peer* peer) {
    if (index >= sizeof(connections) / sizeof(connections[0])) return false;
    const Connection& c = connections[index];
    peer->isOpen = c.state == Tcp::Open;
    peer->address = c.peerAddress;
    peer->port = c.peerPort;
    peer->ownPort = c.ownPort;
    return true;
}

/**
 * @brief Forgets every connection.
 * @author Érick Radmann
 */
static void dropAll() {
    for (Connection& c : connections) c.drop();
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

enum DhcpOption : u8 { OPTION_PAD = 0, OPTION_MASK = 1, OPTION_ROUTER = 3, OPTION_DNS = 6, OPTION_HOSTNAME = 12, OPTION_ADDRESS = 50, OPTION_LEASE = 51, OPTION_TYPE = 53,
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
    static const u8 fixed[] = { OPTION_HOSTNAME, 6, 'm', 'o', 'r', 'l', 'e', 'y', OPTION_WANTED, 3,
                                OPTION_MASK, OPTION_ROUTER, OPTION_DNS, OPTION_END };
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
    u32 type = 0, from = 0, lease = 0, newMask = 0xFFFFFF00u, newRouter = 0, newDns = 0;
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
        if (d[at] == OPTION_MASK && d[at + 1] == 4) newMask = read32(value);
        if (d[at] == OPTION_ROUTER && d[at + 1] >= 4) newRouter = read32(value);
        if (d[at] == OPTION_DNS && d[at + 1] >= 4) newDns = read32(value);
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
        mask = newMask;
        router = newRouter;
        nameServer = newDns;
        if (dhcp == Dhcp::Bound) return;
        dhcp = Dhcp::Bound;
        if (lastAddress != given) dropAll(); /* a connection cannot change address */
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

/* -------------------------------------------------------------- questions */

static Ip::Question* volatile question; /* belongs to the thread that asked */
static bool questionSent;
static u32 questionId;               /* own UDP port, or ICMP identifier */
static u32 questionStart;            /* microseconds */

/**
 * @brief Sends the question, as soon as it is known where to.
 * @author Érick Radmann
 */
static void pollQuestion() {
    Ip::Question* q = question;
    if (q == nullptr || questionSent) return;
    const u8* hardware = route(q->to);
    if (hardware == nullptr) return;
    u8 random[32];
    Random::noise(random);
    questionId = 0xC000u | (read32(random) & 0x3FFF);
    u8* u = packet + IP_HEADER;
    copy(u + UDP_HEADER, q->data, q->length);
    u32 length = UDP_HEADER + q->length;
    if (q->isUdp) {
        write16(u, questionId);
        write16(u + 2, q->port);
        write16(u + 4, length);
        write16(u + 6, 0); /* no checksum */
    } else {
        write32(u, 0x08000000);
        write16(u + 4, questionId);
        write16(u + 6, q->port);
        write16(u + 2, checksum(u, length, 0));
    }
    questionSent = true;
    questionStart = ClockDriver::micros();
    sendPacket(hardware, q->to, q->isUdp ? PROTOCOL_UDP : PROTOCOL_ICMP, length, q->hops);
}

/**
 * @brief Ends the wait of whoever asked.
 * @param answer result
 * @param from who answered
 * @param hops routers that the answer could still cross
 * @param data contents of the answer
 * @param length content bytes; what does not fit is lost
 * @author Érick Radmann
 */
static void finishQuestion(Ip::Answer answer, u32 from, u32 hops, const u8* data, u32 length) {
    Ip::Question* q = question;
    q->micros = ClockDriver::micros() - questionStart;
    q->from = from;
    q->hops = hops;
    q->replyLength = length < q->replyMax ? length : q->replyMax;
    copy(q->reply, data, q->replyLength);
    question = nullptr;
    publish();
    q->answer = answer;
}

/**
 * @brief Checks whether an ICMP or UDP packet answers the question.
 * @param from sender
 * @param protocol PROTOCOL_ICMP or PROTOCOL_UDP
 * @param hops routers it could still cross
 * @param p contents of the IP packet; untrusted
 * @param length content bytes, at least 8
 * @author Érick Radmann
 */
static void receiveAnswer(u32 from, u32 protocol, u32 hops, const u8* p, u32 length) {
    const Ip::Question* q = question;
    if (q == nullptr || !questionSent) return;
    if (protocol == PROTOCOL_UDP) {
        u32 size = read16(p + 4);
        if (!q->isUdp || from != q->to || read16(p) != q->port || read16(p + 2) != questionId || size < UDP_HEADER || size > length) return;
        if (read16(p + 6) != 0 && checksum(p, size, addressSum(from, ownAddress, PROTOCOL_UDP, size)) != 0) return;
        return finishQuestion(Ip::Answer::Arrived, from, hops, p + UDP_HEADER, size - UDP_HEADER);
    }
    if (checksum(p, length, 0) != 0) return;
    if (p[0] == 0) { /* answer to a ping */
        if (q->isUdp || from != q->to || read16(p + 4) != questionId || read16(p + 6) != q->port) return;
        return finishQuestion(Ip::Answer::Arrived, from, hops, p + 8, length - 8);
    }
    if (p[0] != 11 && p[0] != 3) return;
    /* a router gave up: it sends back the start of the packet */
    const u8* sent = p + 8;
    if (length < 8 + IP_HEADER + 8) return;
    u32 header = (sent[0] & 0x0F) * 4u;
    if (header < IP_HEADER || length < 8 + header + 8 || read32(sent + 16) != q->to) return;
    if (sent[9] != (q->isUdp ? PROTOCOL_UDP : PROTOCOL_ICMP)) return;
    u32 id = read16(sent + header + (q->isUdp ? 0 : 4)), port = read16(sent + header + (q->isUdp ? 2 : 6));
    if (id == questionId && port == q->port) finishQuestion(p[0] == 11 ? Ip::Answer::Expired : Ip::Answer::Unreachable, from, hops, p, 0);
}

void Ip::ask(Question* q) {
    q->answer = Answer::Waiting;
    questionSent = false;
    publish();
    question = q;
    Station::wake();
}

/* the network thread runs before the others on the same core, so it is never in the middle of an answer here */
void Ip::giveUp() { question = nullptr; }

/* ---------------------------------------------------------------- network */

/**
 * @brief Answers who has our address, and learns the addresses of others.
 * @param p ARP packet; untrusted
 * @param length packet bytes
 * @author Érick Radmann
 */
static void receiveArp(const u8* p, u32 length) {
    if (length < ARP_BYTES || ownAddress == 0 || read32(p + 24) != ownAddress) return;
    for (u32 i = 0; i < 7; i++) {
        if (p[i] != arpHeader[i]) return;
    }
    remember(read32(p + 14), p + 8);
    if (p[7] != 1) return;
    copy(packet, p, 8);
    packet[7] = 2; /* answer */
    copy(packet + 8, self, 6);
    write32(packet + 14, ownAddress);
    copy(packet + 18, p + 8, 10);
    sendRaw(p + 8, TYPE_ARP, ARP_BYTES);
}

void Ip::receive(const u8 source[6], u32 type, const u8* p, u32 length) {
    packetsIn++;
    bytesIn += length;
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
    } else if ((p[9] == PROTOCOL_ICMP || p[9] == PROTOCOL_UDP) && length >= 8) {
        receiveAnswer(from, p[9], p[8], content, length);
    }
}

void Ip::poll() {
    if (!linked) return;
    pollDhcp();
    if (ownAddress == 0) return;
    pollTcp();
    pollQuestion();
}

void Ip::linkUp(const u8 address[6]) {
    copy(self, address, 6);
    for (Neighbour& n : neighbours) n.address = 0; /* may be another network */
    arpWanted = 0;
    linked = true;
    restartDhcp();
}

void Ip::linkDown(bool keepConnection) {
    linked = false;
    if (!keepConnection) dropAll();
}

bool Ip::leaveBorrowed() {
    for (Connection& c : connections) {
        if (c.inData == nullptr) continue;
        u8* other = kernelHeapAlloc(2 * BUFFER_SIZE, 4);
        if (other == nullptr) return false;
        u32 state = disableIrqReturnState();
        u8* old = c.inData; /* the network thread frees it when the connection ends */
        if (old != nullptr) {
            copy(other, old, 2 * BUFFER_SIZE);
            c.inData = other;
            c.outData = other + BUFFER_SIZE;
        }
        restoreIrqState(state);
        kernelHeapFree(old != nullptr ? old : other);
    }
    return true;
}

u32 Ip::address() { return linked ? ownAddress : 0; }

Ip::Status Ip::status() {
    Status s = {};
    copy(s.hardware, self, 6);
    s.packetsIn = packetsIn;
    s.bytesIn = bytesIn;
    s.packetsOut = packetsOut;
    s.bytesOut = bytesOut;
    s.address = address();
    if (s.address == 0) return s;
    s.mask = mask;
    s.router = router;
    s.nameServer = nameServer;
    s.leaseSeconds = (leaseMs - (Scheduler::currentTick() - leaseStart)) / 1000;
    return s;
}

bool Ip::neighbour(u32 index, u32* address, u8 hardware[6]) {
    if (index >= sizeof(neighbours) / sizeof(neighbours[0])) return false;
    *address = neighbours[index].address;
    copy(hardware, neighbours[index].hardware, 6);
    return true;
}
