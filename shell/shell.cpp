/**
 * @file shell.cpp
 * @brief Shell: line editing, pipes, redirection and commands.
 * @author Érick Radmann
 */

#include "shell.h"
#include "shellCore.h"
#include "accounts.h"
#include "bluetooth.h"
#include "commands.h"
#include "demoTasks.h"
#include "vfs.h"
#include "wifi.h"
#include "uartDriver.h"
#include "scheduler.h"
#include "kernelHeap.h"
#include "gpioDriver.h"
#include "hwRegs.h"
#include "clockDriver.h"
#include "kernelLog.h"
#include "llama.h"
#include "monocypher.h"
#include "persist.h"
#include "sshServer.h"
#include "ip.h"
#include "sha1.h"
#include "station.h"
#include "statusLed.h"

/* ---------------------------------------------------------------- strings */

bool strEqual(const char* a, const char* b) {
    while (*a != '\0' && *a == *b) {
        a++; b++;
    }
    return *a == *b;
}

u32 strLength(const char* s) {
    u32 n = 0;
    while (s[n] != '\0') n++;
    return n;
}

/**
 * @brief Turns a capital letter into a small one.
 * @param c character
 * @return the small letter, or c
 * @author Érick Radmann
 */
static u8 lower(u8 c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

bool contains(const u8* text, u32 textLen, const char* needle, bool anyCase) {
    u32 n = strLength(needle);
    for (u32 i = 0; i + n <= textLen; i++) {
        u32 j = 0;
        while (j < n && (text[i + j] == (u8)needle[j] || (anyCase && lower(text[i + j]) == lower((u8)needle[j])))) j++;
        if (j == n) return true;
    }
    return false;
}

bool parseU32(const char* s, u32* out) {
    u32 base = 10;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
    }
    if (*s == '\0') return false;
    u32 value = 0;
    for (; *s != '\0'; s++) {
        u32 digit;
        if (*s >= '0' && *s <= '9') digit = (u32)(*s - '0');
        else if (*s >= 'a' && *s <= 'f') digit = (u32)(*s - 'a') + 10;
        else if (*s >= 'A' && *s <= 'F') digit = (u32)(*s - 'A') + 10;
        else return false;
        if (digit >= base || value > (0xFFFFFFFFu - digit) / base) return false;
        value = value * base + digit;
    }
    *out = value;
    return true;
}

/* ----------------------------------------------------------------- output */

/**
 * @brief The UART sends immediately: nothing to do.
 * @author Érick Radmann
 */
static void uartFlush() {}

/**
 * @brief The UART console never closes.
 * @return always true
 * @author Érick Radmann
 */
static bool uartIsOpen() {
    return true;
}

static const Terminal uartTerminal = { UartDriver::tryGetChar, UartDriver::putChar, uartFlush, uartIsOpen, true };
Terminal terminal = uartTerminal;
bool commandFailed = false;
static bool exitRequested = false;
static bool sshRequested = false;

Capture* capture = nullptr;

void outChar(char c) {
    if (capture == nullptr) {
        if (c == '\n' && terminal.crlf) terminal.put('\r');
        terminal.put(c);
        return;
    }
    if (capture->outOfMemory) return;
    if (capture->length == capture->capacity) {
        u32 newCapacity = capture->capacity == 0 ? 256 : capture->capacity * 2;
        if (newCapacity > capture->capacity + 4096) newCapacity = capture->capacity + 4096;
        if (!kernelHeapResize(capture->data, newCapacity)) {
            u8* bigger = kernelHeapAlloc(newCapacity, 4);
            if (bigger == nullptr) {
                capture->outOfMemory = true;
                return;
            }
            for (u32 i = 0; i < capture->length; i++) bigger[i] = capture->data[i];
            kernelHeapFree(capture->data);
            capture->data = bigger;
        }
        capture->capacity = newCapacity;
    }
    capture->data[capture->length++] = (u8)c;
}

void out(const char* s) {
    while (*s != '\0') outChar(*s++);
}

void outLine(const char* s) {
    out(s);
    outChar('\n');
}

void outU32(u32 value) {
    char digits[10];
    u32 n = 0;
    do {
        digits[n++] = (char)('0' + value % 10);
        value /= 10;
    } while (value != 0);
    while (n > 0) outChar(digits[--n]);
}

void outHex(u32 value, u32 digits) {
    while (digits > 0) outChar("0123456789abcdef"[(value >> (4 * --digits)) & 0xF]);
}

void outPadded(const char* s, u32 width) {
    out(s);
    for (u32 n = strLength(s); n < width; n++) outChar(' ');
}

void outField(const char* label, u32 value, const char* unit) {
    out(label);
    outU32(value);
    outLine(unit);
}

void fail(const char* cmd, const char* message) {
    Capture* previous = capture;
    capture = nullptr;
    out(cmd);
    out(": ");
    outLine(message);
    capture = previous;
    commandFailed = true;
    StatusLed::error();
}

bool interrupted() {
    char c;
    return (terminal.get(&c) && c == CTRL_C) || !terminal.isOpen();
}

bool pauseFor(u32 ms) {
    terminal.flush();
    u32 start = Scheduler::currentTick();
    while (Scheduler::currentTick() - start < ms) {
        if (interrupted()) return false;
        Scheduler::sleepTicks(5);
    }
    return true;
}

bool requireRoot(const char* cmd) {
    if (Vfs::user == Vfs::ROOT) return true;
    fail(cmd, "only root can do this (try sudo)");
    return false;
}

bool checkAllowed(const char* cmd, const VfsNode* node, u32 permission) {
    bool ok = Vfs::isAllowed(node, permission);
    for (const VfsNode* d = node->parent; ok && d != nullptr; d = d->parent) ok = Vfs::isAllowed(d, 1);
    if (!ok) fail(cmd, "permission denied");
    return ok;
}

bool isVisible(const VfsNode* node) {
    for (const VfsNode* d = node->parent; d != nullptr; d = d->parent) {
        if (!Vfs::isAllowed(d, 1) || !Vfs::isAllowed(d, 4)) return false;
    }
    return true;
}

/**
 * @brief Checks whether the user may remove or rename a node. In /tmp, only its owner may.
 * @param cmd command name, for the error message
 * @param node node
 * @return true if so
 * @author Érick Radmann
 */
static bool checkRemovable(const char* cmd, const VfsNode* node) {
    if (!checkAllowed(cmd, node->parent, 2)) return false;
    if ((node->parent->mode & 022) != 022 || Vfs::user == Vfs::ROOT || Vfs::user == node->owner || Vfs::user == node->parent->owner) return true;
    fail(cmd, "only the owner can do this (try sudo)");
    return false;
}

bool takeOptions(u32* argc, char* argv[], const char* known, u32* flags) {
    *flags = 0;
    u32 used = 0;
    for (; used + 1 < *argc && argv[used + 1][0] == '-' && argv[used + 1][1] != '\0'; used++) {
        if (strEqual(argv[used + 1], "--")) {
            used++;
            break;
        }
        for (const char* option = argv[used + 1] + 1; *option != '\0'; option++) {
            u32 bit = 0;
            while (known[bit] != '\0' && known[bit] != *option) bit++;
            if (known[bit] == '\0') {
                fail(argv[0], "unknown option (see man)");
                return false;
            }
            *flags |= 1u << bit;
        }
    }
    *argc -= used;
    for (u32 i = 1; i < *argc; i++) argv[i] = argv[i + used];
    return true;
}

bool nextLine(const Text& text, u32* at, const u8** line, u32* length) {
    if (*at >= text.length) return false;
    u32 end = *at;
    while (end < text.length && text.data[end] != '\n') end++;
    *line = text.data + *at;
    *length = end - *at;
    *at = end + 1;
    return true;
}

void outBytes(const u8* data, u32 length) {
    for (u32 i = 0; i < length; i++) outChar((char)data[i]);
}

void outAligned(u32 value, u32 width) {
    u32 digits = 1;
    for (u32 n = value; n >= 10; n /= 10) digits++;
    for (; digits < width; digits++) outChar(' ');
    outU32(value);
}

/* ------------------------------------------------------------------ files */

VfsNode* cwd = nullptr;
VfsNode* homeDir = nullptr;

/* input coming from a pipe */
const u8* pipeData = nullptr;
u32 pipeLength = 0;
bool hasPipe = false;

bool loadNode(const char* cmd, VfsNode* node, Text* text) {
    if (node == nullptr) {
        fail(cmd, "file not found");
        return false;
    }
    if (node->type == VfsNodeType::Directory) {
        fail(cmd, "is a directory");
        return false;
    }
    if (!checkAllowed(cmd, node, 4)) return false;
    if (node->type == VfsNodeType::File) {
        *text = { node->dataBuffer, node->dataSize, nullptr };
        return true;
    }
    if (node->readFn == nullptr) {
        fail(cmd, "device cannot be read");
        return false;
    }
    Capture local = {};
    Capture* previous = capture;
    capture = &local;
    node->readFn(node->deviceArg);
    capture = previous;
    if (local.outOfMemory) {
        kernelHeapFree(local.data);
        fail(cmd, "out of memory");
        return false;
    }
    *text = { local.data, local.length, local.data };
    return true;
}

bool loadInput(u32 argc, char* argv[], u32 index, Text* text) {
    if (argc > index) return loadNode(argv[0], Vfs::resolvePath(cwd, argv[index]), text);
    if (hasPipe) {
        *text = { pipeData, pipeLength, nullptr };
        return true;
    }
    fail(argv[0], "missing file (see 'help')");
    return false;
}

bool splitPath(const char* cmd, const char* path, VfsNode** parent, char* name) {
    u32 end = strLength(path);
    while (end > 1 && path[end - 1] == '/') end--;
    u32 start = end;
    while (start > 0 && path[start - 1] != '/') start--;

    if (end - start >= MAX_FILENAME_LEN) {
        fail(cmd, "name too long (63 characters at most)");
        return false;
    }
    for (u32 i = start; i < end; i++) name[i - start] = path[i];
    name[end - start] = '\0';
    if (!Vfs::isValidName(name)) {
        fail(cmd, "invalid name");
        return false;
    }

    static char dirPath[SHELL_LINE_MAX];
    for (u32 i = 0; i < start; i++) dirPath[i] = path[i];
    dirPath[start] = '\0';
    *parent = Vfs::resolvePath(cwd, dirPath);
    if (*parent == nullptr || (*parent)->type != VfsNodeType::Directory) {
        fail(cmd, "directory not found");
        return false;
    }
    return true;
}

VfsNode* createAt(const char* cmd, const char* path, bool directory) {
    VfsNode* parent;
    char name[MAX_FILENAME_LEN];
    if (!splitPath(cmd, path, &parent, name) || !checkAllowed(cmd, parent, 2)) return nullptr;
    VfsNode* node = directory ? Vfs::createDirectory(parent, name) : Vfs::createFile(parent, name);
    if (node == nullptr) fail(cmd, "already exists or file limit reached");
    return node;
}

bool writePath(const char* cmd, const char* path, const u8* data, u32 length, bool append) {
    VfsNode* node = Vfs::resolvePath(cwd, path);
    if (node == nullptr) node = createAt(cmd, path, false);
    if (node == nullptr) return false;
    if (node->type == VfsNodeType::Directory) {
        fail(cmd, "is a directory");
        return false;
    }
    if (!checkAllowed(cmd, node, 2)) return false;
    if (node->type == VfsNodeType::Device) {
        if (node->writeFn == nullptr || !node->writeFn(node->deviceArg, data, length)) {
            fail(cmd, "write refused by the device");
            return false;
        }
        return true;
    }
    if (Vfs::writeFile(node, data, length, append) < 0) {
        fail(cmd, "out of memory, nothing was written");
        return false;
    }
    return true;
}

bool saveCapture(const char* cmd, const char* path, Capture* text, bool append) {
    VfsNode* node = Vfs::resolvePath(cwd, path);
    bool isFile = node == nullptr || node->type == VfsNodeType::File;
    if (append || !isFile || text->length == 0) return writePath(cmd, path, text->data, text->length, append);
    if (!writePath(cmd, path, nullptr, 0, false)) return false; /* checks the permissions and creates it */
    Vfs::giveBuffer(Vfs::resolvePath(cwd, path), text->data, text->length);
    *text = {};
    return true;
}

void outPath(VfsNode* node) {
    char path[MAX_PATH_LEN];
    Vfs::buildFullPath(node, path, MAX_PATH_LEN);
    out(path);
}

/* ------------------------------------------------- virtual files (/proc) */

/**
 * @brief Contents of /proc/uptime.
 * @author Érick Radmann
 */
static void readUptime(u32) {
    u32 ticks = Scheduler::currentTick();
    outU32(ticks / KERNEL_TICK_HZ);
    outChar('.');
    outU32(ticks % KERNEL_TICK_HZ / 100);
    outLine(" s");
}

/**
 * @brief Contents of /proc/meminfo.
 * @author Érick Radmann
 */
static void readMeminfo(u32) {
    outField("Heap free:   ", kernelHeapFreeBytes(), " bytes");
    outField("Heap in use: ", kernelHeapUsedBytes(), " bytes");
}

/**
 * @brief Contents of /proc/cpuinfo.
 * @author Érick Radmann
 */
static void readCpuinfo(u32) {
    outLine("Model:   ESP32 (Xtensa LX6)");
    outField("Cores:   ", NUM_CORES, "");
    outField("Clock:   ", CPU_FREQ_HZ / 1000000u, " MHz");
}

/**
 * @brief Contents of /proc/version.
 * @author Érick Radmann
 */
static void readVersion(u32) {
    outLine("Morley " MORLEY_VERSION " esp32 xtensa-lx6 (" __DATE__ ")");
}

/**
 * @brief Contents of /proc/tasks.
 * @author Érick Radmann
 */
static void readTasks(u32) {
    static const char* const stateNames[] = { "-", "READY", "RUNNING", "BLOCKED", "SLEEPING", "ZOMBIE" };
    static Thread t;
    outLine("ID    NAME        STATE     PRIO  CORE  CPU(ms)   STACK FREE");
    for (u32 slot = 0; slot < MAX_THREADS; slot++) {
        if (!Scheduler::snapshotThread(slot, &t)) continue;
        outU32(t.threadId);
        for (u32 n = t.threadId, width = 6; width > 0; width--, n /= 10) {
            if (n == 0) outChar(' ');
        }
        outPadded(t.name, 12);
        outPadded(stateNames[(u32)t.state], 10);
        outU32(t.basePriority);
        out(t.basePriority < 10 ? "     " : "    ");
        out(t.assignedCore == SCHEDULER_ANY_CORE ? "ANY" : t.assignedCore == CORE_PRO ? "0  " : "1  ");
        out("   ");
        outU32(t.cpuTicks);
        for (u32 n = t.cpuTicks / 10, width = 9; width > 0; width--, n /= 10) {
            if (n == 0) outChar(' ');
        }
        outU32(Scheduler::unusedStack(t));
        outChar('\n');
    }
}

/**
 * @brief Reads /dev/null (empty).
 * @author Érick Radmann
 */
static void readNull(u32) {}

/**
 * @brief Writes to /dev/null (discarded).
 * @return always true
 * @author Érick Radmann
 */
static bool writeNull(u32, const u8*, u32) {
    return true;
}

/**
 * @brief Contents of /dev/random.
 *
 * Hardware RNG. With the radio off its entropy is low: do not use for cryptography
 * @author Érick Radmann
 */
static void readRandom(u32) {
    outU32(readReg32(0x3FF75144));
    outChar('\n');
}

/**
 * @brief Contents of /dev/gpioN.
 * @param pin GPIO number
 * @author Érick Radmann
 */
static void readGpio(u32 pin) {
    outLine(GpioDriver::read(pin) ? "1" : "0");
}

/**
 * @brief Writes to /dev/gpioN: '0' or '1'.
 * @param pin GPIO number
 * @param data source bytes
 * @param length number of bytes
 * @return false if the value or the pin is invalid
 * @author Érick Radmann
 */
static bool writeGpio(u32 pin, const u8* data, u32 length) {
    if (!GpioDriver::isOutputCapable(pin) || length == 0 || (data[0] != '0' && data[0] != '1')) return false;
    GpioDriver::write(pin, data[0] == '1');
    return true;
}

/* --------------------------------------------------------------- commands */

/**
 * @brief help command.
 * @author Érick Radmann
 */
static void cmdHelp(u32, char*[]) {
    for (u32 i = 0; i < commandCount; i++) {
        if (commands[i].run == nullptr) { /* title of a group */
            outChar('\n');
            outLine(commands[i].name);
            continue;
        }
        out("  ");
        outPadded(commands[i].usage, 40);
        outLine(commands[i].description);
    }
    outLine("\nUse > and >> to write to a file, | to chain commands, ; && || to run several, and quotes to\n"
            "keep spaces. 'help | less' shows one page at a time and 'man NAME' only one command.");
}

void readBin(u32 index) {
    out("usage: ");
    outLine(commands[index].usage);
    outLine(commands[index].description);
}

/**
 * @brief Shows a node as ls -l does.
 * @param node file system node
 * @author Érick Radmann
 */
static void outDetails(const VfsNode* node) {
    outChar(node->type == VfsNodeType::Directory ? 'd' : node->type == VfsNodeType::Device ? 'c' : '-');
    for (u32 bit = 9; bit > 0; bit--) outChar((node->mode >> (bit - 1) & 1) != 0 ? "xwr"[(bit - 1) % 3] : '-');
    out(node->owner == Vfs::ROOT ? " root   " : " morley ");
    outAligned(node->dataSize, 6);
    outChar(' ');
    outLine(node->name);
}

/**
 * @brief ls command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdLs(u32 argc, char* argv[]) {
    u32 flags;
    if (!takeOptions(&argc, argv, "la", &flags)) return; /* -a changes nothing: no name is hidden */
    VfsNode* target = argc > 1 ? Vfs::resolvePath(cwd, argv[1]) : cwd;
    if (target == nullptr) return fail("ls", "path not found");

    bool isDir = target->type == VfsNodeType::Directory;
    if (!checkAllowed("ls", isDir || target->parent == nullptr ? target : target->parent, 4)) return;
    for (VfsNode* n = isDir ? target->firstChild : target; n != nullptr; n = isDir ? n->nextSibling : nullptr) {
        if ((flags & 1) != 0) {
            outDetails(n);
            continue;
        }
        out(n->type == VfsNodeType::Directory ? "[DIR]  " : n->type == VfsNodeType::Device ? "[DEV]  " : "[FILE] ");
        out(n->name);
        if (n->type == VfsNodeType::File) {
            out("  (");
            outU32(n->dataSize);
            out(" bytes)");
        }
        outChar('\n');
    }
}

/**
 * @brief tree command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdTree(u32 argc, char* argv[]) {
    VfsNode* root = argc > 1 ? Vfs::resolvePath(cwd, argv[1]) : cwd;
    if (root == nullptr) return fail("tree", "path not found");
    u32 depth = 0;
    for (VfsNode* n = root; n != nullptr; n = Vfs::nextInTree(n, root, &depth)) {
        if (!isVisible(n)) continue;
        for (u32 i = 0; i < depth; i++) out("  ");
        out(n->name);
        outLine(n->type == VfsNodeType::Directory && n->parent != nullptr ? "/" : "");
    }
}

/**
 * @brief find command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdFind(u32 argc, char* argv[]) {
    VfsNode* root = Vfs::resolvePath(cwd, argv[1]);
    if (root == nullptr) return fail("find", "path not found");
    u32 depth = 0;
    for (VfsNode* n = root; n != nullptr; n = Vfs::nextInTree(n, root, &depth)) {
        if (!isVisible(n)) continue;
        if (argc > 2 && !contains((const u8*)n->name, strLength(n->name), argv[2])) continue;
        outPath(n);
        outChar('\n');
    }
}

/**
 * @brief cd command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdCd(u32 argc, char* argv[]) {
    VfsNode* target = argc > 1 && !strEqual(argv[1], "~") ? Vfs::resolvePath(cwd, argv[1]) : homeDir;
    if (target == nullptr) return fail("cd", "path not found");
    if (target->type != VfsNodeType::Directory) return fail("cd", "not a directory");
    if (!checkAllowed("cd", target, 1)) return;
    cwd = target;
}

/**
 * @brief pwd command.
 * @author Érick Radmann
 */
static void cmdPwd(u32, char*[]) {
    outPath(cwd);
    outChar('\n');
}

/**
 * @brief mkdir command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdMkdir(u32 argc, char* argv[]) {
    u32 flags;
    if (!takeOptions(&argc, argv, "p", &flags)) return;
    for (u32 i = 1; i < argc; i++) {
        for (char* p = argv[i] + 1; flags != 0 && *p != '\0'; p++) { /* -p: the directories before the last */
            if (*p != '/') continue;
            *p = '\0';
            bool ok = Vfs::resolvePath(cwd, argv[i]) != nullptr || createAt("mkdir", argv[i], true) != nullptr;
            *p = '/';
            if (!ok) return;
        }
        VfsNode* existing = Vfs::resolvePath(cwd, argv[i]);
        if (flags != 0 && existing != nullptr && existing->type == VfsNodeType::Directory) continue;
        createAt("mkdir", argv[i], true);
    }
}

/**
 * @brief touch command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdTouch(u32 argc, char* argv[]) {
    for (u32 i = 1; i < argc; i++) {
        if (Vfs::resolvePath(cwd, argv[i]) == nullptr) createAt("touch", argv[i], false);
    }
}

/**
 * @brief rm command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdRm(u32 argc, char* argv[]) {
    u32 flags;
    if (!takeOptions(&argc, argv, "rfR", &flags)) return;
    bool recursive = (flags & 5) != 0, force = (flags & 2) != 0;
    if (argc < 2) return fail("rm", "missing name");
    for (u32 i = 1; i < argc; i++) {
        VfsNode* node = Vfs::resolvePath(cwd, argv[i]);
        if (node == nullptr) {
            if (!force) fail("rm", "not found");
        } else if (node->builtin) {
            fail("rm", "part of the system, cannot be removed");
        } else if (Vfs::isInside(cwd, node)) {
            fail("rm", "you are inside this directory");
        } else if (node->firstChild != nullptr && !recursive) {
            fail("rm", "directory not empty (use rm -r)");
        } else if (checkRemovable("rm", node)) {
            /* always deletes the deepest leaf, until it reaches 'node' */
            for (bool done = false; !done;) {
                VfsNode* leaf = node;
                while (leaf->firstChild != nullptr) leaf = leaf->firstChild;
                done = (leaf == node);
                if (!checkRemovable("rm", leaf)) return;
                if (!Vfs::removeNode(leaf)) return fail("rm", "could not remove");
            }
        }
    }
}

/**
 * @brief rmdir command.
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdRmdir(u32, char* argv[]) {
    VfsNode* node = Vfs::resolvePath(cwd, argv[1]);
    if (node == nullptr || node->type != VfsNodeType::Directory) return fail("rmdir", "directory not found");
    if (Vfs::isInside(cwd, node)) return fail("rmdir", "you are inside this directory");
    if (node->parent != nullptr && !checkRemovable("rmdir", node)) return;
    if (!Vfs::removeNode(node)) fail("rmdir", "not empty or part of the system");
}

/**
 * @brief Copies a file or a directory with its contents.
 * @param source node to copy
 * @param parent destination directory
 * @param name destination name
 * @return false on failure (the error was already shown)
 * @author Érick Radmann
 */
static bool copyNode(VfsNode* source, VfsNode* parent, const char* name) {
    VfsNode* target = Vfs::resolvePath(parent, name);
    bool isDirectory = source->type == VfsNodeType::Directory;
    if (target == source) {
        fail("cp", "source and destination are the same file");
        return false;
    }
    if (target != nullptr && (target->type == VfsNodeType::Directory) != isDirectory) {
        fail("cp", "could not create the destination");
        return false;
    }
    Text text = {};
    if (!isDirectory && !loadNode("cp", source, &text)) return false;
    bool ok = (!isDirectory || checkAllowed("cp", source, 4)) && checkAllowed("cp", target != nullptr ? target : parent, 2);
    if (ok && target == nullptr) {
        target = isDirectory ? Vfs::createDirectory(parent, name) : Vfs::createFile(parent, name);
        if (target != nullptr && source->type != VfsNodeType::Device) target->mode = source->mode;
        ok = target != nullptr;
        if (!ok) fail("cp", "could not create the destination");
    }
    if (ok && target->type == VfsNodeType::Device) {
        ok = target->writeFn != nullptr && target->writeFn(target->deviceArg, text.data, text.length);
        if (!ok) fail("cp", "write refused by the device");
    } else if (ok && !isDirectory && Vfs::writeFile(target, text.data, text.length, false) < 0) {
        fail("cp", "out of memory, nothing was written");
        ok = false;
    }
    kernelHeapFree(text.owned);
    for (VfsNode* n = source->firstChild; ok && n != nullptr; n = n->nextSibling) ok = copyNode(n, target, n->name);
    return ok;
}

/**
 * @brief cp command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdCp(u32 argc, char* argv[]) {
    u32 flags;
    if (!takeOptions(&argc, argv, "ra", &flags)) return;
    if (argc != 3) return fail("cp", "usage: cp [-r] <source> <destination>");
    VfsNode* source = Vfs::resolvePath(cwd, argv[1]);
    if (source == nullptr) return fail("cp", "file not found");
    if (source->type == VfsNodeType::Directory && flags == 0) return fail("cp", "is a directory (use cp -r)");
    VfsNode* target = Vfs::resolvePath(cwd, argv[2]);
    VfsNode* parent = target;
    char name[MAX_FILENAME_LEN];
    if (target != nullptr && target->type == VfsNodeType::Directory) {
        u32 i = 0;
        do { name[i] = source->name[i]; } while (source->name[i++] != '\0');
    } else if (!splitPath("cp", argv[2], &parent, name)) {
        return;
    }
    if (source->type == VfsNodeType::Directory && Vfs::isInside(parent, source)) {
        return fail("cp", "a directory cannot be copied into itself");
    }
    copyNode(source, parent, name);
}

/**
 * @brief mv command.
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdMv(u32, char* argv[]) {
    VfsNode* node = Vfs::resolvePath(cwd, argv[1]);
    if (node == nullptr) return fail("mv", "not found");
    if (node->builtin) return fail("mv", "part of the system, cannot be moved");

    VfsNode* target = Vfs::resolvePath(cwd, argv[2]);
    VfsNode* parent;
    char name[MAX_FILENAME_LEN];
    if (target != nullptr && target->type == VfsNodeType::Directory) {
        parent = target;
        u32 i = 0;
        do { name[i] = node->name[i]; } while (node->name[i++] != '\0');
        target = Vfs::resolvePath(parent, name);
    } else if (!splitPath("mv", argv[2], &parent, name)) {
        return;
    }
    if (target == node || !checkRemovable("mv", node) || !checkAllowed("mv", parent, 2)) return;
    if (target != nullptr && !checkRemovable("mv", target)) return;
    /* as in Unix, a file replaces a file */
    if (target != nullptr && (target->type != VfsNodeType::File || node->type != VfsNodeType::File)) {
        return fail("mv", "destination already exists");
    }
    if (target != nullptr) Vfs::removeNode(target);
    if (!Vfs::moveNode(node, parent, name)) fail("mv", "invalid destination");
}

void outText(const u8* data, u32 length) {
    for (u32 i = 0; i < length; i++) outChar((char)data[i]);
    if (length > 0 && data[length - 1] != '\n') outChar('\n');
}

/**
 * @brief cat command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdCat(u32 argc, char* argv[]) {
    u32 i = 1;
    do {
        Text text;
        if (!loadInput(argc, argv, i, &text)) return;
        outText(text.data, text.length);
        kernelHeapFree(text.owned);
    } while (++i < argc);
}

/**
 * @brief head and tail commands.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdHead(u32 argc, char* argv[]) {
    bool isTail = argv[0][0] == 't';
    u32 lines = 10, fileArg = 1;
    if (argc > 1 && argv[1][0] == '-') { /* -n 5 or -5 */
        bool separate = strEqual(argv[1], "-n");
        if ((separate && argc < 3) || !parseU32(separate ? argv[2] : argv[1] + 1, &lines)) {
            return fail(argv[0], "invalid number of lines");
        }
        fileArg = separate ? 3 : 2;
    }
    Text text;
    if (!loadInput(argc, argv, fileArg, &text)) return;
    u32 start = 0, end = text.length;
    if (isTail) {
        start = end;
        while (start > 0 && (lines > 0 || text.data[start - 1] != '\n')) {
            start--;
            if (start > 0 && text.data[start - 1] == '\n') lines--;
        }
    } else {
        end = 0;
        while (end < text.length && lines > 0) {
            if (text.data[end++] == '\n') lines--;
        }
    }
    outText(text.data + start, end - start);
    kernelHeapFree(text.owned);
}

/**
 * @brief wc command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdWc(u32 argc, char* argv[]) {
    Text text;
    u32 flags;
    if (!takeOptions(&argc, argv, "lwc", &flags)) return;
    if (!loadInput(argc, argv, 1, &text)) return;
    u32 lines = 0, words = 0;
    bool inWord = false;
    for (u32 i = 0; i < text.length; i++) {
        u8 c = text.data[i];
        if (c == '\n') lines++;
        bool space = c == ' ' || c == '\n' || c == '\t';
        if (!space && !inWord) words++;
        inWord = !space;
    }
    if (flags != 0) {
        outField("", (flags & 1) != 0 ? lines : (flags & 2) != 0 ? words : text.length, "");
    } else {
        outU32(lines);
        out(" lines, ");
        outU32(words);
        outField(" words, ", text.length, " bytes");
    }
    kernelHeapFree(text.owned);
}

/**
 * @brief grep command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdGrep(u32 argc, char* argv[]) {
    u32 flags;
    if (!takeOptions(&argc, argv, "ivnc", &flags)) return;
    if (argc < 2) return fail("grep", "missing text");
    Text text;
    if (!loadInput(argc, argv, 2, &text)) return;
    const u8* line;
    u32 at = 0, length, number = 0, found = 0;
    while (nextLine(text, &at, &line, &length)) {
        number++;
        if (contains(line, length, argv[1], (flags & 1) != 0) == ((flags & 2) != 0)) continue;
        found++;
        if ((flags & 8) != 0) continue;
        if ((flags & 4) != 0) {
            outU32(number);
            outChar(':');
        }
        outBytes(line, length);
        outChar('\n');
    }
    if ((flags & 8) != 0) outField("", found, "");
    commandFailed = commandFailed || found == 0; /* so that && and || can use it */
    kernelHeapFree(text.owned);
}

/**
 * @brief hexdump command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdHexdump(u32 argc, char* argv[]) {
    Text text;
    if (!loadInput(argc, argv, 1, &text)) return;
    for (u32 row = 0; row < text.length; row += 16) {
        outHex(row, 6);
        for (u32 i = row; i < row + 16 && i < text.length; i++) {
            outChar(' ');
            outHex(text.data[i], 2);
        }
        outChar('\n');
    }
    kernelHeapFree(text.owned);
}

/**
 * @brief stat command.
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdStat(u32, char* argv[]) {
    VfsNode* node = Vfs::resolvePath(cwd, argv[1]);
    if (node == nullptr) return fail("stat", "not found");
    if (!isVisible(node)) return fail("stat", "permission denied");
    out("Path: ");
    outPath(node);
    out("\nType: ");
    outLine(node->type == VfsNodeType::Directory ? "directory" : node->type == VfsNodeType::Device ? "device" : "file");
    outField("Size: ", node->dataSize, " bytes");
    out("Mode: ");
    outDetails(node);
}

/**
 * @brief Joins the arguments with spaces and writes them to the file argv[1].
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @param append true adds to the end, false overwrites
 * @author Érick Radmann
 */
static void writeWords(u32 argc, char* argv[], bool append) {
    static u8 buffer[SHELL_LINE_MAX]; /* the whole line always fits */
    u32 length = 0;
    for (u32 i = 2; i < argc; i++) {
        for (const char* s = argv[i]; *s != '\0'; s++) buffer[length++] = (u8)*s;
        if (i + 1 < argc) buffer[length++] = ' ';
    }
    writePath(argv[0], argv[1], buffer, length, append);
}

/**
 * @brief write command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdWrite(u32 argc, char* argv[]) {
    writeWords(argc, argv, false);
}

/**
 * @brief append command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdAppend(u32 argc, char* argv[]) {
    writeWords(argc, argv, true);
}

/**
 * @brief echo command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdEcho(u32 argc, char* argv[]) {
    bool sameLine = argc > 1 && strEqual(argv[1], "-n");
    for (u32 i = sameLine ? 2 : 1; i < argc; i++) {
        out(argv[i]);
        if (i + 1 < argc) outChar(' ');
    }
    if (!sameLine) outChar('\n');
}

/**
 * @brief df command.
 * @author Érick Radmann
 */
static void cmdDf(u32, char*[]) {
    out("Files and directories: ");
    outU32(Vfs::usedNodes());
    outChar('\n');
    readMeminfo(0);
    outLine("Use 'sync' to save to flash; otherwise files are lost at reset.");
}

/**
 * @brief ps command.
 * @author Érick Radmann
 */
static void cmdPs(u32, char*[]) { readTasks(0); }
/**
 * @brief free and meminfo commands.
 * @author Érick Radmann
 */
static void cmdFree(u32, char*[]) { readMeminfo(0); }
/**
 * @brief uptime command.
 * @author Érick Radmann
 */
static void cmdUptime(u32, char*[]) { readUptime(0); }
/**
 * @brief uname command.
 * @author Érick Radmann
 */
static void cmdUname(u32, char*[]) { readVersion(0); }
/**
 * @brief random command.
 * @author Érick Radmann
 */
static void cmdRandom(u32, char*[]) { readRandom(0); }
/**
 * @brief whoami command.
 * @author Érick Radmann
 */
static void cmdWhoami(u32, char*[]) { outLine(Vfs::user == Vfs::ROOT ? "root" : "morley"); }
/**
 * @brief clear command.
 * @author Érick Radmann
 */
static void cmdClear(u32, char*[]) { out("\x1b[2J\x1b[H"); }

/**
 * @brief hostname command: shows or changes the name.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdHostname(u32 argc, char* argv[]) {
    if (argc > 1) {
        if (!requireRoot("hostname")) return;
        writePath("hostname", "/etc/hostname", (const u8*)argv[1], strLength(argv[1]), false);
        return;
    }
    char* args[] = { argv[0], (char*)"/etc/hostname" };
    cmdCat(2, args);
}

/**
 * @brief Shows the error of a thread operation.
 * @param cmd command name, used in the error message
 * @param result scheduler result
 * @author Érick Radmann
 */
static void reportResult(const char* cmd, Scheduler::Result result) {
    if (result == Scheduler::Result::NotFound) fail(cmd, "task not found");
    if (result == Scheduler::Result::Critical) fail(cmd, "system task, cannot be changed");
}

/**
 * @brief kill command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdKill(u32 argc, char* argv[]) {
    for (u32 i = 1; i < argc; i++) {
        u32 id;
        if (!parseU32(argv[i], &id)) fail("kill", "invalid id");
        else reportResult("kill", Scheduler::killThread(id));
    }
}

/**
 * @brief renice command.
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdRenice(u32, char* argv[]) {
    u32 id, priority;
    if (!parseU32(argv[1], &id) || !parseU32(argv[2], &priority) || priority > SCHEDULER_MAX_PRIORITY) {
        return fail("renice", "usage: renice <id> <priority 0-31>");
    }
    reportResult("renice", Scheduler::setPriority(id, priority));
}

/**
 * @brief sleep command.
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdSleep(u32, char* argv[]) {
    u32 seconds;
    if (!parseU32(argv[1], &seconds) || seconds > 86400) return fail("sleep", "invalid seconds (0-86400)");
    if (!pauseFor(seconds * 1000)) outLine("^C");
}

void startTask(const char* name, ThreadEntryFunc entry, u32 arg, u32 core) {
    s32 id = Scheduler::createThread(name, entry, (void*)(uintptr_t)arg, 10, 2048, core);
    if (id < 0) return fail("run", "out of memory or task slots");
    outField("Task created, id=", (u32)id, "");
}

bool parsePin(const char* cmd, const char* text, bool output, u32* pin) {
    if (!parseU32(text, pin) || !GpioDriver::isUsable(*pin)) {
        fail(cmd, "invalid or reserved pin (flash: 6-11, UART: 1 and 3)");
        return false;
    }
    if (output && !GpioDriver::isOutputCapable(*pin)) {
        fail(cmd, "pins 34-39 are input only");
        return false;
    }
    return true;
}

/**
 * @brief blink command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdBlink(u32 argc, char* argv[]) {
    u32 pin = StatusLed::PIN, period = 500;
    if (argc > 1 && !parsePin("blink", argv[1], true, &pin)) return;
    if (argc > 2 && (!parseU32(argv[2], &period) || period == 0 || period > 60000)) {
        return fail("blink", "invalid period (1-60000 ms)");
    }
    startTask("blink", blinkTask, pin | period << 8, SCHEDULER_ANY_CORE);
}

/**
 * @brief run command.
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdRun(u32, char* argv[]) {
    if (strEqual(argv[1], "compute")) startTask("demo-compute", demoProcessingTask, 2000000, SCHEDULER_ANY_CORE);
    else if (strEqual(argv[1], "core0")) startTask("demo-core0", demoProcessingTask, 500000, CORE_PRO);
    else if (strEqual(argv[1], "core1")) startTask("demo-core1", demoProcessingTask, 500000, CORE_APP);
    else if (strEqual(argv[1], "spin")) startTask("spin", spinTask, 0, SCHEDULER_ANY_CORE);
    else fail("run", "unknown target");
}

/**
 * @brief gpio command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdGpio(u32 argc, char* argv[]) {
    if (argc == 1) {
        for (u32 pin = 0; pin < 40; pin++) {
            if (!GpioDriver::isUsable(pin)) continue;
            out("GPIO");
            outU32(pin);
            out(pin < 10 ? "   " : "  ");
            readGpio(pin);
        }
        return;
    }
    u32 pin;
    if (!parsePin("gpio", argv[1], false, &pin)) return;
    if (argc == 2) return readGpio(pin);

    const char* action = argv[2];
    if (strEqual(action, "in")) return GpioDriver::setInput(pin, GpioDriver::Pull::None);
    if (strEqual(action, "up") || strEqual(action, "down")) {
        if (!GpioDriver::isPullCapable(pin)) return fail("gpio", "pull-up/down only on pins 5, 16-19 and 21-23");
        return GpioDriver::setInput(pin, action[0] == 'u' ? GpioDriver::Pull::Up : GpioDriver::Pull::Down);
    }
    if (!parsePin("gpio", argv[1], true, &pin)) return;
    if (strEqual(action, "1")) return GpioDriver::write(pin, true);
    if (strEqual(action, "0")) return GpioDriver::write(pin, false);
    if (strEqual(action, "toggle")) return GpioDriver::write(pin, !GpioDriver::read(pin));
    fail("gpio", "invalid action (in, up, down, 0, 1, toggle)");
}

/**
 * @brief led command: explains the LED, and turns the status display on or off.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdLed(u32 argc, char* argv[]) {
    if (argc > 1 && strEqual(argv[1], "auto")) return StatusLed::start();
    if (argc > 1 && strEqual(argv[1], "off")) return GpioDriver::write(StatusLed::PIN, false);
    if (argc > 1) return fail("led", "usage: led [auto|off]");
    out("Status LED: ");
    outLine(StatusLed::isActive() ? "on" : "off (led auto turns it on)");
    out("1 blink         idle, Wi-Fi off\n"
        "2 blinks        idle, Wi-Fi connected\n"
        "3 blinks        SSH session open\n"
        "fast blinking   joining the Wi-Fi\n"
        "slow blinking   Wi-Fi lost, will try again\n"
        "lit             command running\n"
        "quick flashes   error or warning (see dmesg)\n"
        "endless flashes kernel stopped\n");
}

/**
 * @brief Tests whether an address can be accessed.
 *
 * access outside these ranges hangs the CPU
 * @param address address
 * @return true if it can
 * @author Érick Radmann
 */
static bool isMapped(u32 address) {
    return (address & 3) == 0 &&
           ((address >= 0x3FF00000 && address < 0x3FF80000) ||  /* peripherals */
            (address >= 0x3FFAE000 && address < 0x40000000) ||  /* DRAM */
            (address >= 0x40078000 && address < 0x400A0000));   /* IRAM */
}

/**
 * @brief Parses and validates an address.
 * @param cmd command name, used in the error message
 * @param text text to parse
 * @param address receives the address
 * @return false if invalid (the error was already shown)
 * @author Érick Radmann
 */
static bool parseAddress(const char* cmd, const char* text, u32* address) {
    if (parseU32(text, address) && isMapped(*address)) return true;
    fail(cmd, "invalid address or not 4-byte aligned");
    return false;
}

/**
 * @brief peek command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdPeek(u32 argc, char* argv[]) {
    u32 address, count = 1;
    if (!parseAddress("peek", argv[1], &address)) return;
    if (argc > 2 && (!parseU32(argv[2], &count) || count > 64)) return fail("peek", "invalid count (up to 64)");
    /* the whole range must be valid, not only its start */
    if (count == 0 || !isMapped(address + 4 * (count - 1))) return fail("peek", "invalid range");
    for (u32 i = 0; i < count; i++) {
        outHex(address + 4 * i, 8);
        out(": ");
        outHex(readReg32(address + 4 * i), 8);
        outChar('\n');
    }
}

/**
 * @brief poke command.
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdPoke(u32, char* argv[]) {
    u32 address, value;
    if (!parseAddress("poke", argv[1], &address)) return;
    if (!parseU32(argv[2], &value)) return fail("poke", "invalid value");
    writeReg32(address, value);
}

bool saveFiles(const char* cmd) {
    Persist::Result result = Persist::save();
    if (result == Persist::Result::NoFlash) fail(cmd, "the flash did not respond");
    if (result == Persist::Result::TooBig) fail(cmd, "too many files for the flash area (128 KB)");
    if (result == Persist::Result::WriteError) fail(cmd, "write error; the previous copy is still valid");
    return result == Persist::Result::Ok;
}

/**
 * @brief sync command.
 * @author Érick Radmann
 */
static void cmdSync(u32, char*[]) {
    saveFiles("sync");
}

/**
 * @brief Shows generated text as it is produced.
 * @param text bytes to show
 * @param length number of bytes
 * @return false after Ctrl+C or a closed session
 * @author Érick Radmann
 */
static bool showGenerated(const char* text, u32 length) {
    for (u32 i = 0; i < length; i++) outChar(text[i]);
    terminal.flush();
    char c;
    return !(terminal.get(&c) && c == CTRL_C) && terminal.isOpen();
}

/**
 * @brief ai command: continues a text with the local language model.
 * @author Érick Radmann
 */
static void cmdAi(u32 argc, char* argv[]) {
    Llama::Options options = { 200, 0.8f, readReg32(RNG_DATA_REG) ^ ClockDriver::micros() };
    u32 at = 1;
    while (at + 1 < argc && argv[at][0] == '-') {
        u32 value;
        if (!parseU32(argv[at + 1], &value)) return fail("ai", "invalid number");
        if (strEqual(argv[at], "-n") && value > 0) options.maxTokens = value;
        else if (strEqual(argv[at], "-t") && value <= 200) options.temperature = (float)value * 0.01f;
        else if (strEqual(argv[at], "-s")) options.seed = value;
        else return fail("ai", "options: -n tokens, -t temperature in % (0-200), -s seed");
        at += 2;
    }
    char prompt[SHELL_LINE_MAX];
    u32 length = 0;
    for (; at < argc; at++) {
        for (const char* p = argv[at]; *p != '\0'; p++) prompt[length++] = *p;
        if (at + 1 < argc) prompt[length++] = ' ';
    }
    prompt[length] = '\0';

    Llama::Stats stats;
    const char* problem = Llama::generate(prompt, options, showGenerated, &stats);
    if (problem != nullptr) return fail("ai", problem);
    outChar('\n');
    if (capture != nullptr || stats.microseconds < 1000) return; /* only the text goes to files and pipes */
    u32 rate = stats.tokens * 10000u / (stats.microseconds / 1000u);
    out("[");
    outU32(stats.tokens);
    out(" tokens, ");
    outU32(rate / 10);
    outChar('.');
    outU32(rate % 10);
    outLine(" tokens/s]");
}

#define WIFI_FILE "/etc/wifi" /* network name and key, one per line */
#define WIFI_JOIN_MS 40000u

bool overNetwork = false;
bool overBluetooth = false;

void outAddress(u32 address) {
    for (u32 i = 0; i < 4; i++) {
        outU32(address >> (24 - 8 * i) & 0xFF);
        if (i < 3) outChar('.');
    }
}

static bool loggedOut; /* the console waits for a name and a password */
static bool serveWaiting(u32 length);

/**
 * @brief Reads a line; what is shown goes to the terminal even inside a pipe.
 * @param prompt text shown first
 * @param text receives the line
 * @param capacity size of text
 * @param isShown true to show what is typed
 * @return false after Ctrl+C, Ctrl+D or a closed session, or if a network session ran meanwhile
 * @author Érick Radmann
 */
static bool readAnswer(const char* prompt, char* text, u32 capacity, bool isShown) {
    Capture* outer = capture;
    capture = nullptr;
    out(prompt);
    u32 length = 0;
    bool first = true, done = false, wasServed = false;
    while (terminal.isOpen() && !done && !wasServed) {
        char c;
        if (!terminal.get(&c)) {
            wasServed = loggedOut && serveWaiting(0);
            Scheduler::yield();
            continue;
        }
        if (c == CTRL_C || c == CTRL_D) break;
        done = c == '\r' || (c == '\n' && !first); /* a first '\n' still belongs to the command line */
        first = false;
        if (c == 0x7F || c == 0x08) {
            if (length > 0 && isShown) out("\b \b");
            length -= length > 0;
        } else if ((u8)c >= ' ' && length < capacity - 1) {
            text[length++] = c;
            if (isShown) outChar(c);
        }
    }
    text[length] = '\0';
    outLine(done || wasServed ? "" : "^C");
    capture = outer;
    return done;
}

bool readSecret(const char* prompt, char* text, u32 capacity) { return readAnswer(prompt, text, capacity, false); }

/**
 * @brief Joins the network stored in WIFI_FILE, if any.
 * @author Érick Radmann
 */
static void joinSaved() {
    VfsNode* file = Vfs::resolvePath(Vfs::getRoot(), WIFI_FILE);
    if (file == nullptr || file->type != VfsNodeType::File) return;
    char name[33];
    u8 key[32];
    u32 at = 0, digits = 0;
    while (at < file->dataSize && at < 32 && file->dataBuffer[at] != '\n') {
        name[at] = (char)file->dataBuffer[at];
        at++;
    }
    name[at++] = '\0';
    for (; at < file->dataSize && digits < 64; at++, digits++) {
        u8 c = file->dataBuffer[at];
        u8 value = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 255;
        if (value == 255) break;
        key[digits / 2] = (u8)(key[digits / 2] << 4 | value);
    }
    const char* problem = digits != 0 && digits != 64 ? "invalid " WIFI_FILE : Station::join(name, digits == 64 ? key : nullptr, true);
    if (problem != nullptr) KernelLog::Line("wifi", KernelLog::Level::Warning) << problem;
}

/**
 * @brief Closes the files with secrets to other users; copies saved by older versions have no permissions.
 * @author Érick Radmann
 */
static void protectSecrets() {
    VfsNode* wifi = Vfs::resolvePath(Vfs::getRoot(), WIFI_FILE);
    if (wifi != nullptr) wifi->mode = 0600;
    VfsNode* shadow = Vfs::resolvePath(Vfs::getRoot(), "/etc/shadow");
    if (shadow != nullptr) shadow->mode = 0600;
    VfsNode* web = Vfs::resolvePath(Vfs::getRoot(), "/etc/web");
    if (web != nullptr) web->mode = 0600;
    for (VfsNode* n = Vfs::resolvePath(Vfs::getRoot(), "/etc/ssh")->firstChild; n != nullptr; n = n->nextSibling) n->mode = 0600;
}

/**
 * @brief Asks for the password, joins a network and stores it for the next boots.
 * @param name network name
 * @author Érick Radmann
 */
static void joinNetwork(const char* name) {
    char password[64];
    if (!readSecret("Password (empty for an open network): ", password, sizeof(password))) return;
    u32 length = strLength(password);
    if (length != 0 && length < 8) return fail("wifi", "the password must have 8 to 63 characters");
    if (strLength(name) > 32) return fail("wifi", "the network name must have up to 32 characters");
    u8 key[32];
    if (length != 0) wpaPasswordKey(password, length, name, strLength(name), key);
    const char* problem = Station::join(name, length != 0 ? key : nullptr, false);
    if (problem != nullptr) return fail("wifi", problem);

    u32 start = Scheduler::currentTick();
    while (Ip::address() == 0) {
        char c;
        bool cancelled = terminal.get(&c) && c == CTRL_C;
        if (cancelled) outLine("^C");
        if (Station::state() == Station::State::Failed) fail("wifi", Station::problem());
        else if (Scheduler::currentTick() - start > WIFI_JOIN_MS) fail("wifi", "the network gave no address");
        else if (!cancelled) {
            Scheduler::yield();
            continue;
        }
        Station::leave();
        return joinSaved(); /* back to the previous network */
    }
    out("Connected. Address: ");
    outAddress(Ip::address());
    outChar('\n');

    static const char digits[] = "0123456789abcdef";
    char text[33 + 65];
    u32 at = 0;
    while (name[at] != '\0') {
        text[at] = name[at];
        at++;
    }
    text[at++] = '\n';
    /* the key opens this network, but does not reveal the password */
    for (u32 i = 0; i < 32 && length != 0; i++) {
        text[at++] = digits[key[i] >> 4];
        text[at++] = digits[key[i] & 15];
    }
    text[at++] = '\n';
    if (!writePath("wifi", WIFI_FILE, (const u8*)text, at, false)) return;
    protectSecrets();
    if (saveFiles("wifi")) outLine("Saved: this network will be joined at every boot.");
}

/**
 * @brief wifi command: lists networks, joins and leaves them.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdWifi(u32 argc, char* argv[]) {
    if (strEqual(argv[1], "status")) {
        static const char* const names[] = { "off", "joining", "connected", "waiting to try again", "failed" };
        out(names[(u32)Station::state()]);
        if (Station::state() != Station::State::Off) {
            out(": ");
            out(Station::networkName());
        }
        outChar('\n');
        if (Station::state() == Station::State::Joined) {
            out("signal  -");
            outU32((u32)-Station::signal());
            out(" dBm\naddress ");
            outAddress(Ip::address());
            outChar('\n');
        } else if (Station::problem() != nullptr) {
            outLine(Station::problem());
        }
        return;
    }
    if (!requireRoot("wifi")) return;
    bool isJoin = strEqual(argv[1], "join") && argc == 3;
    if (isJoin || strEqual(argv[1], "leave")) {
        if (overNetwork) return fail("wifi", "this session depends on the current network; use the serial console");
        if (isJoin) return joinNetwork(argv[2]);
        Station::leave();
        VfsNode* file = Vfs::resolvePath(Vfs::getRoot(), WIFI_FILE);
        if (file != nullptr && Vfs::removeNode(file)) saveFiles("wifi");
        return;
    }
    if (!strEqual(argv[1], "scan")) return fail("wifi", "usage: wifi scan | join NAME | leave | status");
    if (Station::state() != Station::State::Off && Station::state() != Station::State::Failed) {
        return fail("wifi", "the radio is in use; run wifi leave first");
    }
    Wifi::Network networks[24];
    u32 count = 0;
    const char* problem = Wifi::scan(networks, sizeof(networks) / sizeof(networks[0]), &count);
    if (problem != nullptr) return fail("wifi", problem);
    outLine("CH  SIGNAL   SECURITY  BSSID         NAME");
    for (u32 i = 0; i < count; i++) {
        const Wifi::Network& n = networks[i];
        if (n.channel < 10) outChar(' ');
        outU32(n.channel);
        out("  -");
        outU32((u32)-n.rssi);
        out(n.rssi > -10 ? "   dBm  " : n.rssi > -100 ? "  dBm  " : " dBm  ");
        out(n.secured ? "yes       " : "open      ");
        for (u8 byte : n.bssid) outHex(byte, 2);
        out("  ");
        outLine(n.name[0] != '\0' ? n.name : "(hidden)");
    }
}

/**
 * @brief dmesg command: shows the kernel log.
 * @author Érick Radmann
 */
static void cmdDmesg(u32, char*[]) {
    KernelLog::replay(outChar);
}

/**
 * @brief exit command: goes back from su, or ends the SSH session.
 * @author Érick Radmann
 */
static void cmdExit(u32, char*[]) {
    if (Accounts::leave()) return; /* back from su */
    if (terminal.get == SshServer::tryGetChar) exitRequested = true;
    else if (Accounts::hasPassword(Vfs::ROOT)) loggedOut = true;
    else fail("exit", "the console cannot be closed while root has no password (run passwd)");
}

/**
 * @brief sshd command: serves one SSH connection through the UART.
 * @author Érick Radmann
 */
static void cmdSshd(u32, char*[]) {
    if (terminal.get == SshServer::tryGetChar) fail("sshd", "already in an SSH session");
    else sshRequested = true; /* handled by runLoop, outside the current command */
}

/**
 * @brief reboot command.
 * @author Érick Radmann
 */
static void cmdReboot(u32, char*[]) {
    if (!saveFiles("reboot")) return;
    outLine("Restarting...");
    terminal.flush();
    Scheduler::sleepTicks(20); /* lets the UART finish sending */
    setRegBits(RTC_CNTL_OPTIONS0_REG, RTC_CNTL_SW_SYS_RST_BIT);
    for (;;) {
    }
}

/**
 * @brief panic command: runs an illegal instruction.
 * @author Érick Radmann
 */
static void cmdPanic(u32, char*[]) {
    __asm__ volatile("ill");
}

static void cmdHistory(u32, char*[]);

#define GROUP(title) { title, nullptr, 0, false, "", "" }

const Command commands[] = {
    GROUP("FILES"),
    { "ls",       cmdLs,       0, false, "ls [-l] [path]",              "list a directory" },
    { "tree",     cmdTree,     0, false, "tree [dir]",                  "show the directory tree" },
    { "find",     cmdFind,     1, false, "find <dir> [text]",           "search by part of the name" },
    { "cd",       cmdCd,       0, false, "cd [dir]",                    "change directory (no dir: /home)" },
    { "pwd",      cmdPwd,      0, false, "pwd",                         "show the current directory" },
    { "mkdir",    cmdMkdir,    1, false, "mkdir [-p] <dir...>",         "create directories (-p: and their parents)" },
    { "rmdir",    cmdRmdir,    1, false, "rmdir <dir>",                 "remove an empty directory" },
    { "touch",    cmdTouch,    1, false, "touch <file...>",             "create empty files" },
    { "rm",       cmdRm,       1, false, "rm [-rf] <name...>",          "remove (-r: with its contents)" },
    { "cp",       cmdCp,       2, false, "cp [-r] <source> <dest>",     "copy a file (-r: a directory)" },
    { "mv",       cmdMv,       2, false, "mv <source> <dest>",          "move or rename" },
    { "stat",     cmdStat,     1, false, "stat <path>",                 "type, size, owner and permissions" },
    { "file",     cmdFile,     1, false, "file <path>",                 "tell what a file looks like" },
    { "du",       cmdDu,       0, false, "du [dir]",                    "space used by each directory" },
    { "df",       cmdDf,       0, false, "df",                          "file system usage" },
    { "chmod",    cmdChmod,    2, false, "chmod <644|+w|-w> <path...>", "change permissions" },
    { "chown",    cmdChown,    2, true,  "chown <user> <path...>",      "change the owner" },
    { "basename", cmdPath,     1, false, "basename <path>",             "last part of a path" },
    { "dirname",  cmdPath,     1, false, "dirname <path>",              "path without the last part" },
    { "realpath", cmdPath,     1, false, "realpath <path>",             "absolute path" },
    { "sync",     cmdSync,     0, false, "sync",                        "save the files to flash" },

    GROUP("TEXT"),
    { "cat",      cmdCat,      0, false, "cat <file...>",               "show the contents" },
    { "less",     cmdLess,     0, false, "less [file]",                 "one page at a time (space, b, q)" },
    { "more",     cmdLess,     0, false, "more [file]",                 "same as less" },
    { "nano",     cmdNano,     1, false, "nano <file>",                 "edit a file (Ctrl+O saves, Ctrl+X leaves)" },
    { "head",     cmdHead,     0, false, "head [-n N] [file]",          "show the first lines" },
    { "tail",     cmdHead,     0, false, "tail [-n N] [file]",          "show the last lines" },
    { "grep",     cmdGrep,     1, false, "grep [-ivnc] <text> [file]",  "lines containing the text" },
    { "sed",      cmdSed,      1, false, "sed [-i] s/old/new/[g] [file]", "replace text" },
    { "sort",     cmdSort,     0, false, "sort [-rnu] [file]",          "sort lines" },
    { "uniq",     cmdUniq,     0, false, "uniq [-c] [file]",            "join equal neighbour lines (-c: count)" },
    { "cut",      cmdCut,      2, false, "cut -d <char> -f <N> [file]", "one field of each line" },
    { "tr",       cmdTr,       1, false, "tr [-d] <set> [new set]",     "replace or delete characters of the pipe" },
    { "nl",       cmdLines,    0, false, "nl [file]",                   "number the lines" },
    { "rev",      cmdLines,    0, false, "rev [file]",                  "lines written backwards" },
    { "tac",      cmdLines,    0, false, "tac [file]",                  "last line first" },
    { "wc",       cmdWc,       0, false, "wc [-lwc] [file]",            "count lines, words and bytes" },
    { "tee",      cmdTee,      1, false, "tee [-a] <file>",             "show the pipe and write it to a file" },
    { "cmp",      cmdCmp,      2, false, "cmp <file> <file>",           "tell where two files differ" },
    { "diff",     cmdCmp,      2, false, "diff <file> <file>",          "first line where two files differ" },
    { "hexdump",  cmdHexdump,  0, false, "hexdump [file]",              "show the bytes in hexadecimal" },
    { "base64",   cmdBase64,   0, false, "base64 [-d] [file]",          "encode (-d: decode)" },
    { "cksum",    cmdSum,      0, false, "cksum [file]",                "CRC-32 and size" },
    { "sha256sum", cmdSum,     0, false, "sha256sum [file]",            "SHA-256" },
    { "write",    cmdWrite,    2, false, "write <file> <text>",         "write text (overwrites)" },
    { "append",   cmdAppend,   2, false, "append <file> <text>",        "add text to the end" },
    { "echo",     cmdEcho,     0, false, "echo [-n] <text>",            "show the text (-n: without a line break)" },
    { "seq",      cmdSeq,      1, false, "seq [first] <last>",          "count" },

    GROUP("USERS"),
    { "sudo",     cmdSudo,     1, false, "sudo <command>",              "run one command as root" },
    { "su",       cmdSu,       0, false, "su [root|morley]",            "change the user (exit goes back)" },
    { "passwd",   cmdPasswd,   0, false, "passwd [-d] [root|morley]",   "set a password (-d: remove it)" },
    { "whoami",   cmdWhoami,   0, false, "whoami",                      "current user" },
    { "id",       cmdId,       0, false, "id",                          "user number" },
    { "who",      cmdWho,      0, false, "who",                         "user and where the session comes from" },

    GROUP("TASKS AND SCRIPTS"),
    { "ps",       cmdPs,       0, false, "ps",                          "list tasks" },
    { "top",      cmdTop,      0, false, "top",                         "processor used by each task" },
    { "selftest", cmdSelftest, 0, false, "selftest",                    "check memory, tasks and locks" },
    { "kill",     cmdKill,     1, true,  "kill <id...>",                "end tasks" },
    { "pkill",    cmdPgrep,    1, true,  "pkill <name>",                "end tasks by name" },
    { "pgrep",    cmdPgrep,    1, false, "pgrep <name>",                "find tasks by name" },
    { "renice",   cmdRenice,   2, true,  "renice <id> <0-31>",          "change the priority" },
    { "run",      cmdRun,      1, false, "run <compute|core0|core1|spin>", "start an example task" },
    { "sh",       cmdSh,       0, false, "sh [file]",                   "run the lines of a file" },
    { "time",     cmdTime,     1, false, "time <command>",              "measure how long a command takes" },
    { "watch",    cmdWatch,    1, false, "watch [-n seconds] <command>", "repeat a command until Ctrl+C" },
    { "xargs",    cmdXargs,    1, false, "xargs <command>",             "use the words of the pipe as arguments" },
    { "sleep",    cmdSleep,    1, false, "sleep <seconds>",             "wait (Ctrl+C cancels)" },
    { "test",     cmdTest,     1, false, "test <-e|-f|-d path | a = b | a -lt b>", "condition for && and ||" },
    { "[",        cmdTest,     1, false, "[ condition ]",               "same as test" },
    { "true",     cmdTrue,     0, false, "true",                        "always works" },
    { "false",    cmdTrue,     0, false, "false",                       "always fails" },

    GROUP("HARDWARE"),
    { "gpio",     cmdGpio,     0, true,  "gpio [pin] [in|up|down|0|1|toggle]", "read or control pins" },
    { "blink",    cmdBlink,    0, true,  "blink [pin] [ms]",            "blink a pin in the background" },
    { "led",      cmdLed,      0, true,  "led [auto|off]",              "what the board LED is showing" },
    { "adc",      cmdAdc,      0, true,  "adc [pin]",                   "voltage of the analog pins" },
    { "pwm",      cmdPwm,      0, true,  "pwm [pin] [Hz %|off]",        "square wave, for brightness, sound and servos" },
    { "i2cdetect", cmdI2cDetect, 0, true, "i2cdetect",                  "devices on the I2C bus (SDA 21, SCL 22)" },
    { "i2cget",   cmdI2cGet,   2, true,  "i2cget <device> <register> [count]", "read registers of an I2C device" },
    { "i2cset",   cmdI2cSet,   3, true,  "i2cset <device> <register> <value>", "write a register of an I2C device" },
    { "sensors",  cmdSensors,  0, true,  "sensors",                     "temperature inside the chip" },
    { "lshw",     cmdLshw,     0, false, "lshw",                        "identify the hardware" },
    { "peek",     cmdPeek,     1, true,  "peek <address> [words]",      "read registers or memory" },
    { "poke",     cmdPoke,     2, true,  "poke <address> <value>",      "write to a register or memory" },
    { "random",   cmdRandom,   0, false, "random",                      "hardware random number" },
    { "lscpu",    cmdCpu,      0, false, "lscpu",                       "processor" },
    { "nproc",    cmdCpu,      0, false, "nproc",                       "number of cores" },
    { "arch",     cmdCpu,      0, false, "arch",                        "processor type" },
    { "lsblk",    cmdLsblk,    0, false, "lsblk",                       "how the flash is divided" },
    { "mount",    cmdLsblk,    0, false, "mount",                       "where the directories are stored" },
    { "free",     cmdFree,     0, false, "free",                        "memory usage" },
    { "meminfo",  cmdFree,     0, false, "meminfo",                     "same as free" },

    GROUP("NETWORK"),
    { "wifi",     cmdWifi,     1, false, "wifi <scan|join NAME|leave|status>", "list, join or leave Wi-Fi networks" },
    { "bluetooth", cmdBluetooth, 1, false, "bluetooth <on|off|status|scan>", "SSH over Bluetooth, and devices around" },
    { "web",      cmdWeb,      1, false, "web <on|off|status|password|pins LIST>", "page to see and control the board" },
    { "ping",     cmdPing,     1, false, "ping [-c count] <host>",      "test the way to a machine" },
    { "traceroute", cmdTraceroute, 1, false, "traceroute <host>",       "routers on the way to a machine" },
    { "host",     cmdHost,     1, false, "host <name>",                 "address of a name" },
    { "nslookup", cmdHost,     1, false, "nslookup <name>",             "same as host" },
    { "wget",     cmdWget,     1, false, "wget [-O file] <http://...>", "download to a file" },
    { "curl",     cmdWget,     1, false, "curl [-o file] <http://...>", "download and show" },
    { "nc",       cmdNc,       2, false, "nc <host> <port>",            "talk to a TCP port" },
    { "ntpdate",  cmdNtpdate,  0, true,  "ntpdate [server]",            "set the clock from the Internet" },
    { "ifconfig", cmdIfconfig, 0, false, "ifconfig",                    "address and traffic" },
    { "ip",       cmdRoute,    0, false, "ip [addr|route|neigh]",       "address, router and neighbours" },
    { "route",    cmdRoute,    0, false, "route",                       "router in use" },
    { "arp",      cmdArp,      0, false, "arp",                         "known machines of the local network" },
    { "netstat",  cmdNetstat,  0, false, "netstat",                     "open ports and connections" },
    { "ss",       cmdNetstat,  0, false, "ss",                          "same as netstat" },
    { "hostname", cmdHostname, 0, false, "hostname [name]",             "show or change the machine name" },
    { "sshd",     cmdSshd,     0, true,  "sshd",                        "serve one SSH connection (use tools/morley-ssh.py)" },

    GROUP("SYSTEM"),
    { "ai",       cmdAi,       0, false, "ai [-n N] [-t %] [-s N] [text]", "continue a text with the local language model" },
    { "date",     cmdDate,     0, false, "date [-s \"YYYY-MM-DD HH:MM\"]", "show or set the clock" },
    { "uptime",   cmdUptime,   0, false, "uptime",                      "time since boot" },
    { "uname",    cmdUname,    0, false, "uname",                       "system version" },
    { "dmesg",    cmdDmesg,    0, false, "dmesg",                       "show the kernel log" },
    { "logger",   cmdLogger,   1, false, "logger <text>",               "add a line to the kernel log" },
    { "history",  cmdHistory,  0, false, "history",                     "recent commands" },
    { "help",     cmdHelp,     0, false, "help",                        "show this list" },
    { "man",      cmdMan,      1, false, "man <command>",               "how to use one command" },
    { "which",    cmdMan,      1, false, "which <command>",             "where a command is" },
    { "clear",    cmdClear,    0, false, "clear",                       "clear the screen" },
    { "exit",     cmdExit,     0, false, "exit",                        "go back from su, or end the session" },
    { "reboot",   cmdReboot,   0, true,  "reboot",                      "save the files and restart the board" },
    { "poweroff", cmdPoweroff, 0, true,  "poweroff",                    "save the files and sleep until EN is pressed" },
    { "halt",     cmdPoweroff, 0, true,  "halt",                        "same as poweroff" },
    { "panic",    cmdPanic,    0, true,  "panic",                       "crash the kernel on purpose (test)" },
};
const u32 commandCount = sizeof(commands) / sizeof(commands[0]);

/* ----------------------------------------------------------- command line */

static char lineBuffer[SHELL_LINE_MAX];
static char history[1024];    /* the last lines, one after the other, each with its final zero */
static u32 historyUsed, historyKept;
static u32 historyCount = 0; /* total typed so far */
static u8 historyUser = Vfs::ROOT;

/**
 * @brief Line of the history.
 * @param number its number, one of the last historyKept
 * @return text
 * @author Érick Radmann
 */
static const char* historyLine(u32 number) {
    const char* line = history;
    for (u32 skip = number + historyKept - historyCount; skip > 0; skip--) line += strLength(line) + 1;
    return line;
}

/**
 * @brief Adds a line to the history; the oldest ones leave to give it room.
 * @param line text, shorter than SHELL_LINE_MAX
 * @author Érick Radmann
 */
static void keepHistory(const char* line) {
    u32 size = strLength(line) + 1;
    while (historyUsed + size > sizeof(history)) {
        u32 oldest = strLength(history) + 1;
        historyUsed -= oldest;
        historyKept--;
        for (u32 i = 0; i < historyUsed; i++) history[i] = history[i + oldest];
    }
    for (u32 i = 0; i < size; i++) history[historyUsed++] = line[i];
    historyKept++;
    historyCount++;
}

/**
 * @brief Erases the history when the user changes: a command may contain something private.
 * @author Érick Radmann
 */
static void guardHistory() {
    if (Vfs::user == historyUser) return;
    historyUser = Vfs::user;
    historyCount = 0;
    historyUsed = historyKept = 0;
    crypto_wipe(history, sizeof(history));
}

/**
 * @brief history command.
 * @author Érick Radmann
 */
static void cmdHistory(u32, char*[]) {
    for (u32 i = historyCount - historyKept; i < historyCount; i++) {
        outU32(i + 1);
        out("  ");
        outLine(historyLine(i));
    }
}

/* operators are recognised by their pointer, so a quoted "|" is plain text */
static char opPipe[] = "|";
static char opWrite[] = ">";
static char opAppend[] = ">>";
static char opNext[] = ";";
static char opAnd[] = "&&";
static char opOr[] = "||";

/**
 * @brief Words of a line; on the heap, because a script runs lines inside a command.
 * @author Érick Radmann
 */
struct Words {
    char text[SHELL_LINE_MAX * 2];  /* worst case: every character with its own '\0' */
    char* argv[SHELL_LINE_MAX + 1]; /* ";;;..." produces one word per character */
    u32 argc;
};

/**
 * @brief Splits a line into arguments and operators.
 *
 * false if a closing quote is missing
 * @param line typed line
 * @param words receives the words
 * @return false if a closing quote is missing
 * @author Érick Radmann
 */
static bool tokenize(const char* line, Words* words) {
    char* w = words->text;
    char** argv = words->argv;
    u32* argc = &words->argc;
    *argc = 0;
    for (;;) {
        while (*line == ' ') line++;
        if (*line == '\0' || *line == '#') return true;
        if (*line == ';') {
            argv[(*argc)++] = opNext;
            line++;
        } else if ((*line == '&' || *line == '|') && line[1] == line[0]) {
            argv[(*argc)++] = *line == '&' ? opAnd : opOr;
            line += 2;
        } else if (*line == '|') {
            argv[(*argc)++] = opPipe;
            line++;
        } else if (*line == '>') {
            bool append = line[1] == '>';
            argv[(*argc)++] = append ? opAppend : opWrite;
            line += append ? 2 : 1;
        } else {
            argv[(*argc)++] = w;
            char quote = '\0';
            for (; *line != '\0'; line++) {
                if (quote != '\0') {
                    if (*line == quote) quote = '\0';
                    else *w++ = *line;
                } else if (*line == '"' || *line == '\'') {
                    quote = *line;
                } else if (*line == ' ' || *line == '|' || *line == '>' || *line == ';' || (*line == '&' && line[1] == '&')) {
                    break;
                } else {
                    *w++ = *line;
                }
            }
            if (quote != '\0') return false;
            *w++ = '\0';
        }
    }
}

void runCommand(u32 argc, char* argv[]) {
    const char* name = argv[0];
    /* /bin/ls -> ls */
    static const char prefix[] = "/bin/";
    u32 n = 0;
    while (n < 5 && name[n] == prefix[n]) n++;
    if (n == 5) name += 5;

    for (u32 i = 0; i < commandCount; i++) {
        if (commands[i].run == nullptr || !strEqual(name, commands[i].name)) continue;
        if (commands[i].needsRoot && !requireRoot(name)) return;
        if (argc - 1 < commands[i].minArgs) {
            fail("usage", commands[i].usage);
        } else {
            commands[i].run(argc, argv);
        }
        return;
    }
    fail(name, "unknown command (type 'help')");
}

/**
 * @brief Runs commands chained by pipes, with redirection.
 * @param argc number of words
 * @param argv words
 * @author Érick Radmann
 */
static void runPipeline(u32 argc, char* argv[]) {
    /* a script runs lines while the output and the input belong to its own command */
    Capture* outerCapture = capture;
    const u8* outerData = pipeData;
    u32 outerLength = pipeLength;
    bool outerPipe = hasPipe;
    Capture input = {};
    hasPipe = false;
    for (u32 start = 0; start < argc;) {
        u32 end = start;
        while (end < argc && argv[end] != opPipe) end++;
        bool piped = end < argc;

        /* removes "> file" from the arguments */
        char* target = nullptr;
        bool append = false;
        bool valid = !(piped && end + 1 == argc);
        u32 count = 0;
        for (u32 i = start; i < end; i++) {
            if (argv[i] == opWrite || argv[i] == opAppend) {
                append = argv[i] == opAppend;
                if (target != nullptr || i + 1 >= end || argv[i + 1] == opWrite || argv[i + 1] == opAppend) valid = false;
                else target = argv[++i];
            } else {
                argv[start + count++] = argv[i];
            }
        }
        if (!valid || count == 0 || (piped && target != nullptr)) {
            fail("shell", "syntax error near '|' or '>'");
            break;
        }

        Capture output = {};
        if (piped || target != nullptr) capture = &output;
        StatusLed::command(true);
        runCommand(count, argv + start);
        StatusLed::command(false);
        capture = outerCapture;

        kernelHeapFree(input.data);
        input = output;
        if (output.outOfMemory) {
            fail("shell", "out of memory for the output, nothing was written");
            break;
        }
        if (target != nullptr) saveCapture("shell", target, &input, append);
        pipeData = input.data;
        pipeLength = input.length;
        hasPipe = piped;
        start = end + 1;
    }
    kernelHeapFree(input.data);
    pipeData = outerData;
    pipeLength = outerLength;
    hasPipe = outerPipe;
}

void processLine(const char* line) {
    Words* words = (Words*)kernelHeapAlloc(sizeof(Words), 4);
    if (words == nullptr) return fail("shell", "out of memory");
    char* before = opNext;
    if (!tokenize(line, words)) fail("shell", "missing closing quote");
    else for (u32 start = 0; start < words->argc;) {
        u32 end = start;
        char** argv = words->argv;
        while (end < words->argc && argv[end] != opNext && argv[end] != opAnd && argv[end] != opOr) end++;
        if (end == start || (end + 1 == words->argc && argv[end] != opNext)) {
            fail("shell", "syntax error near ';', '&&' or '||'");
            break;
        }
        if (before == opNext || (before == opAnd) == !commandFailed) {
            commandFailed = false;
            runPipeline(end - start, argv + start);
        }
        before = end < words->argc ? argv[end] : opNext;
        start = end + 1;
    }
    kernelHeapFree((u8*)words);
}

/**
 * @brief Shows the prompt.
 * @author Érick Radmann
 */
static void printPrompt() {
    if (loggedOut) return;
    guardHistory();
    outPath(cwd);
    out(Vfs::user == Vfs::ROOT ? " # " : " $ ");
}

/**
 * @brief Replaces the line being edited, on screen and in the buffer.
 * @param oldLength length of the current line
 * @param text new line
 * @return length of the new line
 * @author Érick Radmann
 */
static u32 replaceLine(u32 oldLength, const char* text) {
    while (oldLength-- > 0) out("\b \b");
    u32 length = 0;
    for (; text[length] != '\0'; length++) {
        lineBuffer[length] = text[length];
        outChar(text[length]);
    }
    return length;
}

static void interact();

/**
 * @brief Runs an authenticated SSH session.
 * @param command command to run, or nullptr for interactive mode
 * @param hasTerminal true if the client asked for a terminal
 * @return 0, or 1 if the command failed
 * @author Érick Radmann
 */
static u32 sshSession(const char* command, bool hasTerminal) {
    VfsNode* consoleDirectory = cwd;
    Accounts::Session console = Accounts::begin(SshServer::user());
    bool consoleLoggedOut = loggedOut;
    loggedOut = false;
    guardHistory();
    terminal = { SshServer::tryGetChar, SshServer::putChar, SshServer::flush, SshServer::isOpen, hasTerminal };
    cwd = homeDir;
    commandFailed = false;
    exitRequested = false;
    StatusLed::session(true);
    if (command != nullptr) {
        processLine(command);
    } else {
        interact();
        commandFailed = false;
    }
    terminal.flush();
    StatusLed::session(false);
    Accounts::end(console);
    loggedOut = consoleLoggedOut;
    terminal = uartTerminal;
    exitRequested = false;
    /* the session may have removed the directory the console was in */
    bool exists = false;
    u32 depth = 0;
    for (VfsNode* n = Vfs::getRoot(); n != nullptr; n = Vfs::nextInTree(n, Vfs::getRoot(), &depth)) {
        if (n == consoleDirectory && n->type == VfsNodeType::Directory) exists = true;
    }
    cwd = exists ? consoleDirectory : homeDir;
    return commandFailed ? 1 : 0;
}

/**
 * @brief Hands the UART to the SSH server until the connection ends.
 * @author Érick Radmann
 */
static void serveSsh() {
    sshRequested = false;
    const char* problem = SshServer::serve(sshSession);
    if (problem != nullptr) fail("sshd", problem);
}

static bool consoleWanted; /* Ctrl+C typed on the console during a network session */
static bool consoleTold;   /* another key was typed, and answered with the reason for the wait */

static Connection* sshClient;
static u32 waitMs, waitSince; /* no network session starts in this time, after one that did not log in */
#define WAIT_LAST_MS 32000u

/**
 * @brief Tells whether a network session may go on.
 * @return false after the client left or the console was asked for
 * @author Érick Radmann
 */
static bool networkIsOpen() {
    char c;
    while (UartDriver::tryGetChar(&c)) {
        if (c == CTRL_C) consoleWanted = true;
        else if (!consoleTold) UartDriver::putString("\r\nConsole in use by an SSH session. Ctrl+C ends it.\r\n");
        consoleTold = true;
    }
    return !consoleWanted && (overBluetooth ? Bluetooth::isOpen() : Ip::isOpen(sshClient));
}

/**
 * @brief Serves the SSH client that connected through the Wi-Fi or the Bluetooth, without showing it on the console.
 *
 * shortcut: the console waits until the client leaves, because all shell state is
 * shared; give each session its own state to serve both at the same time
 * @param length characters typed so far on the console line, which are kept
 * @author Érick Radmann
 */
static void serveNetwork(u32 length) {
    static const SshServer::Transport network = {
        [](char* c) { return Ip::read(sshClient, c); },
        [](const u8* data, u32 n) { Ip::write(sshClient, data, n); }, networkIsOpen };
    static const SshServer::Transport bluetooth = { Bluetooth::read, Bluetooth::write, networkIsOpen };
    char typed[SHELL_LINE_MAX]; /* the session uses the same line buffer */
    for (u32 i = 0; i < length; i++) typed[i] = lineBuffer[i];
    if (sshClient == nullptr) {
        KernelLog::Line("ssh") << "connection from the Bluetooth";
    } else {
        Ip::Peer client;
        Ip::connection(0, &client);
        u32 peer = client.address;
        KernelLog::Line("ssh") << "connection from " << (peer >> 24) << "." << (peer >> 16 & 0xFF) << "." << (peer >> 8 & 0xFF)
                               << "." << (peer & 0xFF);
    }
    VfsNode* directory = cwd;
    consoleWanted = consoleTold = false;
    overNetwork = sshClient != nullptr;
    overBluetooth = !overNetwork;
    const char* problem = SshServer::serve(sshSession, overNetwork ? &network : &bluetooth);
    if (overNetwork) Ip::close(sshClient);
    else Bluetooth::close();
    /* strangers cannot keep the console busy, nor try keys quickly */
    waitMs = SshServer::loggedIn() ? 0 : waitMs == 0 ? 1000 : waitMs < WAIT_LAST_MS ? waitMs * 2 : WAIT_LAST_MS;
    waitSince = Scheduler::currentTick();
    overNetwork = overBluetooth = false;
    if (problem != nullptr) KernelLog::Line("ssh", KernelLog::Level::Warning) << problem;
    KernelLog::Line("ssh") << "connection ended";
    for (u32 i = 0; i < length; i++) lineBuffer[i] = typed[i];
    if (!consoleTold && cwd == directory) return; /* the console still shows the right prompt */
    if (consoleTold) outChar('\n');
    printPrompt();
    for (u32 i = 0; i < length; i++) outChar(typed[i]);
}

/**
 * @brief Serves a client that is waiting on the Wi-Fi or the Bluetooth.
 * @param length characters typed so far on the console line
 * @return true if there was one
 * @author Érick Radmann
 */
static bool serveWaiting(u32 length) {
    if (waitMs != 0 && Scheduler::currentTick() - waitSince < waitMs) return false;
    sshClient = Ip::accept();
    if (sshClient == nullptr && !Bluetooth::accept()) return false;
    serveNetwork(length);
    return true;
}

/**
 * @brief Asks for a name and a password on the console, until they are right. Keys keep working on the network.
 * @author Érick Radmann
 */
static void login() {
    char name[16], password[65];
    while (loggedOut) {
        u8 user = Vfs::ROOT;
        if (!readAnswer("\nmorley login: ", name, sizeof(name), true)) continue;
        if (strEqual(name, "sshd")) { /* tools/morley-ssh.py; the client needs a key */
            serveSsh();
            continue;
        }
        if (name[0] == '\0' || !readAnswer("Password: ", password, sizeof(password), false)) continue;
        bool isKnown = Accounts::find(name, &user); /* an unknown name takes as long as a wrong password */
        if (Accounts::check(user, password) && isKnown) {
            Vfs::user = user;
            cwd = homeDir;
            loggedOut = false;
        } else {
            outLine("Login incorrect");
        }
    }
    outChar('\n');
}

/**
 * @brief Reads and runs lines until the session ends (the console never ends).
 * @author Érick Radmann
 */
static void interact() {
    if (loggedOut) login();
    outChar('\n');
    char* motd[] = { (char*)"cat", (char*)"/etc/motd" };
    cmdCat(2, motd);
    printPrompt();

    u32 length = 0;
    u32 historyPosition = 0;
    u32 escapeState = 0; /* arrow keys arrive as ESC [ A */
    char previous = '\0';

    while (terminal.isOpen() && !exitRequested) {
        char c;
        if (!terminal.get(&c)) {
            if (terminal.get == UartDriver::tryGetChar && serveWaiting(length)) historyPosition = historyCount;
            Scheduler::yield();
            continue;
        }
        char last = previous;
        previous = c;

        if (escapeState == 1) {
            escapeState = c == '[' ? 2 : 0;
        } else if (escapeState == 2) {
            escapeState = 0;
            if (c == 'A' && historyPosition > 0 && historyCount - historyPosition < historyKept) {
                historyPosition--;
                length = replaceLine(length, historyLine(historyPosition));
            } else if (c == 'B' && historyPosition < historyCount) {
                historyPosition++;
                length = replaceLine(length, historyPosition == historyCount ? "" : historyLine(historyPosition));
            }
        } else if (c == 0x1B) {
            escapeState = 1;
        } else if (c == '\n' && last == '\r') {
            /* second half of a "\r\n" */
        } else if (c == '\r' || c == '\n') {
            outChar('\n');
            lineBuffer[length] = '\0';
            if (length > 0) {
                keepHistory(lineBuffer);
                processLine(lineBuffer);
            }
            length = 0;
            historyPosition = historyCount;
            if (sshRequested) serveSsh();
            if (loggedOut) login();
            if (!exitRequested) printPrompt();
        } else if (c == CTRL_C) {
            outLine("^C");
            length = 0;
            printPrompt();
        } else if (c == CTRL_D && terminal.get == SshServer::tryGetChar) {
            exitRequested = true;
        } else if (c == 0x7F || c == 0x08) {
            if (length > 0) {
                length--;
                out("\b \b");
            }
        } else if ((u8)c >= ' ' && length < SHELL_LINE_MAX - 1) {
            lineBuffer[length++] = c;
            outChar(c);
        } else {
            outChar('\a'); /* line full, or a key with no function */
        }
    }
}

void Shell::runLoop(void*) {
    KernelLog::endBoot();
    protectSecrets();
    joinSaved();
    startSavedWeb();
    loggedOut = Accounts::hasPassword(Vfs::ROOT);
    interact();
}

void Shell::init() {
    VfsNode* root = Vfs::getRoot();
    static const char* const directories[] = { "var", "tmp", "proc", "home", "etc", "dev", "bin" };
    for (const char* name : directories) Vfs::createDirectory(root, name)->builtin = true;

    VfsNode* bin = Vfs::resolvePath(root, "/bin");
    for (u32 i = commandCount; i > 0; i--) {
        if (commands[i - 1].run != nullptr) Vfs::createDevice(bin, commands[i - 1].name, readBin, nullptr, (u16)(i - 1));
    }

    VfsNode* proc = Vfs::resolvePath(root, "/proc");
    Vfs::createDevice(proc, "version", readVersion, nullptr, 0);
    Vfs::createDevice(proc, "uptime", readUptime, nullptr, 0);
    Vfs::createDevice(proc, "tasks", readTasks, nullptr, 0);
    Vfs::createDevice(proc, "meminfo", readMeminfo, nullptr, 0);
    Vfs::createDevice(proc, "cpuinfo", readCpuinfo, nullptr, 0);

    VfsNode* dev = Vfs::resolvePath(root, "/dev");
    Vfs::createDevice(dev, "null", readNull, writeNull, 0);
    Vfs::createDevice(dev, "random", readRandom, nullptr, 0);
    Vfs::createDevice(dev, "led", readGpio, writeGpio, StatusLed::PIN);
    static const char gpioNames[40][7] = {
        "gpio0", "gpio1", "gpio2", "gpio3", "gpio4", "gpio5", "gpio6", "gpio7", "gpio8", "gpio9",
        "gpio10", "gpio11", "gpio12", "gpio13", "gpio14", "gpio15", "gpio16", "gpio17", "gpio18", "gpio19",
        "gpio20", "gpio21", "gpio22", "gpio23", "gpio24", "gpio25", "gpio26", "gpio27", "gpio28", "gpio29",
        "gpio30", "gpio31", "gpio32", "gpio33", "gpio34", "gpio35", "gpio36", "gpio37", "gpio38", "gpio39",
    };
    for (u32 pin = 40; pin > 0; pin--) {
        if (!GpioDriver::isUsable(pin - 1)) continue;
        Vfs::createDevice(dev, gpioNames[pin - 1], readGpio, writeGpio, (u16)(pin - 1));
    }

    for (VfsNode* n = bin->firstChild; n != nullptr; n = n->nextSibling) n->mode = 0555;
    for (VfsNode* n = proc->firstChild; n != nullptr; n = n->nextSibling) n->mode = 0444;
    for (VfsNode* n = dev->firstChild; n != nullptr; n = n->nextSibling) n->mode = n->readFn == readGpio ? 0600 : 0666;

    homeDir = Vfs::resolvePath(root, "/home");
    homeDir->owner = Vfs::MORLEY;
    Vfs::resolvePath(root, "/tmp")->mode = 0777;
    cwd = homeDir;
    static const char hostname[] = "morley\n";
    static const char motd[] = "hello from morley!\nType 'help' to see the commands.\n";
    writePath("init", "/etc/hostname", (const u8*)hostname, sizeof(hostname) - 1, false);
    writePath("init", "/etc/motd", (const u8*)motd, sizeof(motd) - 1, false);
    Vfs::createDirectory(Vfs::resolvePath(root, "/etc"), "ssh")->builtin = true;
}
