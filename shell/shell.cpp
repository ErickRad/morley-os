/**
 * @file shell.cpp
 * @brief Shell: line editing, pipes, redirection and commands.
 * @author Érick Radmann
 */

#include "shell.h"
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
#include "persist.h"
#include "sshServer.h"
#include "ip.h"
#include "sha1.h"
#include "station.h"
#include "statusLed.h"

#define CTRL_C 0x03
#define CTRL_D 0x04

/* ---------------------------------------------------------------- strings */

/**
 * @brief Compares two strings.
 * @param a first string
 * @param b second string
 * @return true if they are equal
 * @author Érick Radmann
 */
static bool strEqual(const char* a, const char* b) {
    while (*a != '\0' && *a == *b) {
        a++; b++;
    }
    return *a == *b;
}

/**
 * @brief Length of a string.
 * @param s zero-terminated text
 * @return characters, without the final zero
 * @author Érick Radmann
 */
static u32 strLength(const char* s) {
    u32 n = 0;
    while (s[n] != '\0') n++;
    return n;
}

/**
 * @brief Looks for a string inside another.
 * @param text bytes to search
 * @param textLen size of text
 * @param needle text to find
 * @return true if found
 * @author Érick Radmann
 */
static bool contains(const u8* text, u32 textLen, const char* needle) {
    u32 n = strLength(needle);
    for (u32 i = 0; i + n <= textLen; i++) {
        u32 j = 0;
        while (j < n && text[i + j] == (u8)needle[j]) j++;
        if (j == n) return true;
    }
    return false;
}

/**
 * @brief Parses an unsigned number.
 *
 * decimal or 0x...; false if invalid or larger than 32 bits
 * @param s zero-terminated text
 * @param out receives the number
 * @return true if valid
 * @author Érick Radmann
 */
static bool parseU32(const char* s, u32* out) {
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
 * @brief Terminal in use: the UART console or an SSH session.
 * @author Érick Radmann
 */
struct Terminal {
    bool (*get)(char* c);
    void (*put)(char c);
    void (*flush)();
    bool (*isOpen)();
    bool crlf; /* '\n' becomes "\r\n" */
};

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
static Terminal terminal = uartTerminal;
static bool commandFailed = false;
static bool exitRequested = false;
static bool sshRequested = false;

/**
 * @brief Buffer that grows with the output.
 *
 * Command output: UART, or a buffer when there is a '>' or '|'.
 * Used only by the shell thread. Errors always go to the terminal (fail).
 * @author Érick Radmann
 */
struct Capture {
    u8* data;
    u32 length;
    u32 capacity;
    bool outOfMemory;
};
static Capture* capture = nullptr;

/**
 * @brief Writes a character to the command output.
 * @param c character
 * @author Érick Radmann
 */
static void outChar(char c) {
    if (capture == nullptr) {
        if (c == '\n' && terminal.crlf) terminal.put('\r');
        terminal.put(c);
        return;
    }
    if (capture->outOfMemory) return;
    if (capture->length == capture->capacity) {
        u32 newCapacity = capture->capacity == 0 ? 256 : capture->capacity * 2;
        u8* bigger = kernelHeapAlloc(newCapacity, 4);
        if (bigger == nullptr) {
            capture->outOfMemory = true;
            return;
        }
        for (u32 i = 0; i < capture->length; i++) bigger[i] = capture->data[i];
        kernelHeapFree(capture->data);
        capture->data = bigger;
        capture->capacity = newCapacity;
    }
    capture->data[capture->length++] = (u8)c;
}

/**
 * @brief Writes a string to the command output.
 * @param s zero-terminated text
 * @author Érick Radmann
 */
static void out(const char* s) {
    while (*s != '\0') outChar(*s++);
}

/**
 * @brief Writes a string and a line break.
 * @param s zero-terminated text
 * @author Érick Radmann
 */
static void outLine(const char* s) {
    out(s);
    outChar('\n');
}

/**
 * @brief Writes a number in decimal.
 * @param value value
 * @author Érick Radmann
 */
static void outU32(u32 value) {
    char digits[10];
    u32 n = 0;
    do {
        digits[n++] = (char)('0' + value % 10);
        value /= 10;
    } while (value != 0);
    while (n > 0) outChar(digits[--n]);
}

/**
 * @brief Writes a number in hexadecimal.
 * @param value value
 * @param digits number of digits
 * @author Érick Radmann
 */
static void outHex(u32 value, u32 digits) {
    while (digits > 0) outChar("0123456789abcdef"[(value >> (4 * --digits)) & 0xF]);
}

/**
 * @brief Writes a string padded with spaces.
 * @param s zero-terminated text
 * @param width minimum width
 * @author Érick Radmann
 */
static void outPadded(const char* s, u32 width) {
    out(s);
    for (u32 n = strLength(s); n < width; n++) outChar(' ');
}

/**
 * @brief Writes a "label number unit" line.
 * @param label label
 * @param value value
 * @param unit unit
 * @author Érick Radmann
 */
static void outField(const char* label, u32 value, const char* unit) {
    out(label);
    outU32(value);
    outLine(unit);
}

/**
 * @brief Shows an error on the terminal, even with redirected output.
 * @param cmd command name, used in the error message
 * @param message error description
 * @author Érick Radmann
 */
static void fail(const char* cmd, const char* message) {
    Capture* previous = capture;
    capture = nullptr;
    out(cmd);
    out(": ");
    outLine(message);
    capture = previous;
    commandFailed = true;
    StatusLed::error();
}

/* ------------------------------------------------------------------ files */

static VfsNode* cwd = nullptr;
static VfsNode* homeDir = nullptr;

/* input coming from a pipe */
static const u8* pipeData = nullptr;
static u32 pipeLength = 0;
static bool hasPipe = false;

/**
 * @brief Contents read from a file, device or pipe.
 * @author Érick Radmann
 */
struct Text {
    const u8* data;
    u32 length;
    u8* owned; /* free after use; nullptr if the file/pipe owns the data */
};

/**
 * @brief Reads the contents of a node.
 * @param cmd command name, used in the error message
 * @param node file system node
 * @param text receives the contents
 * @return false on failure (the error was already shown)
 * @author Érick Radmann
 */
static bool loadNode(const char* cmd, VfsNode* node, Text* text) {
    if (node == nullptr) {
        fail(cmd, "file not found");
        return false;
    }
    if (node->type == VfsNodeType::Directory) {
        fail(cmd, "is a directory");
        return false;
    }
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

/**
 * @brief Reads the input of a command.
 *
 * argument 'index' if present; otherwise the pipe input
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @param index argument index
 * @param text receives the contents
 * @return false on failure (the error was already shown)
 * @author Érick Radmann
 */
static bool loadInput(u32 argc, char* argv[], u32 index, Text* text) {
    if (argc > index) return loadNode(argv[0], Vfs::resolvePath(cwd, argv[index]), text);
    if (hasPipe) {
        *text = { pipeData, pipeLength, nullptr };
        return true;
    }
    fail(argv[0], "missing file (see 'help')");
    return false;
}

/**
 * @brief Splits a path into parent and name.
 *
 * splits "a/b/c" into parent directory (a/b) and name (c); reports invalid paths
 * @param cmd command name, used in the error message
 * @param path absolute or relative path
 * @param parent receives the parent directory
 * @param name receives the name (MAX_FILENAME_LEN bytes)
 * @return false if invalid (the error was already shown)
 * @author Érick Radmann
 */
static bool splitPath(const char* cmd, const char* path, VfsNode** parent, char* name) {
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

/**
 * @brief Creates a file or directory from its path.
 * @param cmd command name, used in the error message
 * @param path absolute or relative path
 * @param directory true for a directory
 * @return created node, or nullptr (the error was already shown)
 * @author Érick Radmann
 */
static VfsNode* createAt(const char* cmd, const char* path, bool directory) {
    VfsNode* parent;
    char name[MAX_FILENAME_LEN];
    if (!splitPath(cmd, path, &parent, name)) return nullptr;
    VfsNode* node = directory ? Vfs::createDirectory(parent, name) : Vfs::createFile(parent, name);
    if (node == nullptr) fail(cmd, "already exists or file limit reached");
    return node;
}

/**
 * @brief Writes to a path, creating the file if needed.
 * @param cmd command name, used in the error message
 * @param path absolute or relative path
 * @param data source bytes
 * @param length number of bytes
 * @param append true adds to the end, false overwrites
 * @return false on failure (the error was already shown)
 * @author Érick Radmann
 */
static bool writePath(const char* cmd, const char* path, const u8* data, u32 length, bool append) {
    VfsNode* node = Vfs::resolvePath(cwd, path);
    if (node == nullptr) node = createAt(cmd, path, false);
    if (node == nullptr) return false;
    if (node->type == VfsNodeType::Directory) {
        fail(cmd, "is a directory");
        return false;
    }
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

/**
 * @brief Writes the absolute path of a node.
 * @param node file system node
 * @author Érick Radmann
 */
static void outPath(VfsNode* node) {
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
    outLine("ID    NAME        STATE     PRIO  CORE  CPU(ms)");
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
 * @brief Function that runs a command.
 * @author Érick Radmann
 */
typedef void (*CommandFn)(u32 argc, char* argv[]);
/**
 * @brief Command table entry.
 * @author Érick Radmann
 */
struct Command {
    const char* name;
    CommandFn run;
    u32 minArgs; /* not counting the name */
    const char* usage;
    const char* description;
};
extern const Command commands[];
extern const u32 commandCount;

/**
 * @brief help command.
 * @author Érick Radmann
 */
static void cmdHelp(u32, char*[]) {
    for (u32 i = 0; i < commandCount; i++) {
        out("  ");
        outPadded(commands[i].usage, 40);
        outLine(commands[i].description);
    }
    outLine("Use '>' and '>>' to write to a file, '|' to chain commands and quotes to keep spaces.");
}

/**
 * @brief Contents of /bin/command.
 * @param index position in the command table
 * @author Érick Radmann
 */
static void readBin(u32 index) {
    out("usage: ");
    outLine(commands[index].usage);
    outLine(commands[index].description);
}

/**
 * @brief ls command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdLs(u32 argc, char* argv[]) {
    VfsNode* target = argc > 1 ? Vfs::resolvePath(cwd, argv[1]) : cwd;
    if (target == nullptr) return fail("ls", "path not found");

    bool isDir = target->type == VfsNodeType::Directory;
    for (VfsNode* n = isDir ? target->firstChild : target; n != nullptr; n = isDir ? n->nextSibling : nullptr) {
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
    for (u32 i = 1; i < argc; i++) createAt("mkdir", argv[i], true);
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
    bool recursive = strEqual(argv[1], "-r");
    if (recursive && argc < 3) return fail("rm", "missing name");
    for (u32 i = recursive ? 2 : 1; i < argc; i++) {
        VfsNode* node = Vfs::resolvePath(cwd, argv[i]);
        if (node == nullptr) {
            fail("rm", "not found");
        } else if (node->builtin) {
            fail("rm", "part of the system, cannot be removed");
        } else if (Vfs::isInside(cwd, node)) {
            fail("rm", "you are inside this directory");
        } else if (node->firstChild != nullptr && !recursive) {
            fail("rm", "directory not empty (use rm -r)");
        } else {
            /* always deletes the deepest leaf, until it reaches 'node' */
            for (bool done = false; !done;) {
                VfsNode* leaf = node;
                while (leaf->firstChild != nullptr) leaf = leaf->firstChild;
                done = (leaf == node);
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
    if (!Vfs::removeNode(node)) fail("rmdir", "not empty or part of the system");
}

/**
 * @brief cp command.
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdCp(u32, char* argv[]) {
    VfsNode* source = Vfs::resolvePath(cwd, argv[1]);
    Text text;
    if (!loadNode("cp", source, &text)) return;
    VfsNode* target = Vfs::resolvePath(cwd, argv[2]);
    bool ok = true;
    if (target != nullptr && target->type == VfsNodeType::Directory) {
        VfsNode* existing = Vfs::resolvePath(target, source->name);
        if (existing == nullptr) existing = Vfs::createFile(target, source->name);
        target = existing;
        if (target == nullptr || target->type != VfsNodeType::File) {
            fail("cp", "could not create the destination");
            ok = false;
        }
    }
    if (ok && target == source) {
        fail("cp", "source and destination are the same file");
    } else if (ok && target != nullptr && target->type == VfsNodeType::File) {
        if (Vfs::writeFile(target, text.data, text.length, false) < 0) fail("cp", "out of memory, nothing was written");
    } else if (ok) {
        writePath("cp", argv[2], text.data, text.length, false);
    }
    kernelHeapFree(text.owned);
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
    if (target == node) return;
    /* as in Unix, a file replaces a file */
    if (target != nullptr && (target->type != VfsNodeType::File || node->type != VfsNodeType::File)) {
        return fail("mv", "destination already exists");
    }
    if (target != nullptr) Vfs::removeNode(target);
    if (!Vfs::moveNode(node, parent, name)) fail("mv", "invalid destination");
}

/**
 * @brief Writes bytes, ensuring a line break at the end.
 * @param data source bytes
 * @param length number of bytes
 * @author Érick Radmann
 */
static void outText(const u8* data, u32 length) {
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
 * @brief head command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdHead(u32 argc, char* argv[]) {
    u32 lines = 10;
    u32 fileArg = 1;
    if (argc > 1 && strEqual(argv[1], "-n")) {
        if (argc < 3 || !parseU32(argv[2], &lines)) return fail("head", "invalid number of lines");
        fileArg = 3;
    }
    Text text;
    if (!loadInput(argc, argv, fileArg, &text)) return;
    u32 end = 0;
    while (end < text.length && lines > 0) {
        if (text.data[end++] == '\n') lines--;
    }
    outText(text.data, end);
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
    outU32(lines);
    out(" lines, ");
    outU32(words);
    outField(" words, ", text.length, " bytes");
    kernelHeapFree(text.owned);
}

/**
 * @brief grep command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void cmdGrep(u32 argc, char* argv[]) {
    Text text;
    if (!loadInput(argc, argv, 2, &text)) return;
    for (u32 start = 0; start < text.length;) {
        u32 end = start;
        while (end < text.length && text.data[end] != '\n') end++;
        if (contains(text.data + start, end - start, argv[1])) {
            for (u32 i = start; i < end; i++) outChar((char)text.data[i]);
            outChar('\n');
        }
        start = end + 1;
    }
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
    out("Path: ");
    outPath(node);
    out("\nType: ");
    outLine(node->type == VfsNodeType::Directory ? "directory" : node->type == VfsNodeType::Device ? "device" : "file");
    outField("Size: ", node->dataSize, " bytes");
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
    for (u32 i = 1; i < argc; i++) {
        out(argv[i]);
        if (i + 1 < argc) outChar(' ');
    }
    outChar('\n');
}

/**
 * @brief df command.
 * @author Érick Radmann
 */
static void cmdDf(u32, char*[]) {
    outField("Files and directories: ", Vfs::usedNodes(), " of 256");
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
static void cmdWhoami(u32, char*[]) { outLine("root"); }
/**
 * @brief clear command.
 * @author Érick Radmann
 */
static void cmdClear(u32, char*[]) { out("\x1b[2J\x1b[H"); }

/**
 * @brief hostname command.
 * @author Érick Radmann
 */
static void cmdHostname(u32, char*[]) {
    char* args[] = { (char*)"hostname", (char*)"/etc/hostname" };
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
    u32 start = Scheduler::currentTick();
    while (Scheduler::currentTick() - start < seconds * KERNEL_TICK_HZ) {
        char c;
        if ((terminal.get(&c) && c == CTRL_C) || !terminal.isOpen()) return outLine("^C");
        Scheduler::sleepTicks(5);
    }
}

/**
 * @brief Example task: adds up a sequence.
 *
 * counts to N to load the CPU, as a multithreading demo
 * @param arg number of iterations
 * @author Érick Radmann
 */
static void demoProcessingTask(void* arg) {
    u32 iterations = (u32)(uintptr_t)arg;
    volatile u32 accumulator = 0;
    for (u32 i = 0; i < iterations; i++) {
        accumulator = accumulator + i;
    }
    KernelLog::Line("thread") << "computation finished, result=" << accumulator;
}

/**
 * @brief Example task: keeps the CPU busy until killed.
 * @author Érick Radmann
 */
static void spinTask(void*) {
    for (volatile u32 i = 0;; i = i + 1) {
    }
}

/**
 * @brief Task that blinks a pin.
 *
 * arg = pin | period in ms << 8
 * @param arg packed pin and period
 * @author Érick Radmann
 */
static void blinkTask(void* arg) {
    u32 pin = (u32)arg & 0xFF;
    for (bool on = true;; on = !on) {
        GpioDriver::write(pin, on);
        Scheduler::sleepTicks((u32)arg >> 8);
    }
}

/**
 * @brief Creates a background task and shows its id.
 * @param name name shown by ps
 * @param entry entry function
 * @param arg argument
 * @param core core or SCHEDULER_ANY_CORE
 * @author Érick Radmann
 */
static void startTask(const char* name, ThreadEntryFunc entry, u32 arg, u32 core) {
    s32 id = Scheduler::createThread(name, entry, (void*)(uintptr_t)arg, 10, 2048, core);
    if (id < 0) return fail("run", "out of memory or task slots");
    outField("Task created, id=", (u32)id, "");
}

/**
 * @brief Parses and validates a pin.
 * @param cmd command name, used in the error message
 * @param text text to parse
 * @param output true requires a pin with output
 * @param pin receives the pin
 * @return false if invalid (the error was already shown)
 * @author Érick Radmann
 */
static bool parsePin(const char* cmd, const char* text, bool output, u32* pin) {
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

/**
 * @brief Saves the files to flash.
 * @param cmd command name, used in the error message
 * @return false on failure (the error was already shown)
 * @author Érick Radmann
 */
static bool saveFiles(const char* cmd) {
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

static bool overNetwork = false; /* the current session arrived through the Wi-Fi */

/**
 * @brief Writes an IPv4 address.
 * @param address address, most significant byte first in the number
 * @author Érick Radmann
 */
static void outAddress(u32 address) {
    for (u32 i = 0; i < 4; i++) {
        outU32(address >> (24 - 8 * i) & 0xFF);
        if (i < 3) outChar('.');
    }
}

/**
 * @brief Reads a line without showing it.
 * @param text receives the line
 * @param capacity size of text
 * @return false after Ctrl+C, Ctrl+D or a closed session
 * @author Érick Radmann
 */
static bool readSecret(char* text, u32 capacity) {
    u32 length = 0;
    bool first = true;
    while (terminal.isOpen()) {
        char c;
        if (!terminal.get(&c)) {
            Scheduler::yield();
            continue;
        }
        if (c == CTRL_C || c == CTRL_D) break;
        if (c == '\r' || (c == '\n' && !first)) { /* a first '\n' still belongs to the command line */
            text[length] = '\0';
            outChar('\n');
            return true;
        }
        first = false;
        if (c == 0x7F || c == 0x08) length -= length > 0;
        else if ((u8)c >= ' ' && length < capacity - 1) text[length++] = c;
    }
    outLine("^C");
    return false;
}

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
 * @brief Asks for the password, joins a network and stores it for the next boots.
 * @param name network name
 * @author Érick Radmann
 */
static void joinNetwork(const char* name) {
    char password[64];
    out("Password (empty for an open network): ");
    if (!readSecret(password, sizeof(password))) return;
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
    if (writePath("wifi", WIFI_FILE, (const u8*)text, at, false) && saveFiles("wifi")) outLine("Saved: this network will be joined at every boot.");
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
    static Wifi::Network networks[24];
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
 * @brief exit command: ends the SSH session.
 * @author Érick Radmann
 */
static void cmdExit(u32, char*[]) {
    if (terminal.get == SshServer::tryGetChar) exitRequested = true;
    else fail("exit", "the console cannot be closed");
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

const Command commands[] = {
    { "help",     cmdHelp,     0, "help",                         "show this list" },
    { "ls",       cmdLs,       0, "ls [path]",                 "list a directory" },
    { "tree",     cmdTree,     0, "tree [dir]",                   "show the directory tree" },
    { "find",     cmdFind,     1, "find <dir> [text]",           "search by part of the name" },
    { "cd",       cmdCd,       0, "cd [dir]",                     "change directory (no dir: /home)" },
    { "pwd",      cmdPwd,      0, "pwd",                          "show the current directory" },
    { "mkdir",    cmdMkdir,    1, "mkdir <dir...>",               "create directories" },
    { "rmdir",    cmdRmdir,    1, "rmdir <dir>",                  "remove an empty directory" },
    { "touch",    cmdTouch,    1, "touch <file...>",           "create empty files" },
    { "rm",       cmdRm,       1, "rm [-r] <name...>",            "remove (-r: with its contents)" },
    { "cp",       cmdCp,       2, "cp <file> <destination>",       "copy a file" },
    { "mv",       cmdMv,       2, "mv <source> <destination>",        "move or rename" },
    { "cat",      cmdCat,      0, "cat <file...>",             "show the contents" },
    { "head",     cmdHead,     0, "head [-n N] <file>",        "show the first lines" },
    { "grep",     cmdGrep,     1, "grep <text> <file>",       "show lines containing the text" },
    { "wc",       cmdWc,       0, "wc <file>",                 "count lines, words and bytes" },
    { "hexdump",  cmdHexdump,  0, "hexdump <file>",            "show the bytes in hexadecimal" },
    { "stat",     cmdStat,     1, "stat <path>",               "type and size" },
    { "write",    cmdWrite,    2, "write <file> <text>",      "write text (overwrites)" },
    { "append",   cmdAppend,   2, "append <file> <text>",     "add text to the end" },
    { "echo",     cmdEcho,     0, "echo <text>",                 "show the text" },
    { "df",       cmdDf,       0, "df",                           "file system usage" },
    { "ps",       cmdPs,       0, "ps",                           "list tasks" },
    { "kill",     cmdKill,     1, "kill <id...>",                 "end tasks" },
    { "renice",   cmdRenice,   2, "renice <id> <0-31>",           "change the priority" },
    { "run",      cmdRun,      1, "run <compute|core0|core1|spin>", "start an example task" },
    { "sleep",    cmdSleep,    1, "sleep <seconds>",             "wait (Ctrl+C cancels)" },
    { "gpio",     cmdGpio,     0, "gpio [pin] [in|up|down|0|1|toggle]", "read or control pins" },
    { "blink",    cmdBlink,    0, "blink [pin] [ms]",            "blink a pin in the background" },
    { "led",      cmdLed,      0, "led [auto|off]",              "what the board LED is showing" },
    { "ai",       cmdAi,       0, "ai [-n N] [-t %] [-s N] [text]", "continue a text with the local language model" },
    { "wifi",     cmdWifi,     1, "wifi <scan|join NAME|leave|status>", "list, join or leave Wi-Fi networks" },
    { "peek",     cmdPeek,     1, "peek <address> [words]",   "read registers or memory" },
    { "poke",     cmdPoke,     2, "poke <address> <value>",      "write to a register or memory" },
    { "random",   cmdRandom,   0, "random",                       "hardware random number" },
    { "free",     cmdFree,     0, "free",                         "memory usage" },
    { "meminfo",  cmdFree,     0, "meminfo",                      "same as free" },
    { "uptime",   cmdUptime,   0, "uptime",                       "time since boot" },
    { "dmesg",    cmdDmesg,    0, "dmesg",                        "show the kernel log" },
    { "uname",    cmdUname,    0, "uname",                        "system version" },
    { "hostname", cmdHostname, 0, "hostname",                     "machine name" },
    { "whoami",   cmdWhoami,   0, "whoami",                       "current user" },
    { "history",  cmdHistory,  0, "history",                      "recent commands" },
    { "clear",    cmdClear,    0, "clear",                        "clear the screen" },
    { "sync",     cmdSync,     0, "sync",                         "save the files to flash" },
    { "sshd",     cmdSshd,     0, "sshd",                         "serve one SSH connection (use tools/morley-ssh.py)" },
    { "exit",     cmdExit,     0, "exit",                         "end the SSH session" },
    { "reboot",   cmdReboot,   0, "reboot",                       "save the files and restart the board" },
    { "panic",    cmdPanic,    0, "panic",                        "crash the kernel on purpose (test)" },
};
const u32 commandCount = sizeof(commands) / sizeof(commands[0]);

/* ----------------------------------------------------------- command line */

static char lineBuffer[SHELL_LINE_MAX];
static char historyLines[SHELL_HISTORY_MAX][SHELL_LINE_MAX];
static u32 historyCount = 0; /* total typed so far; the buffer is circular */

/**
 * @brief history command.
 * @author Érick Radmann
 */
static void cmdHistory(u32, char*[]) {
    u32 first = historyCount > SHELL_HISTORY_MAX ? historyCount - SHELL_HISTORY_MAX : 0;
    for (u32 i = first; i < historyCount; i++) {
        outU32(i + 1);
        out("  ");
        outLine(historyLines[i % SHELL_HISTORY_MAX]);
    }
}

/* operators are recognised by their pointer, so a quoted "|" is plain text */
static char opPipe[] = "|";
static char opWrite[] = ">";
static char opAppend[] = ">>";

/**
 * @brief Splits a line into arguments and operators.
 *
 * false if a closing quote is missing
 * @param line typed line
 * @param argv receives the arguments
 * @param argc receives the count
 * @return false if a closing quote is missing
 * @author Érick Radmann
 */
static bool tokenize(const char* line, char* argv[], u32* argc) {
    static char words[SHELL_LINE_MAX * 2]; /* worst case: every character with its own '\0' */
    char* w = words;
    *argc = 0;
    for (;;) {
        while (*line == ' ') line++;
        if (*line == '\0') return true;
        if (*line == '|') {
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
                } else if (*line == ' ' || *line == '|' || *line == '>') {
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

/**
 * @brief Finds and runs a command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
static void runCommand(u32 argc, char* argv[]) {
    const char* name = argv[0];
    /* /bin/ls -> ls */
    static const char prefix[] = "/bin/";
    u32 n = 0;
    while (n < 5 && name[n] == prefix[n]) n++;
    if (n == 5) name += 5;

    for (u32 i = 0; i < commandCount; i++) {
        if (!strEqual(name, commands[i].name)) continue;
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
 * @brief Runs a line, with pipes and redirection.
 * @param line typed line
 * @author Érick Radmann
 */
static void processLine(const char* line) {
    static char* argv[SHELL_LINE_MAX + 1]; /* "|||..." produces one token per character */
    u32 argc;
    if (!tokenize(line, argv, &argc)) return fail("shell", "missing closing quote");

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
        capture = nullptr;

        kernelHeapFree(input.data);
        input = output;
        if (output.outOfMemory) {
            fail("shell", "out of memory for the output, nothing was written");
            break;
        }
        if (target != nullptr) writePath("shell", target, output.data, output.length, append);
        pipeData = output.data;
        pipeLength = output.length;
        hasPipe = piped;
        start = end + 1;
    }
    hasPipe = false;
    kernelHeapFree(input.data);
}

/**
 * @brief Shows the prompt.
 * @author Érick Radmann
 */
static void printPrompt() {
    outPath(cwd);
    out(" $ ");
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
    return !consoleWanted && Ip::isOpen();
}

/**
 * @brief Serves the SSH client that connected through the Wi-Fi, without showing it on the console.
 *
 * shortcut: the console waits until the client leaves, because all shell state is
 * shared; give each session its own state to serve both at the same time
 * @param length characters typed so far on the console line, which are kept
 * @author Érick Radmann
 */
static void serveNetwork(u32 length) {
    static const SshServer::Transport network = { Ip::read, Ip::write, networkIsOpen };
    char typed[SHELL_LINE_MAX]; /* the session uses the same line buffer */
    for (u32 i = 0; i < length; i++) typed[i] = lineBuffer[i];
    u32 peer = Ip::peer();
    KernelLog::Line("ssh") << "connection from " << (peer >> 24) << "." << (peer >> 16 & 0xFF) << "." << (peer >> 8 & 0xFF)
                           << "." << (peer & 0xFF);
    VfsNode* directory = cwd;
    consoleWanted = consoleTold = false;
    overNetwork = true;
    const char* problem = SshServer::serve(sshSession, &network);
    overNetwork = false;
    Ip::close();
    if (problem != nullptr) KernelLog::Line("ssh", KernelLog::Level::Warning) << problem;
    KernelLog::Line("ssh") << "connection ended";
    for (u32 i = 0; i < length; i++) lineBuffer[i] = typed[i];
    if (!consoleTold && cwd == directory) return; /* the console still shows the right prompt */
    if (consoleTold) outChar('\n');
    printPrompt();
    for (u32 i = 0; i < length; i++) outChar(typed[i]);
}

/**
 * @brief Reads and runs lines until the session ends (the console never ends).
 * @author Érick Radmann
 */
static void interact() {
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
            if (terminal.get == UartDriver::tryGetChar && Ip::accept()) {
                serveNetwork(length);
                historyPosition = historyCount;
            }
            Scheduler::yield();
            continue;
        }
        char last = previous;
        previous = c;

        if (escapeState == 1) {
            escapeState = c == '[' ? 2 : 0;
        } else if (escapeState == 2) {
            escapeState = 0;
            if (c == 'A' && historyPosition > 0 && historyCount - historyPosition < SHELL_HISTORY_MAX) {
                historyPosition--;
                length = replaceLine(length, historyLines[historyPosition % SHELL_HISTORY_MAX]);
            } else if (c == 'B' && historyPosition < historyCount) {
                historyPosition++;
                length = replaceLine(length, historyPosition == historyCount
                                                 ? "" : historyLines[historyPosition % SHELL_HISTORY_MAX]);
            }
        } else if (c == 0x1B) {
            escapeState = 1;
        } else if (c == '\n' && last == '\r') {
            /* second half of a "\r\n" */
        } else if (c == '\r' || c == '\n') {
            outChar('\n');
            lineBuffer[length] = '\0';
            if (length > 0) {
                char* slot = historyLines[historyCount++ % SHELL_HISTORY_MAX];
                for (u32 i = 0; i <= length; i++) slot[i] = lineBuffer[i];
                processLine(lineBuffer);
            }
            length = 0;
            historyPosition = historyCount;
            if (sshRequested) serveSsh();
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
    joinSaved();
    interact();
}

void Shell::init() {
    VfsNode* root = Vfs::getRoot();
    static const char* const directories[] = { "var", "tmp", "proc", "home", "etc", "dev", "bin" };
    for (const char* name : directories) Vfs::createDirectory(root, name)->builtin = true;

    VfsNode* bin = Vfs::resolvePath(root, "/bin");
    for (u32 i = commandCount; i > 0; i--) Vfs::createDevice(bin, commands[i - 1].name, readBin, nullptr, i - 1);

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
    for (u32 pin = 40; pin > 0; pin--) {
        if (!GpioDriver::isUsable(pin - 1)) continue;
        char name[] = "gpio\0\0";
        u32 n = 4;
        if (pin - 1 >= 10) name[n++] = (char)('0' + (pin - 1) / 10);
        name[n] = (char)('0' + (pin - 1) % 10);
        Vfs::createDevice(dev, name, readGpio, writeGpio, pin - 1);
    }

    homeDir = Vfs::resolvePath(root, "/home");
    cwd = homeDir;
    static const char hostname[] = "morley\n";
    static const char motd[] = "hello from morley!\nType 'help' to see the commands.\n";
    writePath("init", "/etc/hostname", (const u8*)hostname, sizeof(hostname) - 1, false);
    writePath("init", "/etc/motd", (const u8*)motd, sizeof(motd) - 1, false);
    Vfs::createDirectory(Vfs::resolvePath(root, "/etc"), "ssh")->builtin = true;
}
