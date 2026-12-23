/**
 * @file host.cpp
 * @brief Runs Morley's network code on the PC, with a socket in place of the radio.
 *
 * usage: host SOCKET NAME PASSWORD echo|ssh [persistent]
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
#include "../../net/wifi.cpp"
#undef start
#undef ownAddress
#undef tune
#undef listenTo
#undef receive
#undef transmit

/** Same class, with the names Station uses. */
struct Radio {
    static const char* start() asm("_ZN4Wifi5startEv");
    static void ownAddress(u8*) asm("_ZN4Wifi10ownAddressEPh");
    static void tune(u32) asm("_ZN4Wifi4tuneEj");
    static void listenTo(const u8*) asm("_ZN4Wifi8listenToEPKh");
    static bool receive(Wifi::FrameFn) asm("_ZN4Wifi7receiveEPFvPhjaE");
    static bool transmit(u8*, u32) asm("_ZN4Wifi8transmitEPhj");
};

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

static int radio;
static u32 channel;
static u32 saves;
static pthread_mutex_t core = PTHREAD_MUTEX_INITIALIZER; /* one thread runs at a time, as on one core */

const char* Radio::start() { return nullptr; }
void Radio::ownAddress(u8* address) { memcpy(address, "\x24\x6f\x28\x01\x02\x03", 6); }
void Radio::tune(u32 c) { channel = c; }
void Radio::listenTo(const u8*) {}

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
void FlashDriver::read(u32, u8*, u32) {}
u32 ClockDriver::micros() { return 0; }
u8* kernelHeapAlloc(u32 size, u32) { return (u8*)malloc(size); }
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
s32 Scheduler::createThread(const char*, ThreadEntryFunc entry, void*, u32, u32, u32, bool) {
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
    const char* problem = Station::join(argv[2], secured ? key : nullptr, argc > 5);
    if (problem != nullptr) printf("problem: %s\n", problem);

    static const SshServer::Transport network = { Ip::read, Ip::write, Ip::isOpen };
    Station::State last = Station::State::Off;
    for (;;) {
        if (Station::state() != last) {
            static const char* const names[] = { "off", "joining", "joined", "waiting", "failed" };
            last = Station::state();
            printf("state: %s\n", names[(u32)last]);
        }
        if (!Ip::accept()) {
            Scheduler::yield();
            continue;
        }
        if (ssh) {
            problem = SshServer::serve(session, &network);
            printf("served: %s\n", problem == nullptr ? "ok" : problem);
        } else {
            while (Ip::isOpen()) {
                u8 block[700];
                u32 n = 0;
                while (n < sizeof(block) && Ip::read((char*)&block[n])) n++;
                if (n > 0) Ip::write(block, n);
                else Scheduler::yield();
            }
        }
        Ip::close();
    }
}
