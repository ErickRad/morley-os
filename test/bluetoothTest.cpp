/**
 * @file bluetoothTest.cpp
 * @brief The Bluetooth protocols on the PC: a normal connection, and then malformed packets, because anybody near the
 * board can send them.
 * @author Érick Radmann
 */

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector> /* also the first in the command line: it does not work after host.h */
#include "../net/bluetooth.cpp"

typedef std::vector<u8> Bytes;
static std::vector<Bytes> sentPackets;

/* one thread, and no hardware */
extern "C" u32 disableIrqReturnState() { return 0; }
extern "C" void restoreIrqState(u32) {}
bool Semaphore::take(u32) {
    if (count == 0) return false;
    count = count - 1;
    return true;
}
void Semaphore::give() { if (count < limit) count = count + 1; }
u32 Scheduler::currentTick() { return 0; }
void Scheduler::sleepTicks(u32) {}
s32 Scheduler::createThread(const char*, ThreadEntryFunc, void*, u32, u32, u32, bool, bool) { return 1; }
bool Station::suspend() { return true; }
void Station::resume() {}
void Wifi::stop() {}
const char* BluetoothController::start() { return nullptr; }
void BluetoothController::stop() {}
u32 BluetoothController::receive(u8*, u32) { return 0; }
bool BluetoothController::send(const u8* packet, u32 length) {
    sentPackets.push_back(Bytes(packet, packet + length));
    return true;
}
KernelLog::Line::Line(const char*, Level) {}
KernelLog::Line::~Line() {}
KernelLog::Line& KernelLog::Line::operator<<(const char*) { return *this; }
KernelLog::Line& KernelLog::Line::operator<<(u32) { return *this; }

/**
 * @brief Delivers an event, in memory of the exact size, so reading too far is noticed.
 * @param code event
 * @param data its parameters
 * @author Érick Radmann
 */
static void event(u32 code, const Bytes& data) { handleEvent(code, data.data(), (u32)data.size()); }

/**
 * @brief Delivers a message of the attribute protocol.
 * @param m message
 * @return the answer, without the headers; empty if there was none
 * @author Érick Radmann
 */
static Bytes ask(const Bytes& m) {
    Bytes p = { (u8)linkHandle, 0x20, (u8)(m.size() + 4), 0, (u8)m.size(), 0, CHANNEL_ATTRIBUTES, 0 };
    p.insert(p.end(), m.begin(), m.end());
    sentPackets.clear();
    handleData(p.data(), (u32)p.size());
    if (sentPackets.empty()) return {};
    packetsLeft(1);
    return Bytes(sentPackets[0].begin() + 9, sentPackets[0].end());
}

/**
 * @brief Connects a device.
 * @author Érick Radmann
 */
static void connectDevice() { event(EVENT_LE, { 1, 0, 1, 0, 1, 0, 1, 2, 3, 4, 5, 6, 24, 0, 0, 0, 0xF4, 1, 0 }); }

/**
 * @brief Follows a client that finds the serial line and uses it.
 * @author Érick Radmann
 */
static void normalUse() {
    linkBytes = 251;
    for (u32 i = 0; i < 8; i++) room.give();
    strcpy(ownName, "morley");
    attributes[NAME_HANDLE - 1].length = 6;
    connectDevice();
    assert(connected && peer[0] == 6 && !Bluetooth::accept());
    packetsLeft(8);

    assert(ask({ 0x02, 0x05, 0x02 }) == Bytes({ 0x03, 247, 0 }) && messageMax == 247);
    Bytes services = ask({ 0x10, 1, 0, 0xFF, 0xFF, 0x00, 0x28 });
    assert(services == Bytes({ 0x11, 6, 1, 0, 3, 0, 0x00, 0x18 })); /* the other one has another size */
    services = ask({ 0x10, 4, 0, 0xFF, 0xFF, 0x00, 0x28 });
    assert(services.size() == 22 && services[1] == 20 && services[4] == 9 && !memcmp(&services[6], uartService, 16));
    assert(ask({ 0x10, 10, 0, 0xFF, 0xFF, 0x00, 0x28 }) == Bytes({ 1, 0x10, 10, 0, ERROR_NOT_FOUND }));
    Bytes byValue = { 0x06, 1, 0, 0xFF, 0xFF, 0x00, 0x28 };
    byValue.insert(byValue.end(), uartService, uartService + 16);
    assert(ask(byValue) == Bytes({ 0x07, 4, 0, 9, 0 }));
    Bytes lines = ask({ 0x08, 4, 0, 9, 0, 0x03, 0x28 });
    assert(lines.size() == 2 + 2 * 21 && lines[1] == 21 && lines[2] == 5 && lines[5] == 6 && lines[23] == 7);
    assert(ask({ 0x04, 9, 0, 9, 0 }) == Bytes({ 0x05, 1, 9, 0, 0x02, 0x29 }));
    assert(ask({ 0x0A, 3, 0 }) == Bytes({ 0x0B, 'm', 'o', 'r', 'l', 'e', 'y' }));
    assert(ask({ 0x0C, 3, 0, 4, 0 }) == Bytes({ 0x0D, 'e', 'y' }));
    assert(ask({ 0x12, 3, 0, 1 }) == Bytes({ 1, 0x12, 3, 0, ERROR_WRITE }));
    assert(ask({ 0x0A, 6, 0 }) == Bytes({ 1, 0x0A, 6, 0, ERROR_READ }));

    isOn = true;
    assert(!Bluetooth::isOpen());
    assert(ask({ 0x12, 9, 0, 1, 0 }) == Bytes({ 0x13 }));
    assert(!Bluetooth::isOpen() && Bluetooth::accept() && !Bluetooth::accept() && Bluetooth::isOpen());

    /* the client writes more than the board reads: the last answer must wait */
    Bytes block(3 + 244, 'x');
    block[0] = 0x12, block[1] = 6, block[2] = 0;
    for (u32 i = 0; i < 4; i++) {
        assert(ask(block).empty());
        answerWrite();
        assert(sentPackets.size() == (i < 3 ? 1 : 0));
        packetsLeft(1);
    }
    char c;
    u32 have = 0;
    while (Bluetooth::read(&c) && c == 'x') have++;
    assert(have == 4 * 244 && sentPackets.size() == 1 && sentPackets[0].back() == 0x13);
    packetsLeft(1);

    sentPackets.clear();
    Bytes text(500, 'y');
    Bluetooth::write(text.data(), (u32)text.size());
    assert(sentPackets.size() == 3 && sentPackets[0].size() == 9 + 247 && sentPackets[2].size() == 9 + 3 + 12);
    packetsLeft(3);

    event(EVENT_DISCONNECTED, { 0, 1, 0, 0x13 });
    assert(!Bluetooth::isOpen() && sentPackets.back()[1] == (COMMAND_ANNOUNCE & 0xFF));
    connectDevice();
    ask({ 0x12, 9, 0, 1, 0 });
    assert(connected && subscribed && !Bluetooth::isOpen() && Bluetooth::accept()); /* the old session does not get it */
}

/**
 * @brief Delivers random packets, many of them almost right.
 * @author Érick Radmann
 */
static void malformed() {
    static Bluetooth::Device devices[4];
    static u32 count;
    found = devices;
    foundCapacity = 4;
    foundCount = &count;
    static const u8 requests[] = { 0x02, 0x04, 0x06, 0x08, 0x0A, 0x0C, 0x10, 0x12, 0x1E, 0x52 };
    for (u32 i = 0; i < 400000; i++) {
        Bytes data(rand() % (rand() % 4 == 0 ? 256 : 24));
        for (u8& b : data) b = (u8)(rand() % 3 == 0 ? rand() : rand() % 12);
        if (!connected && i % 64 == 0) connectDevice();
        u32 kind = rand() % 4;
        if (kind == 0) {
            static const u8 codes[] = { 0x05, 0x0E, 0x0F, 0x13, 0x3E, 0x3E, 0x3E };
            event(codes[rand() % 7], data);
        } else if (kind == 1) {
            handleData(data.data(), (u32)data.size());
        } else {
            if (data.size() > 0) data[0] = requests[rand() % sizeof(requests)];
            if (data.size() > ATTRIBUTES_MAX) data.resize(ATTRIBUTES_MAX);
            if (data.size() > 2 && rand() % 2) data[2] = 0;
            ask(data);
        }
        char c;
        if (rand() % 2) while (Bluetooth::read(&c)) {}
        answerWrite();
        packetsLeft(8);
        assert(inputUsed <= INPUT_BYTES && messageMax >= ATTRIBUTES_MIN && messageMax <= ATTRIBUTES_MAX && count <= 4);
    }
    assert(count > 0);
}

/**
 * @brief Runs every check.
 * @return 0; a failed check aborts
 * @author Érick Radmann
 */
int main() {
    normalUse();
    malformed();
    puts("bluetooth: ok");
}
