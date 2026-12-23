/**
 * @file systemCommands.cpp
 * @brief Commands for the system: users, scripts, tasks and time.
 * @author Érick Radmann
 */

#include "clockDriver.h"
#include "commands.h"
#include "gpioDriver.h"
#include "hwRegs.h"
#include "ip.h"
#include "kernelHeap.h"
#include "kernelLog.h"
#include "programs.h"
#include "shellCore.h"
#include "statusLed.h"

/* ----------------------------------------------------------------- users */

/**
 * @brief id command.
 * @author Érick Radmann
 */
void cmdId(u32, char*[]) {
    outLine(Vfs::user == Vfs::ROOT ? "uid=0(root) gid=0(root)" : "uid=1(morley) gid=1(morley)");
}

/**
 * @brief su command: changes the user; without a name, to root.
 *
 * No password: whoever holds the board or the SSH key is already root. The ordinary user prevents accidents.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdSu(u32 argc, char* argv[]) {
    const char* name = argc > 1 && !strEqual(argv[1], "-") ? argv[1] : "root";
    if (strEqual(name, "root")) Vfs::user = Vfs::ROOT;
    else if (strEqual(name, "morley")) Vfs::user = Vfs::MORLEY;
    else fail("su", "unknown user (root or morley)");
}

/**
 * @brief sudo command: runs one command as root.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdSudo(u32 argc, char* argv[]) {
    if (strEqual(argv[1], "su") || strEqual(argv[1], "-i")) { /* stays as that user */
        Vfs::user = Vfs::ROOT;
        return cmdSu(argc - 1, argv + 1);
    }
    u8 before = Vfs::user;
    Vfs::user = Vfs::ROOT;
    runCommand(argc - 1, argv + 1);
    Vfs::user = before;
}

/**
 * @brief who command: user and where the session comes from.
 * @author Érick Radmann
 */
void cmdWho(u32, char*[]) {
    out(Vfs::user == Vfs::ROOT ? "root    " : "morley  ");
    if (overBluetooth) return outLine("ssh over Bluetooth");
    if (!overNetwork) return outLine("serial port");
    out("ssh from ");
    Ip::Peer client;
    Ip::connection(0, &client);
    outAddress(client.address);
    outChar('\n');
}

/* --------------------------------------------------------------- scripts */

#define SCRIPT_DEPTH 4u

/**
 * @brief sh command: runs the lines of a file, or of the pipe.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdSh(u32 argc, char* argv[]) {
    static u32 depth;
    Text text;
    if (depth == SCRIPT_DEPTH) return fail("sh", "too many scripts inside each other");
    if (!loadInput(argc, argv, 1, &text)) return;
    u8* copy = kernelHeapAlloc(text.length + 1, 4); /* the script may change its own file */
    if (copy == nullptr) {
        kernelHeapFree(text.owned);
        return fail("sh", "out of memory");
    }
    for (u32 i = 0; i < text.length; i++) copy[i] = text.data[i];
    Text script = { copy, text.length, copy };
    kernelHeapFree(text.owned);

    depth++;
    const u8* line;
    u32 at = 0, length, number = 0;
    while (!interrupted() && nextLine(script, &at, &line, &length)) {
        number++;
        char command[SHELL_LINE_MAX];
        if (length > 0 && line[length - 1] == '\r') length--;
        if (length >= sizeof(command)) {
            fail("sh", "line too long (255 characters at most)");
            break;
        }
        for (u32 i = 0; i < length; i++) command[i] = (char)line[i];
        command[length] = '\0';
        processLine(command);
    }
    depth--;
    kernelHeapFree(script.owned);
}

/**
 * @brief time command: how long another command takes.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdTime(u32 argc, char* argv[]) {
    u32 begin = Scheduler::currentTick();
    runCommand(argc - 1, argv + 1);
    u32 ms = Scheduler::currentTick() - begin;
    Capture* previous = capture;
    capture = nullptr; /* does not mix with the output */
    out("real ");
    outU32(ms / 1000);
    outChar('.');
    outU32(ms % 1000 / 100);
    outU32(ms % 100 / 10);
    outU32(ms % 10);
    outLine(" s");
    capture = previous;
}

/**
 * @brief watch command: repeats another command until Ctrl+C.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdWatch(u32 argc, char* argv[]) {
    u32 seconds = 2, first = 1;
    if (strEqual(argv[1], "-n")) {
        if (argc < 4 || !parseU32(argv[2], &seconds) || seconds == 0 || seconds > 3600) return fail("usage", "watch [-n seconds] <command>");
        first = 3;
    }
    do {
        if (capture == nullptr) out("\x1b[2J\x1b[H");
        runCommand(argc - first, argv + first);
    } while (capture == nullptr && pauseFor(seconds * 1000));
}

/**
 * @brief xargs command: runs a command with the words of the pipe as arguments.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdXargs(u32 argc, char* argv[]) {
    Text text;
    if (!loadInput(1, argv, 1, &text)) return;
    u32 most = text.length / 2 + 1 + argc;
    char** words = (char**)kernelHeapAlloc(most * sizeof(char*) + text.length + 1, 4);
    if (words == nullptr) return fail("xargs", "out of memory");
    char* copy = (char*)(words + most);
    u32 count = 0;
    for (u32 i = 1; i < argc; i++) words[count++] = argv[i];
    bool inWord = false;
    for (u32 i = 0; i < text.length; i++) {
        bool isSpace = text.data[i] <= ' ';
        copy[i] = isSpace ? '\0' : (char)text.data[i];
        if (!isSpace && !inWord) words[count++] = copy + i;
        inWord = !isSpace;
    }
    copy[text.length] = '\0';
    hasPipe = false;
    runCommand(count, words);
    kernelHeapFree((u8*)words);
}

/**
 * @brief true and false commands.
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdTrue(u32, char* argv[]) { commandFailed = argv[0][0] == 'f'; }

/**
 * @brief test and [ commands: conditions for && and ||.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdTest(u32 argc, char* argv[]) {
    if (argv[0][0] == '[' && strEqual(argv[argc - 1], "]")) argc--;
    bool result = false;
    if (argc == 3) {
        VfsNode* node = Vfs::resolvePath(cwd, argv[2]);
        if (strEqual(argv[1], "-e")) result = node != nullptr;
        else if (strEqual(argv[1], "-f")) result = node != nullptr && node->type == VfsNodeType::File;
        else if (strEqual(argv[1], "-d")) result = node != nullptr && node->type == VfsNodeType::Directory;
        else if (strEqual(argv[1], "-z")) result = argv[2][0] == '\0';
        else if (strEqual(argv[1], "-n")) result = argv[2][0] != '\0';
        else return fail("test", "unknown condition (see man)");
    } else if (argc == 4) {
        u32 a, b;
        if (strEqual(argv[2], "=")) result = strEqual(argv[1], argv[3]);
        else if (strEqual(argv[2], "!=")) result = !strEqual(argv[1], argv[3]);
        else if (!parseU32(argv[1], &a) || !parseU32(argv[3], &b)) return fail("test", "invalid number");
        else if (strEqual(argv[2], "-eq")) result = a == b;
        else if (strEqual(argv[2], "-lt")) result = a < b;
        else if (strEqual(argv[2], "-gt")) result = a > b;
        else return fail("test", "unknown condition (see man)");
    } else {
        return fail("test", "unknown condition (see man)");
    }
    commandFailed = !result;
}

/**
 * @brief man and which commands.
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdMan(u32, char* argv[]) {
    for (u32 i = 0; i < commandCount; i++) {
        if (commands[i].run == nullptr || !strEqual(argv[1], commands[i].name)) continue;
        if (argv[0][0] == 'm') return readBin(i);
        out("/bin/");
        return outLine(argv[1]);
    }
    fail(argv[0], "unknown command");
}

/* ----------------------------------------------------------------- tasks */

/**
 * @brief top command: share of the processor used by each task.
 * @author Érick Radmann
 */
void cmdTop(u32, char*[]) {
    u32 before[MAX_THREADS] = {};
    Thread t;
    for (u32 slot = 0; slot < MAX_THREADS; slot++) before[slot] = Scheduler::snapshotThread(slot, &t) ? t.cpuTicks : 0;
    u32 last = Scheduler::currentTick();
    while (pauseFor(1000)) {
        u32 now = Scheduler::currentTick(), elapsed = now - last;
        last = now;
        if (capture == nullptr) out("\x1b[2J\x1b[H");
        out("up ");
        outU32(now / 1000);
        out(" s, heap free ");
        outU32(kernelHeapFreeBytes());
        outLine(" bytes (Ctrl+C leaves)\n   ID  CPU%  PRIO  NAME");
        for (u32 slot = 0; slot < MAX_THREADS; slot++) {
            if (!Scheduler::snapshotThread(slot, &t)) continue;
            u32 used = t.cpuTicks - before[slot];
            before[slot] = t.cpuTicks;
            outAligned(t.threadId, 5);
            outAligned(used > elapsed ? 100 : used * 100 / elapsed, 6);
            outAligned(t.basePriority, 6);
            out("  ");
            outLine(t.name);
        }
        if (capture != nullptr) return;
    }
}

/**
 * @brief pgrep and pkill commands: find or end tasks by name.
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdPgrep(u32, char* argv[]) {
    bool isKill = argv[0][1] == 'k';
    if (isKill && !requireRoot("pkill")) return;
    bool found = false;
    Thread t;
    for (u32 slot = 0; slot < MAX_THREADS; slot++) {
        if (!Scheduler::snapshotThread(slot, &t) || t.state == ThreadState::Zombie || !contains((const u8*)t.name, strLength(t.name), argv[1])) continue;
        found = true;
        if (!isKill) outField("", t.threadId, "");
        else if (Scheduler::killThread(t.threadId) == Scheduler::Result::Critical) fail("pkill", "system task, cannot be changed");
    }
    commandFailed = commandFailed || !found;
}

/**
 * @brief logger command: adds a line to the kernel log.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdLogger(u32 argc, char* argv[]) {
    KernelLog::Line line("user");
    for (u32 i = 1; i < argc; i++) line << argv[i] << (i + 1 < argc ? " " : "");
}

/* ------------------------------------------------------------------ time */

#define TIMEZONE_FILE "/etc/timezone" /* hours from UTC, such as -3 */
#define DAY_SECONDS   86400u

static u32 clockSeconds; /* seconds since 1970 when the clock was set; 0 = never */
static u32 clockTick;

/* shortcut: based on the tick counter, so the clock must be set again within 49 days */
void setClock(u32 seconds) {
    clockSeconds = seconds;
    clockTick = Scheduler::currentTick();
}

/**
 * @brief Time zone.
 * @return hours from UTC
 * @author Érick Radmann
 */
static s32 zoneHours() {
    VfsNode* file = Vfs::resolvePath(Vfs::getRoot(), TIMEZONE_FILE);
    if (file == nullptr || file->type != VfsNodeType::File) return 0;
    u32 i = 0;
    bool isNegative = false;
    s32 hours = 0;
    for (; i < file->dataSize && i < 4; i++) {
        u8 c = file->dataBuffer[i];
        if (c == '-') isNegative = true;
        else if (c >= '0' && c <= '9') hours = hours * 10 + c - '0';
    }
    return hours > 14 ? 0 : isNegative ? -hours : hours;
}

/**
 * @brief Writes a number with two digits.
 * @param value value
 * @param after character that follows
 * @author Érick Radmann
 */
static void outTwo(u32 value, char after) {
    outU32(value / 10);
    outU32(value % 10);
    outChar(after);
}

/**
 * @brief Days from 1970 to the first day of a year.
 * @param year year, from 1970
 * @return days
 * @author Érick Radmann
 */
static u32 daysBefore(u32 year) {
    u32 y = year - 1;
    return y * 365 + y / 4 - y / 100 + y / 400 - 719162;
}

/**
 * @brief Days in a month.
 * @param month month, from 0
 * @param year year
 * @return days
 * @author Érick Radmann
 */
static u32 monthDays(u32 month, u32 year) {
    bool isLeap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return month == 1 ? 28 + isLeap : 30 + (0xAD5 >> month & 1);
}

/**
 * @brief date command: shows the time, or sets it with -s "2026-12-31 23:59:00".
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdDate(u32 argc, char* argv[]) {
    s32 zone = zoneHours() * 3600;
    if (argc > 1) {
        if (!strEqual(argv[1], "-s") || argc < 3) return fail("usage", "date [-s \"YYYY-MM-DD HH:MM:SS\"]");
        if (!requireRoot("date")) return;
        u32 fields[6] = {}, count = 0;
        for (u32 i = 2; i < argc; i++) {
            bool inNumber = false;
            for (const char* p = argv[i]; *p != '\0'; p++) {
                bool isDigit = *p >= '0' && *p <= '9';
                if (isDigit && !inNumber) count++;
                if (isDigit && count <= 6 && fields[count - 1] < 10000) fields[count - 1] = fields[count - 1] * 10 + (u32)(*p - '0');
                inNumber = isDigit;
            }
        }
        if (count < 5 || count > 6 || fields[0] < 1971 || fields[0] > 2105 || fields[1] < 1 || fields[1] > 12 || fields[2] < 1 ||
            fields[2] > monthDays(fields[1] - 1, fields[0]) || fields[3] > 23 || fields[4] > 59 || fields[5] > 59) {
            return fail("date", "invalid date");
        }
        u32 days = daysBefore(fields[0]) + fields[2] - 1;
        for (u32 m = 0; m + 1 < fields[1]; m++) days += monthDays(m, fields[0]);
        return setClock(days * DAY_SECONDS + fields[3] * 3600 + fields[4] * 60 + fields[5] - (u32)zone);
    }
    if (clockSeconds == 0) return fail("date", "the clock is not set (use ntpdate, or date -s)");
    u32 now = clockSeconds + (Scheduler::currentTick() - clockTick) / 1000 + (u32)zone;
    u32 days = now / DAY_SECONDS, second = now % DAY_SECONDS, year = 1970, month = 0;
    outBytes((const u8*)"ThuFriSatSunMonTueWed" + days % 7 * 3, 3);
    outChar(' ');
    while (daysBefore(year + 1) <= days) year++;
    days -= daysBefore(year);
    while (days >= monthDays(month, year)) days -= monthDays(month++, year);
    outU32(year);
    outChar('-');
    outTwo(month + 1, '-');
    outTwo(days + 1, ' ');
    outTwo(second / 3600, ':');
    outTwo(second / 60 % 60, ':');
    outTwo(second % 60, ' ');
    out(zone < 0 ? "UTC-" : "UTC+");
    outField("", (u32)(zone < 0 ? -zone : zone) / 3600, "");
}

/* ---------------------------------------------------------------- system */

/**
 * @brief nproc, arch and lscpu commands.
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdCpu(u32, char* argv[]) {
    if (argv[0][0] == 'n') return outField("", NUM_CORES, "");
    if (argv[0][0] == 'a') return outLine("xtensa");
    outLine("Architecture:  xtensa (32 bits, little endian)");
    outField("Cores:         ", NUM_CORES, "");
    outField("Clock:         ", CPU_FREQ_HZ / 1000000u, " MHz");
    outLine("Float:         single precision, in hardware\nFlash cache:   32 KB, on core 0");
}

/**
 * @brief lsblk and mount commands: how the flash is divided.
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdLsblk(u32, char* argv[]) {
    if (argv[0][0] == 'm') {
        outLine("programs on /bin (flash, read only)");
        outLine("files on / (RAM; sync saves a copy to flash)");
        return outLine("ram on /tmp (never saved)");
    }
    outLine("START     SIZE  USE");
    outLine("0x001000  252K  kernel, copied to RAM at boot");
    out("0x040000 1792K  programs, run from flash (");
    outU32(Programs::sizeBytes() / 1024);
    outLine("K used)");
    outLine("0x200000  256K  files, two copies");
    outLine("0x240000  384K  language model");
    outLine("0x2A0000  128K  radio module");
}

/**
 * @brief poweroff and halt commands: saves the files and sleeps until the EN button is pressed.
 * @author Érick Radmann
 */
void cmdPoweroff(u32, char*[]) {
    if (!saveFiles("poweroff")) return;
    outLine("Powered off. Press the EN button to start again.");
    terminal.flush();
    Scheduler::sleepTicks(50); /* lets the message leave */
    GpioDriver::write(StatusLed::PIN, false);
    writeReg32(RTC_CNTL_WAKEUP_STATE_REG, 0); /* nothing wakes it up */
    setRegBits(RTC_CNTL_DIG_PWC_REG, RTC_CNTL_DG_WRAP_PD_EN_BIT);
    setRegBits(RTC_CNTL_STATE0_REG, RTC_CNTL_SLEEP_EN_BIT);
    for (;;) {
    }
}
