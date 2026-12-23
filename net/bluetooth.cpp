/**
 * @file bluetooth.cpp
 * @brief Host side of the Bluetooth: HCI, L2CAP, ATT and GATT (API documented in bluetooth.h).
 *
 * Follows the Bluetooth Core Specification 5: Vol 4 part E (HCI) and Vol 3 parts A (L2CAP), F (ATT) and G (GATT).
 * @author Érick Radmann
 */

#include "bluetooth.h"
#include "bluetoothController.h"
#include "kernelLog.h"
#include "mutex.h"
#include "scheduler.h"
#include "semaphore.h"
#include "station.h"
#include "wifi.h"

/* first byte of the HCI packets */
#define PACKET_COMMAND 1
#define PACKET_DATA    2
#define PACKET_EVENT   4

#define COMMAND_DISCONNECT       0x0406
#define COMMAND_EVENT_MASK       0x0C01
#define COMMAND_RESET            0x0C03
#define COMMAND_OWN_ADDRESS      0x1009
#define COMMAND_LE_BUFFER_SIZE   0x2002
#define COMMAND_ANNOUNCE_SETUP   0x2006
#define COMMAND_ANNOUNCE_DATA    0x2008
#define COMMAND_ANNOUNCE_ANSWER  0x2009
#define COMMAND_ANNOUNCE         0x200A
#define COMMAND_SCAN_SETUP       0x200B
#define COMMAND_SCAN             0x200C
#define COMMAND_DATA_LENGTH      0x2022
#define COMMAND_FIRST_DATA_LENGTH 0x2024
#define ENDED_BY_USER            0x13

#define EVENT_DISCONNECTED       0x05
#define EVENT_COMMAND_COMPLETE   0x0E
#define EVENT_COMMAND_STATUS     0x0F
#define EVENT_PACKETS_SENT       0x13
#define EVENT_LE                 0x3E
#define EVENT_LE_CONNECTED       0x01
#define EVENT_LE_REPORT          0x02
#define EVENT_LE_UPDATED         0x03

#define CHANNEL_ATTRIBUTES 4u
#define CHANNEL_SIGNALS    5u
#define CHANNEL_SECURITY   6u

#define LINK_BYTES        251u /* longest radio packet */
#define LINK_TIME_US      2120u
#define ATTRIBUTES_MAX    (LINK_BYTES - 4) /* longest ATT message: with the L2CAP header it fits in one packet */
#define ATTRIBUTES_MIN    23u
#define INPUT_BYTES       1024u
#define ANSWER_MS         2000u
#define UNUSED_LINK_MS    20000u /* who connects and does not use the serial line must not keep others out */
#define CLOSE_MS          1000u
#define THREAD_PRIORITY   16u
#define THREAD_STACK      3072u

#define NAME_MAX_LENGTH   29u
#define SHORT_NAME        8 /* types of the fields of an announcement */
#define COMPLETE_NAME     9

/* Nordic UART service, 6E40000x-B5A3-F393-E0A9-E50E24DCCA9E: x = 1 service, 2 to the board, 3 from the board */
#define UART_ID(x) 0x9E, 0xCA, 0xDC, 0x24, 0x0E, 0xE5, 0xA9, 0xE0, 0x93, 0xF3, 0xA3, 0xB5, x, 0x00, 0x40, 0x6E
static const u8 uartService[16] = { UART_ID(1) };
static const u8 toBoard[16] = { UART_ID(2) };
static const u8 fromBoard[16] = { UART_ID(3) };

#define TYPE_SERVICE        0x2800
#define TYPE_CHARACTERISTIC 0x2803
#define TYPE_SUBSCRIPTION   0x2902
#define TYPE_DEVICE_NAME    0x2A00
#define PROPERTY_READ       0x02
#define PROPERTY_WRITE      0x08
#define PROPERTY_NOTIFY     0x10
#define NAME_HANDLE         3u
#define INPUT_HANDLE        6u
#define OUTPUT_HANDLE       8u
#define SUBSCRIPTION_HANDLE 9u

static const u8 genericService[2] = { 0x00, 0x18 };
static const u8 nameCharacteristic[] = { PROPERTY_READ, NAME_HANDLE, 0, TYPE_DEVICE_NAME & 0xFF, TYPE_DEVICE_NAME >> 8 };
static const u8 inputCharacteristic[] = { PROPERTY_WRITE, INPUT_HANDLE, 0, UART_ID(2) };
static const u8 outputCharacteristic[] = { PROPERTY_NOTIFY, OUTPUT_HANDLE, 0, UART_ID(3) };

static char ownName[NAME_MAX_LENGTH + 1];
static u8 subscription[2];

/**
 * @brief Entry of the table that the other side reads; its handle is the position, starting at 1.
 * @author Érick Radmann
 */
struct Attribute {
    u16 type;           /* 0 if it is a long one */
    const u8* longType;
    const u8* value;    /* nullptr if it cannot be read */
    u32 length;
    u32 lastOfGroup;    /* services: last handle that belongs to it */
};
static Attribute attributes[] = {
    { TYPE_SERVICE, nullptr, genericService, 2, 3 },
    { TYPE_CHARACTERISTIC, nullptr, nameCharacteristic, sizeof(nameCharacteristic), 0 },
    { TYPE_DEVICE_NAME, nullptr, (const u8*)ownName, 0, 0 },
    { TYPE_SERVICE, nullptr, uartService, 16, SUBSCRIPTION_HANDLE },
    { TYPE_CHARACTERISTIC, nullptr, inputCharacteristic, sizeof(inputCharacteristic), 0 },
    { 0, toBoard, nullptr, 0, 0 },
    { TYPE_CHARACTERISTIC, nullptr, outputCharacteristic, sizeof(outputCharacteristic), 0 },
    { 0, fromBoard, nullptr, 0, 0 },
    { TYPE_SUBSCRIPTION, nullptr, subscription, 2, 0 } };
#define ATTRIBUTE_COUNT (sizeof(attributes) / sizeof(attributes[0]))

/* attribute protocol */
#define ATT_ERROR            0x01
#define ATT_SIZE             0x02
#define ATT_FIND_INFORMATION 0x04
#define ATT_FIND_BY_VALUE    0x06
#define ATT_READ_BY_TYPE     0x08
#define ATT_READ             0x0A
#define ATT_READ_REST        0x0C
#define ATT_READ_BY_GROUP    0x10
#define ATT_WRITE            0x12
#define ATT_NOTIFICATION     0x1B
#define ATT_CONFIRMATION     0x1E
#define ATT_COMMAND_BIT      0x40
#define ERROR_HANDLE         0x01
#define ERROR_READ           0x02
#define ERROR_WRITE          0x03
#define ERROR_MALFORMED      0x04
#define ERROR_UNSUPPORTED    0x06
#define ERROR_OFFSET         0x07
#define ERROR_NOT_FOUND      0x0A
#define ERROR_LENGTH         0x0D

static volatile bool isOn, stopping, threadRunning;
static u8 ownAddress[6];

/* answer to the command being waited for */
static Semaphore answered;
static volatile u32 awaited; /* its code */
static u8 answer[16];

/* connection; written by the Bluetooth thread */
static volatile bool connected, subscribed;
static volatile u32 linkHandle;   /* handle given by the controller */
static u8 peer[6];
static volatile u32 linkNumber, accepted; /* connections so far, and the one that the shell is serving */
static u32 connectedAt, interval;
static volatile u32 messageMax;   /* bytes in an ATT message */
static u32 linkBytes;             /* what the controller takes in one packet */
static Mutex output;
static Semaphore room(0, 64);     /* packets that the controller can still hold */
static volatile u32 inFlight;     /* and those it holds */
static u8 message[4 + ATTRIBUTES_MAX]; /* L2CAP message being received */
static u32 messageHave;
static u8 input[INPUT_BYTES];     /* serial line */
static volatile u32 inputFirst, inputUsed, bytesIn, bytesOut;
static volatile bool owesAnswer;  /* the last write is answered only when there is room for another one */

static Bluetooth::Device* found;
static u32 foundCapacity;
static u32* volatile foundCount;  /* nullptr when nobody is searching */

/**
 * @brief Reads two bytes, the least significant first.
 * @param p bytes
 * @return number
 * @author Érick Radmann
 */
static inline u32 get16(const u8* p) { return p[0] | (u32)p[1] << 8; }

/**
 * @brief Writes two bytes, the least significant first.
 * @param p destination
 * @param value number
 * @author Érick Radmann
 */
static inline void put16(u8* p, u32 value) {
    p[0] = (u8)value;
    p[1] = (u8)(value >> 8);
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

/**
 * @brief Copies an address, which travels with the least significant byte first.
 * @param to receives it with the most significant byte first
 * @param from address in a packet
 * @author Érick Radmann
 */
static void copyAddress(u8 to[6], const u8* from) {
    for (u32 i = 0; i < 6; i++) to[i] = from[5 - i];
}

/* ---------------------------------------------------------------- commands */

/**
 * @brief Sends a command to the controller, without waiting for the answer.
 * @param code command
 * @param data its parameters
 * @param length bytes of data, up to 32
 * @return false if the controller did not take it
 * @author Érick Radmann
 */
static bool post(u32 code, const u8* data, u32 length) {
    u8 packet[4 + 32] = { PACKET_COMMAND, (u8)code, (u8)(code >> 8), (u8)length };
    copy(packet + 4, data, length);
    return BluetoothController::send(packet, 4 + length);
}

/**
 * @brief Sends a command and waits for the answer. Only for the shell thread.
 * @param code command
 * @param data its parameters
 * @param length bytes of data
 * @return true if the controller accepted it; its answer is in answer
 * @author Érick Radmann
 */
static bool command(u32 code, const u8* data = nullptr, u32 length = 0) {
    answered.take(0);
    awaited = code;
    bool ok = post(code, data, length) && answered.take(ANSWER_MS) && answer[0] == 0;
    awaited = 0;
    return ok;
}

/**
 * @brief Starts or stops announcing the board.
 * @param on true to start
 * @author Érick Radmann
 */
static void announce(bool on) {
    u8 value = on ? 1 : 0;
    post(COMMAND_ANNOUNCE, &value, 1);
}

/**
 * @brief Asks the controller to end the connection.
 * @author Érick Radmann
 */
static void hangUp() {
    u8 data[3] = { 0, 0, ENDED_BY_USER };
    put16(data, linkHandle);
    post(COMMAND_DISCONNECT, data, sizeof(data));
}

/* -------------------------------------------------------------- connection */

/**
 * @brief Sends a message to the other side.
 * @param channel L2CAP channel
 * @param data message, up to messageMax bytes
 * @param length its bytes
 * @author Érick Radmann
 */
static void sendMessage(u32 channel, const u8* data, u32 length) {
    MutexGuard guard(output);
    while (!room.take(100)) {
        if (!connected || stopping) return;
    }
    if (!connected) return room.give();
    static u8 packet[9 + ATTRIBUTES_MAX];
    packet[0] = PACKET_DATA;
    put16(packet + 1, linkHandle);
    put16(packet + 3, length + 4);
    put16(packet + 5, length);
    put16(packet + 7, channel);
    copy(packet + 9, data, length);
    u32 state = disableIrqReturnState();
    inFlight = inFlight + 1;
    restoreIrqState(state);
    BluetoothController::send(packet, 9 + length);
}

/**
 * @brief Counts packets that left the controller.
 * @param count packets
 * @author Érick Radmann
 */
static void packetsLeft(u32 count) {
    while (count-- > 0 && inFlight > 0) {
        u32 state = disableIrqReturnState();
        inFlight = inFlight - 1;
        restoreIrqState(state);
        room.give();
    }
}

/**
 * @brief Prepares for the next connection.
 * @author Érick Radmann
 */
static void forgetLink() {
    connected = subscribed = owesAnswer = false;
    subscription[0] = 0;
    messageHave = inputUsed = 0;
    messageMax = ATTRIBUTES_MIN;
    packetsLeft(inFlight);
}

/**
 * @brief Answers a request with an error.
 * @param request its code
 * @param handle attribute
 * @param code reason
 * @author Érick Radmann
 */
static void refuse(u8 request, u32 handle, u8 code) {
    u8 reply[5] = { ATT_ERROR, request, (u8)handle, (u8)(handle >> 8), code };
    sendMessage(CHANNEL_ATTRIBUTES, reply, sizeof(reply));
}

/**
 * @brief Tells whether an attribute has the type asked for.
 * @param a attribute
 * @param type type in a request
 * @param length its bytes, 2 or 16
 * @return true if it is the same
 * @author Érick Radmann
 */
static bool hasType(const Attribute& a, const u8* type, u32 length) {
    if (length == 2) return a.type != 0 && a.type == get16(type);
    return a.type == 0 && same(a.longType, type, 16);
}

/**
 * @brief Handles the requests that search the table and may be answered with several attributes of the same size.
 * @param m request, with at least 5 bytes; untrusted
 * @param length its bytes
 * @author Érick Radmann
 */
static void handleSearch(const u8* m, u32 length) {
    u32 first = get16(m + 1), last = get16(m + 3);
    if (first == 0 || first > last) return refuse(m[0], first, ERROR_HANDLE);
    u32 typeLength = m[0] == ATT_FIND_INFORMATION ? 0 : m[0] == ATT_FIND_BY_VALUE ? 2 : length - 5;
    bool valid = m[0] == ATT_FIND_INFORMATION ? length == 5
                 : m[0] == ATT_FIND_BY_VALUE  ? length >= 7 : typeLength == 2 || typeLength == 16;
    if (!valid) return refuse(m[0], first, ERROR_MALFORMED);

    u8 reply[ATTRIBUTES_MAX];
    u32 at = m[0] == ATT_FIND_BY_VALUE ? 1 : 2, itemLength = 0, max = messageMax;
    reply[0] = m[0] + 1;
    for (u32 handle = first; handle <= last && handle <= ATTRIBUTE_COUNT; handle++) {
        const Attribute& a = attributes[handle - 1];
        if (typeLength != 0 && !hasType(a, m + 5, typeLength)) continue;
        u8 item[4 + NAME_MAX_LENGTH]; /* the longest value of all */
        u32 size = 2;
        put16(item, handle);
        if (m[0] == ATT_FIND_INFORMATION) {
            if (a.type != 0) put16(item + 2, a.type);
            else copy(item + 2, a.longType, 16);
            size += a.type != 0 ? 2 : 16;
        } else if (m[0] == ATT_FIND_BY_VALUE) {
            if (a.length != length - 7 || a.value == nullptr || !same(a.value, m + 7, a.length)) continue;
            put16(item + 2, a.lastOfGroup != 0 ? a.lastOfGroup : handle);
            size += 2;
        } else {
            if (m[0] == ATT_READ_BY_GROUP) {
                if (a.type != TYPE_SERVICE) return refuse(m[0], first, 0x10); /* unsupported group */
                put16(item + 2, a.lastOfGroup);
                size += 2;
            }
            if (a.value == nullptr) {
                if (itemLength == 0) return refuse(m[0], handle, ERROR_READ);
                break;
            }
            u32 n = a.length;
            if (n > sizeof(item) - size) n = sizeof(item) - size;
            if (n > max - 2 - size) n = max - 2 - size;
            copy(item + size, a.value, n);
            size += n;
        }
        if (itemLength == 0) itemLength = size;
        if (size != itemLength || at + size > max) break;
        copy(reply + at, item, size);
        at += size;
    }
    if (itemLength == 0) return refuse(m[0], first, ERROR_NOT_FOUND);
    if (m[0] == ATT_FIND_INFORMATION) reply[1] = itemLength == 4 ? 1 : 2;
    else if (m[0] != ATT_FIND_BY_VALUE) reply[1] = (u8)itemLength;
    sendMessage(CHANNEL_ATTRIBUTES, reply, at);
}

/**
 * @brief Accepts bytes for the serial line. The answer waits until there is room for as many again.
 * @param data bytes; untrusted
 * @param length number of bytes
 * @author Érick Radmann
 */
static void keepInput(const u8* data, u32 length) {
    if (length > INPUT_BYTES - inputUsed) return refuse(ATT_WRITE, INPUT_HANDLE, ERROR_LENGTH); /* did not wait for the answer */
    u32 at = (inputFirst + inputUsed) % INPUT_BYTES;
    for (u32 i = 0; i < length; i++) input[(at + i) % INPUT_BYTES] = data[i];
    bytesIn = bytesIn + length;
    u32 state = disableIrqReturnState();
    inputUsed = inputUsed + length;
    owesAnswer = true;
    restoreIrqState(state);
}

/**
 * @brief Sends the answer to the last write, if it was waiting for room and there is some.
 * @author Érick Radmann
 */
static void answerWrite() {
    if (INPUT_BYTES - inputUsed < ATTRIBUTES_MAX) return;
    u32 state = disableIrqReturnState();
    bool mine = owesAnswer; /* the shell and the Bluetooth thread come here */
    owesAnswer = false;
    restoreIrqState(state);
    u8 reply = ATT_WRITE + 1;
    if (mine) sendMessage(CHANNEL_ATTRIBUTES, &reply, 1);
}

/**
 * @brief Handles a message of the attribute protocol.
 * @param m message; untrusted
 * @param length its bytes, at least 1
 * @author Érick Radmann
 */
static void handleAttributes(const u8* m, u32 length) {
    u8 request = m[0];
    if ((request & ATT_COMMAND_BIT) != 0 || request == ATT_CONFIRMATION) return;
    u32 handle = length >= 3 ? get16(m + 1) : 0;
    switch (request) {
        case ATT_SIZE: {
            if (length != 3) return refuse(request, 0, ERROR_MALFORMED);
            u32 largest = linkBytes - 4 < ATTRIBUTES_MAX ? linkBytes - 4 : ATTRIBUTES_MAX;
            u8 reply[3] = { ATT_SIZE + 1, (u8)largest, (u8)(largest >> 8) };
            sendMessage(CHANNEL_ATTRIBUTES, reply, sizeof(reply));
            messageMax = handle < ATTRIBUTES_MIN ? ATTRIBUTES_MIN : handle < largest ? handle : largest;
            return;
        }
        case ATT_FIND_INFORMATION:
        case ATT_FIND_BY_VALUE:
        case ATT_READ_BY_TYPE:
        case ATT_READ_BY_GROUP:
            if (length < 5) return refuse(request, 0, ERROR_MALFORMED);
            return handleSearch(m, length);
        case ATT_READ:
        case ATT_READ_REST: {
            if (length != (request == ATT_READ ? 3u : 5u)) return refuse(request, 0, ERROR_MALFORMED);
            if (handle == 0 || handle > ATTRIBUTE_COUNT) return refuse(request, handle, ERROR_HANDLE);
            const Attribute& a = attributes[handle - 1];
            if (a.value == nullptr) return refuse(request, handle, ERROR_READ);
            u32 from = request == ATT_READ ? 0 : get16(m + 3);
            if (from > a.length) return refuse(request, handle, ERROR_OFFSET);
            u8 reply[ATTRIBUTES_MAX];
            u32 n = a.length - from < messageMax - 1 ? a.length - from : messageMax - 1;
            reply[0] = request + 1;
            copy(reply + 1, a.value + from, n);
            return sendMessage(CHANNEL_ATTRIBUTES, reply, 1 + n);
        }
        case ATT_WRITE: {
            if (length < 3) return refuse(request, 0, ERROR_MALFORMED);
            if (handle == 0 || handle > ATTRIBUTE_COUNT) return refuse(request, handle, ERROR_HANDLE);
            if (handle == INPUT_HANDLE) return keepInput(m + 3, length - 3);
            if (handle != SUBSCRIPTION_HANDLE) return refuse(request, handle, ERROR_WRITE);
            if (length != 5) return refuse(request, handle, ERROR_LENGTH);
            subscription[0] = m[3] & 1;
            u8 reply = ATT_WRITE + 1;
            sendMessage(CHANNEL_ATTRIBUTES, &reply, 1);
            subscribed = subscription[0] != 0;
            return;
        }
        default:
            refuse(request, 0, ERROR_UNSUPPORTED);
    }
}

/**
 * @brief Handles a whole L2CAP message.
 * @param channel L2CAP channel
 * @param m message; untrusted
 * @param length its bytes
 * @author Érick Radmann
 */
static void handleMessage(u32 channel, const u8* m, u32 length) {
    if (length == 0) return;
    if (channel == CHANNEL_ATTRIBUTES) {
        handleAttributes(m, length);
    } else if (channel == CHANNEL_SECURITY && m[0] == 0x01) {
        static const u8 refusal[2] = { 0x05, 0x05 }; /* pairing failed: not supported */
        sendMessage(CHANNEL_SECURITY, refusal, sizeof(refusal));
    } else if (channel == CHANNEL_SIGNALS && length >= 4 && m[0] >= 0x14) {
        u8 reply[6] = { 0x01, m[1], 2, 0, 0, 0 }; /* command not understood */
        sendMessage(CHANNEL_SIGNALS, reply, sizeof(reply));
    }
}

/**
 * @brief Handles a data packet, joining the pieces of a message.
 * @param p packet, after its type
 * @param length its bytes
 * @author Érick Radmann
 */
static void handleData(const u8* p, u32 length) {
    if (length < 4 || !connected || (get16(p) & 0xFFF) != linkHandle || get16(p + 2) != length - 4) return;
    if ((p[1] >> 4 & 3) != 1) messageHave = 0; /* first piece */
    p += 4;
    length -= 4;
    if (length > sizeof(message) - messageHave) {
        messageHave = 0;
        return;
    }
    copy(message + messageHave, p, length);
    messageHave += length;
    if (messageHave < 4 || messageHave < 4 + get16(message)) return;
    messageHave = 0;
    handleMessage(get16(message + 2), message + 4, get16(message));
}

/**
 * @brief Asks for a faster connection: the first one is slow to save batteries.
 * @author Érick Radmann
 */
static void askSpeed() {
    u8 size[6];
    put16(size, linkHandle);
    put16(size + 2, LINK_BYTES);
    put16(size + 4, LINK_TIME_US);
    post(COMMAND_DATA_LENGTH, size, sizeof(size));
    /* connection parameter update: 7.5 to 15 ms, no pauses, lost after 5 s */
    static const u8 request[] = { 0x12, 1, 8, 0, 6, 0, 12, 0, 0, 0, 0xF4, 1 };
    sendMessage(CHANNEL_SIGNALS, request, sizeof(request));
}

/**
 * @brief Adds an announcement to the list of devices.
 * @param p report of the controller, after the number of reports
 * @param length its bytes
 * @author Érick Radmann
 */
static void handleReport(const u8* p, u32 length) {
    u32* count = foundCount;
    if (count == nullptr || length < 10 || p[8] + 10u > length) return;
    u8 address[6];
    copyAddress(address, p + 2);
    u32 i = 0;
    while (i < *count && !same(found[i].address, address, 6)) i++;
    if (i == foundCapacity) return;
    Bluetooth::Device& d = found[i];
    s8 rssi = (s8)p[9 + p[8]];
    if (i == *count) {
        copy(d.address, address, 6);
        d.randomAddress = (p[1] & 1) != 0;
        d.rssi = rssi;
        d.name[0] = '\0';
        *count = i + 1;
    }
    if (rssi > d.rssi) d.rssi = rssi;
    const u8* data = p + 9;
    for (u32 at = 0; at + 1 < p[8] && data[at] != 0 && at + 1 + data[at] <= p[8]; at += 1 + data[at]) {
        if (data[at + 1] != SHORT_NAME && data[at + 1] != COMPLETE_NAME) continue;
        u32 n = data[at] - 1u;
        if (n > sizeof(d.name) - 1) n = sizeof(d.name) - 1;
        /* names come from strangers: keep control characters away from the terminal */
        for (u32 k = 0; k < n; k++) {
            u8 c = data[at + 2 + k];
            d.name[k] = c < ' ' || c == 0x7F ? '?' : (char)c;
        }
        d.name[n] = '\0';
    }
}

/**
 * @brief Handles an event of the controller.
 * @param code event
 * @param p its parameters
 * @param length bytes of p
 * @author Érick Radmann
 */
static void handleEvent(u32 code, const u8* p, u32 length) {
    if (code == EVENT_COMMAND_COMPLETE && length >= 4) {
        if (get16(p + 1) != awaited) return;
        for (u32 i = 0; i < sizeof(answer); i++) answer[i] = i + 3 < length ? p[3 + i] : 0;
        answered.give();
    } else if (code == EVENT_COMMAND_STATUS && length >= 4) {
        if (get16(p + 2) != awaited) return;
        answer[0] = p[0];
        answered.give();
    } else if (code == EVENT_PACKETS_SENT && length >= 1) {
        for (u32 i = 0; i < p[0] && 5 + 4 * i <= length; i++) packetsLeft(get16(p + 3 + 4 * i));
    } else if (code == EVENT_DISCONNECTED && length >= 4) {
        if (connected) KernelLog::Line("bluetooth") << "connection ended";
        forgetLink();
        announce(true);
    } else if (code == EVENT_LE && length >= 2 && p[0] == EVENT_LE_REPORT) {
        if (p[1] == 1) handleReport(p + 2, length - 2); /* this controller sends one at a time */
    } else if (code == EVENT_LE && length >= 19 && p[0] == EVENT_LE_CONNECTED) {
        if (p[1] != 0) return announce(true);
        forgetLink();
        bytesIn = bytesOut = 0;
        linkHandle = get16(p + 2) & 0xFFF;
        copyAddress(peer, p + 6);
        interval = get16(p + 12);
        connectedAt = Scheduler::currentTick();
        linkNumber = linkNumber + 1;
        connected = true;
        KernelLog::Line("bluetooth") << "a device connected";
        askSpeed();
    } else if (code == EVENT_LE && length >= 10 && p[0] == EVENT_LE_UPDATED && p[1] == 0) {
        interval = get16(p + 4);
    }
}

/**
 * @brief Bluetooth thread: handles what comes from the controller.
 * @author Érick Radmann
 */
static void run(void*) {
    static u8 packet[BluetoothController::PACKET_MAX];
    while (!stopping) {
        u32 length = BluetoothController::receive(packet, 100);
        if (length >= 3 && packet[0] == PACKET_EVENT && packet[2] == length - 3) handleEvent(packet[1], packet + 3, length - 3);
        else if (length > 0 && packet[0] == PACKET_DATA) handleData(packet + 1, length - 1);
        if (!connected) continue;
        answerWrite();
        if (!subscribed && Scheduler::currentTick() - connectedAt > UNUSED_LINK_MS) {
            connectedAt = Scheduler::currentTick();
            hangUp();
        }
    }
    threadRunning = false;
}

/* --------------------------------------------------------------------- API */

/**
 * @brief Prepares the controller and starts announcing the board.
 * @return false if it refused a command
 * @author Érick Radmann
 */
static bool configure() {
    static const u8 events[8] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x1F, 0x00, 0x20 };
    if (!command(COMMAND_RESET) || !command(COMMAND_EVENT_MASK, events, sizeof(events))) return false;
    if (!command(COMMAND_OWN_ADDRESS)) return false;
    copyAddress(ownAddress, answer + 1);
    if (!command(COMMAND_LE_BUFFER_SIZE)) return false;
    linkBytes = get16(answer + 1);
    if (linkBytes < ATTRIBUTES_MIN + 4) return false;
    for (u32 i = 0; i < answer[3]; i++) room.give();

    u8 size[4];
    put16(size, LINK_BYTES);
    put16(size + 2, LINK_TIME_US);
    if (!command(COMMAND_FIRST_DATA_LENGTH, size, sizeof(size))) return false;

    u8 setup[15] = { 160, 0, 240, 0 }; /* every 100 to 150 ms; anybody may connect */
    setup[13] = 7;                     /* on the three channels */
    if (!command(COMMAND_ANNOUNCE_SETUP, setup, sizeof(setup))) return false;
    u8 data[32] = { 21, 2, 1, 6, 17, 7, UART_ID(1) }; /* general discovery, only low energy; the service */
    if (!command(COMMAND_ANNOUNCE_DATA, data, sizeof(data))) return false;
    u32 nameLength = attributes[NAME_HANDLE - 1].length;
    for (u8& b : data) b = 0;
    data[0] = (u8)(nameLength + 2);
    data[1] = (u8)(nameLength + 1);
    data[2] = COMPLETE_NAME;
    copy(data + 3, (const u8*)ownName, nameLength);
    if (!command(COMMAND_ANNOUNCE_ANSWER, data, sizeof(data))) return false;
    u8 on = 1;
    return command(COMMAND_ANNOUNCE, &on, 1);
}

const char* Bluetooth::start(const char* name) {
    if (isOn) return nullptr;
    u32 length = 0;
    while (name[length] != '\0' && length < NAME_MAX_LENGTH) length++;
    copy((u8*)ownName, (const u8*)name, length);
    ownName[length] = '\0';
    attributes[NAME_HANDLE - 1].length = length;

    if (!Station::suspend()) return "the Wi-Fi did not stop";
    Wifi::stop();
    const char* problem = BluetoothController::start();
    if (problem == nullptr) {
        room = Semaphore(0, 64);
        inFlight = 0;
        forgetLink();
        stopping = false;
        threadRunning = Scheduler::createThread("bluetooth", run, nullptr, THREAD_PRIORITY, THREAD_STACK, CORE_PRO, true, true) > 0;
        isOn = true;
        if (threadRunning && configure()) return nullptr;
        problem = threadRunning ? "the controller refused a command" : "out of memory";
        stop();
        return problem;
    }
    Station::resume();
    return problem;
}

void Bluetooth::stop() {
    if (!isOn) return;
    isOn = false;
    accepted = linkNumber;
    close();
    stopping = true;
    while (threadRunning) Scheduler::sleepTicks(1);
    BluetoothController::stop();
    connected = subscribed = false;
    Station::resume();
}

const char* Bluetooth::scan(Device* devices, u32 capacity, u32* count, u32 milliseconds, bool (*proceed)(u32)) {
    *count = 0;
    found = devices;
    foundCapacity = capacity;
    u8 setup[7] = { 0, 96, 0, 48, 0, 0, 0 }; /* only listens, 30 of every 60 ms: announcing goes on */
    u8 on[2] = { 1, 0 }, off[2] = { 0, 0 };
    if (!command(COMMAND_SCAN_SETUP, setup, sizeof(setup))) return "the controller refused the search";
    foundCount = count;
    bool ok = command(COMMAND_SCAN, on, sizeof(on));
    for (u32 waited = 0; ok && waited < milliseconds && proceed(50); waited += 50) {}
    command(COMMAND_SCAN, off, sizeof(off));
    foundCount = nullptr;
    return ok ? nullptr : "the controller refused the search";
}

Bluetooth::Status Bluetooth::status() {
    Status s = { isOn, connected, isOpen(), {}, {}, interval * 1250, messageMax - 3, bytesOut, bytesIn };
    copy(s.address, ownAddress, 6);
    copy(s.peer, peer, 6);
    return s;
}

bool Bluetooth::accept() {
    if (!connected || !subscribed || accepted == linkNumber) return false;
    accepted = linkNumber;
    return true;
}

bool Bluetooth::isOpen() { return isOn && connected && subscribed && accepted == linkNumber; }

bool Bluetooth::read(char* c) {
    if (inputUsed == 0 || !isOpen()) return false;
    *c = (char)input[inputFirst];
    u32 state = disableIrqReturnState();
    inputFirst = (inputFirst + 1) % INPUT_BYTES;
    if (inputUsed > 0) inputUsed = inputUsed - 1; /* the connection may have just ended */
    restoreIrqState(state);
    if (owesAnswer) answerWrite();
    return true;
}

void Bluetooth::write(const u8* data, u32 length) {
    while (length > 0 && isOpen()) {
        u8 packet[ATTRIBUTES_MAX] = { ATT_NOTIFICATION, OUTPUT_HANDLE, 0 };
        u32 n = length < messageMax - 3 ? length : messageMax - 3;
        copy(packet + 3, data, n);
        sendMessage(CHANNEL_ATTRIBUTES, packet, 3 + n);
        bytesOut = bytesOut + n;
        data += n;
        length -= n;
    }
}

void Bluetooth::close() {
    u32 mine = accepted; /* another connection may come at any time */
    for (u32 waited = 0; connected && linkNumber == mine && inFlight > 0 && waited < CLOSE_MS; waited++) Scheduler::sleepTicks(1);
    if (connected && linkNumber == mine) hangUp();
    for (u32 waited = 0; connected && linkNumber == mine && waited < CLOSE_MS; waited++) Scheduler::sleepTicks(1);
}
