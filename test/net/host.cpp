/**
 * @file host.cpp
 * @brief Runs Morley's network code on the PC, with a socket in place of the radio.
 *
 * usage: host SOCKET NAME PASSWORD echo|ssh|client|web [persistent]
 * The client app runs the lines of its input, see runClient. The web app also echoes on port 22.
 * Each message on the socket is a channel byte followed by an 802.11 frame.
 * @author Érick Radmann
 */
/* the real file supplies parseBeacon; what touches the hardware is renamed and never called */
#define start hardwareStart
#define ownAddress hardwareAddress
#define tune hardwareTune
#define listenTo hardwareListenTo
#define receive hardwareReceive
#define transmit hardwareTransmit
#define wait hardwareWait
#define wake hardwareWake
#define stop hardwareStop
#include "../../net/wifi.cpp"
#undef start
#undef ownAddress
#undef tune
#undef listenTo
#undef receive
#undef transmit
#undef wait
#undef wake
#undef stop

/** Same class, with the names Station uses. */
struct Radio {
    static const char* start() asm("_ZN4Wifi5startEv");
    static void ownAddress(u8*) asm("_ZN4Wifi10ownAddressEPh");
    static void tune(u32) asm("_ZN4Wifi4tuneEj");
    static void listenTo(const u8*) asm("_ZN4Wifi8listenToEPKh");
    static bool receive(Wifi::FrameFn) asm("_ZN4Wifi7receiveEPFvPhjaE");
    static bool transmit(u8*, u32) asm("_ZN4Wifi8transmitEPhj");
    static void wait(u32) asm("_ZN4Wifi4waitEj");
    static void wake() asm("_ZN4Wifi4wakeEv");
};

#include "bluetooth.h"
#include "dns.h"
#include "gpioDriver.h"
#include "hardware.h"
#include "ip.h"
#include "kernelHeap.h"
#include "monocypher.h"
#include "persist.h"
#include "random.h"
#include "sha1.h"
#include "sshServer.h"
#include "station.h"
#include "uartDriver.h"
#include "vfs.h"
#include "web.h"

static int radio;
static u32 channel;
static u32 saves;
static pthread_mutex_t core = PTHREAD_MUTEX_INITIALIZER; /* one thread runs at a time, as on one core */

const char* Radio::start() { return nullptr; }
void Radio::ownAddress(u8* address) { memcpy(address, "\x24\x6f\x28\x01\x02\x03", 6); }
void Radio::tune(u32 c) { channel = c; }
void Radio::listenTo(const u8*) {}
void Radio::wait(u32) { Scheduler::sleepTicks(1); }
void Radio::wake() {}
/* only the real radio uses these */
bool Semaphore::take(u32) { return false; }
void Semaphore::give() {}
void Interrupts::enable(u32) {}
void Interrupts::disable(u32) {}
const char* RadioModule::load() { return nullptr; }
void Interrupts::attach(u32, InterruptHandler, void*) {}

bool Radio::receive(Wifi::FrameFn handler) {
    u8 message[2048];
    ssize_t n = recv(radio, message, sizeof(message), MSG_DONTWAIT);
    if (n == 0) exit(0);
    if (n < 1) return false;
    /* an exact copy on the heap, so that the address sanitizer sees any access past the end */
    u8* frame = (u8*)malloc((size_t)n);
    memcpy(frame, message + 1, (size_t)n - 1);
    if (message[0] == channel) handler(frame, (u32)n - 1, -40);
    free(frame);
    return true;
}

bool Radio::transmit(u8* frame, u32 length) {
    u8 message[2048];
    message[0] = (u8)channel;
    memcpy(message + 1, frame, length);
    memset(frame + length, 0xEE, 4); /* room for the checksum */
    frame[1] |= 0x08;
    return send(radio, message, length + 1, 0) > 0;
}

extern "C" s32 windowedCallAsm(u32, u32) { return 0; }
/* only one thread runs at a time: locks have nothing to do */
extern "C" u32 disableIrqReturnState() { return 0; }
extern "C" void restoreIrqState(u32) {}
extern "C" void spinlockAcquireAsm(volatile u32*) {}
extern "C" void spinlockReleaseAsm(volatile u32*) {}
u32 ClockDriver::micros() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u32)(t.tv_sec * 1000000 + t.tv_nsec / 1000);
}
u8* kernelHeapAlloc(u32 size, u32) { return (u8*)malloc(size); }
u8* kernelHeapBorrow(u32 size) { return (u8*)malloc(size); }
bool kernelHeapResize(u8*, u32) { return false; }
void kernelHeapFree(u8* p) { free(p); }

u32 Scheduler::currentTick() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (u32)(t.tv_sec * 1000 + t.tv_nsec / 1000000) + 0xFFFFF000u; /* the counter also wraps around */
}
void Scheduler::sleepTicks(u32 ticks) {
    pthread_mutex_unlock(&core);
    usleep(ticks * 1000);
    pthread_mutex_lock(&core);
}
void Scheduler::yield() { sleepTicks(1); }
s32 Scheduler::createThread(const char*, ThreadEntryFunc entry, void*, u32, u32, u32, bool, bool) {
    pthread_t thread;
    pthread_create(&thread, nullptr, [](void* f) -> void* {
        pthread_mutex_lock(&core);
        ((ThreadEntryFunc)f)(nullptr);
        return nullptr;
    }, (void*)entry);
    return 1;
}

KernelLog::Line::Line(const char* subsystem, Level) { printf("%s: ", subsystem); }
KernelLog::Line::~Line() { printf("\n"); }
KernelLog::Line& KernelLog::Line::operator<<(const char* text) { printf("%s", text); return *this; }
KernelLog::Line& KernelLog::Line::operator<<(u32 value) { printf("%u", value); return *this; }

bool UartDriver::tryGetChar(char*) { return false; }
void UartDriver::putRaw(u8) {}
void UartDriver::setMuted(bool) {}
Persist::Result Persist::save() {
    saves++;
    return Result::Ok;
}

void Random::noise(u8 out[32]) { (void)!getrandom(out, 32, 0); }
void Random::init(const u8*, u32, u8 next[32]) { noise(next); }
void Random::fill(u8* out, u32 length) { (void)!getrandom(out, length, 0); }

/**
 * @brief Stands in for the shell: "big" prints a lot, anything else repeats its input until Ctrl+D.
 * @author Érick Radmann
 */
static u32 session(const char* command, bool) {
    if (command != nullptr && strcmp(command, "big") == 0) {
        for (u32 i = 0; i < 50000 && SshServer::isOpen(); i++) {
            char line[16];
            snprintf(line, sizeof(line), "%u\n", i);
            for (char* p = line; *p != '\0'; p++) SshServer::putChar(*p);
        }
        return 0;
    }
    if (command != nullptr && strcmp(command, "saves") == 0) {
        SshServer::putChar((char)('0' + saves));
        return 0;
    }
    while (SshServer::isOpen()) {
        char c;
        if (!SshServer::tryGetChar(&c)) Scheduler::yield();
        else if (c == 4) break;
        else SshServer::putChar(c);
    }
    return 7;
}

/**
 * @brief Asks something and waits for the answer.
 * @param q question
 * @param ms time limit
 * @return the answer
 * @author Érick Radmann
 */
static Ip::Answer ask(Ip::Question* q, u32 ms) {
    Ip::ask(q);
    for (u32 i = 0; i < ms && q->answer == Ip::Answer::Waiting; i++) Scheduler::sleepTicks(1);
    Ip::giveUp();
    return q->answer;
}

/**
 * @brief Runs one line of the client app and prints the result.
 *
 * ping ADDRESS HOPS SIZE | name NAME | get ADDRESS PORT | put ADDRESS PORT SIZE | fuzz COUNT; addresses in hexadecimal
 * @param line line
 * @author Érick Radmann
 */
static void runClient(const char* line) {
    static const char* const answers[] = { "waiting", "arrived", "expired", "unreachable" };
    static const char* const dials[] = { "waiting", "open", "refused", "no answer" };
    u8 data[1400], reply[Dns::MESSAGE_MAX];
    for (u32 i = 0; i < sizeof(data); i++) data[i] = (u8)i;
    u32 address, a, b = 0;
    char name[300];
    if (sscanf(line, "ping %x %u %u", &address, &a, &b) == 3) {
        Ip::Question q = { address, false, 7, a, data, b, reply, sizeof(reply) };
        Ip::Answer answer = ask(&q, 1500);
        printf("ping: %s from %08x, %u bytes, %s\n", answers[(u32)answer], q.from, q.replyLength,
               answer != Ip::Answer::Arrived || memcmp(reply, data, q.replyLength) == 0 ? "same" : "different");
    } else if (sscanf(line, "name %299s", name) == 1) {
        u32 length = Dns::question(name, 0x1234, data);
        Ip::Question q = { Ip::status().nameServer, true, Dns::PORT, 64, data, length, reply, sizeof(reply) };
        Ip::Answer answer = length == 0 ? Ip::Answer::Waiting : ask(&q, 1500);
        const char* problem = answer != Ip::Answer::Arrived ? "no answer" : Dns::answer(reply, q.replyLength, 0x1234, &address);
        if (problem != nullptr) printf("name: %s\n", problem);
        else printf("name: %08x\n", address);
    } else if (sscanf(line, "%3s %x %u %u", name, &address, &a, &b) >= 3) {
        Connection* link;
        while ((link = Ip::dial(address, a)) == nullptr) Scheduler::yield();
        while (Ip::dialState(link) == Ip::Dial::Waiting) Scheduler::yield();
        u32 count = 0, sum = 0;
        for (u32 left = b; left > 0 && Ip::isOpen(link); left -= left < sizeof(data) ? left : sizeof(data)) {
            Ip::write(link, data, left < sizeof(data) ? left : sizeof(data));
        }
        while (name[0] == 'g' && Ip::isOpen(link)) {
            char c;
            if (!Ip::read(link, &c)) Scheduler::yield();
            else sum = sum * 31 + (u8)c, count++;
        }
        Ip::Dial result = Ip::dialState(link);
        Ip::close(link);
        printf("%s: %s, %u bytes, sum %u\n", name, dials[(u32)result], count, sum);
    } else if (sscanf(line, "both %x %u %u", &address, &a, &b) == 3) { /* two pages at the same time, and no room for a third */
        Connection* links[2];
        u32 count[2] = {}, sum[2] = {};
        for (u32 i = 0; i < 2; i++) {
            while ((links[i] = Ip::dial(address, i == 0 ? a : b)) == nullptr) Scheduler::yield();
        }
        bool third = Ip::dial(address, a) != nullptr;
        for (Connection* l : links) {
            while (Ip::dialState(l) == Ip::Dial::Waiting) Scheduler::yield();
        }
        while (Ip::isOpen(links[0]) || Ip::isOpen(links[1])) {
            bool any = false;
            for (u32 i = 0; i < 2; i++) {
                char c;
                if (!Ip::read(links[i], &c)) continue;
                sum[i] = sum[i] * 31 + (u8)c;
                count[i]++;
                any = true;
            }
            if (!any) Scheduler::yield();
        }
        for (Connection* l : links) Ip::close(l);
        printf("both: %u bytes, sum %u, %u bytes, sum %u, third %s\n", count[0], sum[0], count[1], sum[1], third ? "open" : "refused");
    } else if (sscanf(line, "fuzz %u", &a) == 1) { /* damaged DNS answers: the address sanitizer watches */
        static const u8 good[] = "\x12\x34\x81\x80\0\1\0\2\0\0\0\0\3www\1a\0\0\1\0\1\xC0\x0C\0\5\0\1\0\0\0\1\0\4\1b\xC0\x10"
                                 "\xC0\x0C\0\1\0\1\0\0\0\1\0\4\1\2\3\4";
        bool valid = Dns::answer(good, sizeof(good) - 1, 0x1234, &address) == nullptr;
        printf("fuzz: %s %08x\n", valid ? "good" : "bad", address);
        for (u32 i = 0; i < a; i++) {
            u32 length = rand() % 8 == 0 ? rand() % sizeof(good) : sizeof(good) - 1;
            u8* copy = (u8*)malloc(length);
            memcpy(copy, good, length);
            for (u32 n = rand() % 4; n > 0 && length > 2; n--) copy[2 + rand() % (length - 2)] = (u8)(rand() % 3 == 0 ? 0xFF : rand());
            Dns::answer(copy, length, 0x1234, &address);
            free(copy);
        }
        puts("fuzz: done");
    }
}

static u32 levels; /* outputs that are on */
bool GpioDriver::isOutputCapable(u32 pin) { return pin < 34; }
void GpioDriver::write(u32 pin, bool high) {
    levels = high ? levels | 1u << pin : levels & ~(1u << pin);
    printf("pin %u = %u\n", pin, high);
}
bool GpioDriver::read(u32 pin) { return pin < 32 && (levels >> pin & 1) != 0; }
bool readAnalogPin(u32 pin, u32* raw, u32* millivolts) {
    *raw = pin * 10;
    *millivolts = pin * 20;
    return pin != 37;
}
s32 chipTemperature() { return -1; }
const char* setPwm(u32 pin, u32 hertz, u32 permille) {
    printf("wave %u %u %u\n", pin, hertz, permille);
    return hertz == 7 ? "no channel" : nullptr;
}
Bluetooth::Status Bluetooth::status() { return {}; }
u32 kernelHeapFreeBytes() { return 1000; }
u32 kernelHeapUsedBytes() { return 24; }
bool Scheduler::snapshotThread(u32 slot, Thread* t) {
    *t = {};
    t->name = "one";
    return slot == 3;
}

static Connection* served; /* client being served */

/**
 * @brief Runs the network code of Morley against the software access point of netTests.py.
 * @param argc number of arguments
 * @param argv 1: descriptor of the radio, 3: network password, may be empty; the others choose the test
 * @return 0, or the error of the test
 * @author Érick Radmann
 */
int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    pthread_mutex_lock(&core);
    radio = atoi(argv[1]);
    u8 key[32];
    bool secured = argv[3][0] != '\0';
    wpaPasswordKey(argv[3], (u32)strlen(argv[3]), argv[2], (u32)strlen(argv[2]), key);
    bool ssh = strcmp(argv[4], "ssh") == 0;
    if (ssh) {
        Vfs::init();
        VfsNode* etc = Vfs::createDirectory(Vfs::createDirectory(Vfs::getRoot(), "etc"), "ssh");
        Vfs::writeFile(Vfs::createFile(etc, "seed"), key, 32, false);
        u8 text[256];
        u32 n = (u32)fread(text, 1, sizeof(text), stdin);
        Vfs::writeFile(Vfs::createFile(etc, "authorized_keys"), text, n, false);
    }
    if (strcmp(argv[4], "web") == 0) { /* the input is the password; pins 4 and 34 are allowed */
        char password[65] = {};
        (void)!fread(password, 1, sizeof(password) - 1, stdin);
        Web::Config config = { {}, {}, {}, { 1u << 4, 1u << 2 } };
        for (u32 i = 0; i < Web::SALT_BYTES; i++) config.salt[i] = (u8)(i * 17);
        Web::deriveKey(password, config.salt, config.key);
        for (u32 i = 0; i < sizeof(config.secret); i++) config.secret[i] = (u8)(i + 1);
        Web::start(config);
    }
    static char script[8192];
    bool client = strcmp(argv[4], "client") == 0;
    if (client) (void)!fread(script, 1, sizeof(script) - 1, stdin);
    const char* problem = Station::join(argv[2], secured ? key : nullptr, argc > 5);
    if (problem != nullptr) printf("problem: %s\n", problem);

    static const SshServer::Transport network = { [](char* c) { return Ip::read(served, c); },
                                                  [](const u8* data, u32 n) { Ip::write(served, data, n); },
                                                  [] { return Ip::isOpen(served); } };
    Station::State last = Station::State::Off;
    for (;;) {
        if (Station::state() != last) {
            static const char* const names[] = { "off", "joining", "joined", "waiting", "failed" };
            last = Station::state();
            printf("state: %s\n", names[(u32)last]);
        }
        if (client && Ip::address() != 0) {
            for (char* line = strtok(script, "\n"); line != nullptr; line = strtok(nullptr, "\n")) runClient(line);
            client = false;
        }
        if ((served = Ip::accept()) == nullptr) {
            Scheduler::yield();
            continue;
        }
        if (ssh) {
            problem = SshServer::serve(session, &network);
            printf("served: %s\n", problem == nullptr ? "ok" : problem);
        } else {
            while (Ip::isOpen(served)) {
                u8 block[700];
                u32 n = 0;
                while (n < sizeof(block) && Ip::read(served, (char*)&block[n])) n++;
                if (n > 0) Ip::write(served, block, n);
                else Scheduler::yield();
            }
        }
        Ip::close(served);
    }
}
