/**
 * @file textCommands.cpp
 * @brief Commands for text and files: sort, sed, chmod, less, nano and others.
 * @author Érick Radmann
 */

#include "commands.h"
#include "crc32.h"
#include "kernelHeap.h"
#include "sha256.h"
#include "shellCore.h"

/**
 * @brief Leading number of a line, for sort -n.
 * @param line line
 * @param length line bytes
 * @return number, or 0
 * @author Érick Radmann
 */
static s32 lineNumber(const u8* line, u32 length) {
    u32 i = 0;
    while (i < length && line[i] == ' ') i++;
    bool isNegative = i < length && line[i] == '-';
    if (isNegative) i++;
    u32 value = 0;
    for (; i < length && line[i] >= '0' && line[i] <= '9'; i++) value = value * 10 + line[i] - '0';
    return isNegative ? -(s32)value : (s32)value;
}

/**
 * @brief Line found by sort and uniq.
 * @author Érick Radmann
 */
struct Line {
    const u8* data;
    u32 length;
};

/**
 * @brief Order of two lines.
 * @param a one line
 * @param b other line
 * @param byNumber true to compare the numbers at the start
 * @return negative, zero or positive
 * @author Érick Radmann
 */
static s32 compareLines(const Line& a, const Line& b, bool byNumber) {
    if (byNumber) {
        s32 x = lineNumber(a.data, a.length), y = lineNumber(b.data, b.length);
        if (x != y) return x < y ? -1 : 1;
    }
    for (u32 i = 0; i < a.length && i < b.length; i++) {
        if (a.data[i] != b.data[i]) return (s32)a.data[i] - b.data[i];
    }
    return (s32)a.length - (s32)b.length;
}

/**
 * @brief sort command: -r reverses, -n compares numbers, -u drops repeated lines.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdSort(u32 argc, char* argv[]) {
    u32 flags;
    Text text;
    if (!takeOptions(&argc, argv, "rnu", &flags) || !loadInput(argc, argv, 1, &text)) return;
    const u8* data;
    u32 count = 0, at = 0, length;
    while (nextLine(text, &at, &data, &length)) count++;
    Line* lines = (Line*)kernelHeapAlloc(count * sizeof(Line) + 1, 4);
    if (lines == nullptr) {
        fail("sort", "out of memory");
    } else {
        at = 0;
        for (u32 i = 0; nextLine(text, &at, &data, &length); i++) lines[i] = { data, length };
        for (u32 gap = count / 2; gap > 0; gap /= 2) { /* shell sort */
            for (u32 i = gap; i < count; i++) {
                Line moving = lines[i];
                u32 j = i;
                for (; j >= gap; j -= gap) {
                    s32 order = compareLines(lines[j - gap], moving, (flags & 2) != 0);
                    if ((flags & 1) != 0 ? order >= 0 : order <= 0) break;
                    lines[j] = lines[j - gap];
                }
                lines[j] = moving;
            }
        }
        for (u32 i = 0; i < count; i++) {
            if ((flags & 4) != 0 && i > 0 && compareLines(lines[i - 1], lines[i], false) == 0) continue;
            outBytes(lines[i].data, lines[i].length);
            outChar('\n');
        }
        kernelHeapFree((u8*)lines);
    }
    kernelHeapFree(text.owned);
}

/**
 * @brief uniq command: joins equal neighbours, and counts them with -c.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdUniq(u32 argc, char* argv[]) {
    u32 flags;
    Text text;
    if (!takeOptions(&argc, argv, "c", &flags) || !loadInput(argc, argv, 1, &text)) return;
    Line line, next;
    u32 at = 0, count = 1;
    bool more = nextLine(text, &at, &line.data, &line.length);
    while (more) {
        more = nextLine(text, &at, &next.data, &next.length);
        if (more && compareLines(line, next, false) == 0) {
            count++;
            continue;
        }
        if (flags != 0) {
            outAligned(count, 5);
            outChar(' ');
        }
        outBytes(line.data, line.length);
        outChar('\n');
        line = next;
        count = 1;
    }
    kernelHeapFree(text.owned);
}

/**
 * @brief cut command: shows one field of each line.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdCut(u32 argc, char* argv[]) {
    char separator = '\t';
    u32 field = 0, i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        char option = argv[i][1];
        const char* value = option != '\0' && argv[i][2] != '\0' ? argv[i] + 2 : i + 1 < argc ? argv[++i] : "";
        if (option == 'd') separator = value[0];
        else if (option != 'f' || !parseU32(value, &field)) return fail("usage", "cut -d <char> -f <N> [file]");
    }
    if (field == 0) return fail("usage", "cut -d <char> -f <N> [file]");
    Text text;
    if (!loadInput(argc, argv, i, &text)) return;
    const u8* line;
    u32 at = 0, length;
    while (nextLine(text, &at, &line, &length)) {
        u32 current = 1;
        bool hasSeparator = false;
        for (u32 k = 0; k < length; k++) hasSeparator = hasSeparator || line[k] == (u8)separator;
        for (u32 k = 0; k < length; k++) {
            if (line[k] == (u8)separator && hasSeparator) current++;
            else if (current == field || !hasSeparator) outChar((char)line[k]);
        }
        outChar('\n');
    }
    kernelHeapFree(text.owned);
}

/**
 * @brief Expands a set such as a-z0-9 of the tr command.
 * @param set text
 * @param out receives the characters
 * @return number of characters
 * @author Érick Radmann
 */
static u32 expandSet(const char* set, u8 out[256]) {
    u32 count = 0;
    for (; *set != '\0' && count < 256; set++) {
        u8 first = (u8)*set, last = first;
        if (first == '\\' && set[1] == 'n') {
            first = last = '\n';
            set++;
        } else if (set[1] == '-' && set[2] != '\0') {
            last = (u8)set[2];
            set += 2;
        }
        for (u32 c = first; c <= last && count < 256; c++) out[count++] = (u8)c;
    }
    return count;
}

/**
 * @brief tr command: replaces or deletes (-d) characters of the pipe input.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdTr(u32 argc, char* argv[]) {
    u32 flags;
    if (!takeOptions(&argc, argv, "d", &flags)) return;
    if (argc != 3 - flags) return fail("usage", "... | tr [-d] <set> [new set]");
    Text text;
    if (!loadInput(1, argv, 1, &text)) return;
    u8 from[256], to[256];
    u32 count = expandSet(argv[1], from), targets = flags == 0 ? expandSet(argv[2], to) : 1;
    for (u32 i = 0; i < text.length && targets > 0; i++) {
        u32 k = 0;
        while (k < count && from[k] != text.data[i]) k++;
        if (k == count) outChar((char)text.data[i]);
        else if (flags == 0) outChar((char)to[k < targets ? k : targets - 1]);
    }
}

/**
 * @brief sed command: replaces text, s/old/new/ or s/old/new/g; -i changes the file.
 *
 * shortcut: plain text only, no regular expressions; add a matcher if scripts need patterns
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdSed(u32 argc, char* argv[]) {
    static const char usage[] = "sed [-i] s/old/new/[g] [file]";
    u32 flags;
    if (!takeOptions(&argc, argv, "i", &flags)) return;
    if (argc < 2 || argv[1][0] != 's' || argv[1][1] == '\0' || (flags != 0 && argc < 3)) return fail("usage", usage);
    char separator = argv[1][1];
    char* parts[3] = { argv[1] + 2, nullptr, nullptr };
    u32 part = 0;
    for (char* p = parts[0]; *p != '\0'; p++) {
        if (*p != separator || part == 2) continue;
        *p = '\0';
        parts[++part] = p + 1;
    }
    u32 oldLength = strLength(parts[0]);
    if (part != 2 || oldLength == 0) return fail("usage", usage);
    bool everywhere = parts[2][0] == 'g';

    Text text;
    if (!loadInput(argc, argv, 2, &text)) return;
    Capture edited = {};
    Capture* previous = capture;
    if (flags != 0) capture = &edited;
    const u8* line;
    u32 at = 0, length;
    while (nextLine(text, &at, &line, &length)) {
        bool done = false;
        for (u32 i = 0; i < length;) {
            if (!done && i + oldLength <= length && contains(line + i, oldLength, parts[0])) {
                out(parts[1]);
                i += oldLength;
                done = !everywhere;
            } else {
                outChar((char)line[i++]);
            }
        }
        outChar('\n');
    }
    capture = previous;
    kernelHeapFree(text.owned);
    if (flags == 0) return;
    if (edited.outOfMemory) fail("sed", "out of memory, nothing was written");
    else writePath("sed", argv[2], edited.data, edited.length, false);
    kernelHeapFree(edited.data);
}

/**
 * @brief nl, rev and tac commands: numbered lines, reversed characters and reversed order.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdLines(u32 argc, char* argv[]) {
    Text text;
    if (!loadInput(argc, argv, 1, &text)) return;
    const u8* line;
    u32 at = 0, length, number = 0;
    if (strEqual(argv[0], "tac")) {
        u32 end = text.length;
        if (end > 0 && text.data[end - 1] == '\n') end--;
        while (text.length > 0) {
            u32 start = end;
            while (start > 0 && text.data[start - 1] != '\n') start--;
            outBytes(text.data + start, end - start);
            outChar('\n');
            if (start == 0) break;
            end = start - 1;
        }
    } else while (nextLine(text, &at, &line, &length)) {
        if (argv[0][0] == 'n') {
            outAligned(++number, 5);
            out("  ");
            outBytes(line, length);
        } else {
            while (length > 0) outChar((char)line[--length]);
        }
        outChar('\n');
    }
    kernelHeapFree(text.owned);
}

/**
 * @brief tee command: shows the pipe input and also writes it to a file.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdTee(u32 argc, char* argv[]) {
    u32 flags;
    Text text;
    if (!takeOptions(&argc, argv, "a", &flags) || !loadInput(1, argv, 1, &text)) return;
    outBytes(text.data, text.length);
    for (u32 i = 1; i < argc; i++) writePath("tee", argv[i], text.data, text.length, flags != 0);
}

/**
 * @brief cmp and diff commands: tell where two files start to differ.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdCmp(u32 argc, char* argv[]) {
    Text a, b;
    if (!loadInput(argc, argv, 1, &a)) return;
    if (loadInput(argc, argv, 2, &b)) {
        u32 i = 0, line = 1;
        for (; i < a.length && i < b.length && a.data[i] == b.data[i]; i++) line += a.data[i] == '\n';
        if (i < a.length || i < b.length) {
            out("files differ: byte ");
            outU32(i + 1);
            outField(", line ", line, "");
            commandFailed = true;
        }
        kernelHeapFree(b.owned);
    }
    kernelHeapFree(a.owned);
}

/**
 * @brief du command: space used by each directory.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdDu(u32 argc, char* argv[]) {
    VfsNode* root = argc > 1 ? Vfs::resolvePath(cwd, argv[argc - 1]) : cwd;
    if (root == nullptr) return fail("du", "path not found");
    u32 depth = 0;
    for (VfsNode* n = root; n != nullptr; n = Vfs::nextInTree(n, root, &depth)) {
        if ((n != root && n->type != VfsNodeType::Directory) || !isVisible(n)) continue;
        u32 total = 0, inner = 0;
        for (VfsNode* f = n; f != nullptr; f = Vfs::nextInTree(f, n, &inner)) total += f->dataSize;
        outAligned(total, 7);
        out("  ");
        outPath(n);
        outChar('\n');
    }
}

/**
 * @brief basename, dirname and realpath commands: parts of a path.
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdPath(u32, char* argv[]) {
    if (argv[0][0] == 'r') {
        VfsNode* node = Vfs::resolvePath(cwd, argv[1]);
        if (node == nullptr) return fail("realpath", "not found");
        outPath(node);
        return outChar('\n');
    }
    char* path = argv[1];
    u32 end = strLength(path);
    while (end > 1 && path[end - 1] == '/') end--;
    u32 start = end;
    while (start > 0 && path[start - 1] != '/') start--;
    if (argv[0][0] == 'b') {
        path[end] = '\0';
        outLine(start == end ? "/" : path + start);
    } else {
        while (start > 1 && path[start - 1] == '/') start--;
        path[start] = '\0';
        outLine(start == 0 ? "." : path);
    }
}

/**
 * @brief file command: tells what a file looks like.
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdFile(u32, char* argv[]) {
    VfsNode* node = Vfs::resolvePath(cwd, argv[1]);
    if (node == nullptr) return fail("file", "not found");
    out(argv[1]);
    out(": ");
    if (node->type == VfsNodeType::Directory) return outLine("directory");
    if (node->type == VfsNodeType::Device) return outLine(node->parent == Vfs::resolvePath(Vfs::getRoot(), "/bin") ? "command" : "device");
    if (node->dataSize == 0) return outLine("empty");
    if (!checkAllowed("file", node, 4)) return;
    bool isText = true;
    for (u32 i = 0; i < node->dataSize; i++) {
        u8 c = node->dataBuffer[i];
        isText = isText && (c >= ' ' || c == '\n' || c == '\r' || c == '\t');
    }
    outLine(isText ? "text" : "binary data");
}

/**
 * @brief chmod command: 644, +w or -w (for everybody).
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdChmod(u32 argc, char* argv[]) {
    char sign = argv[1][0];
    bool isLetter = sign == '+' || sign == '-';
    u32 bits = 0;
    for (const char* p = argv[1] + isLetter; *p != '\0'; p++) {
        if (isLetter && (*p == 'r' || *p == 'w' || *p == 'x')) bits |= *p == 'r' ? 0444 : *p == 'w' ? 0222 : 0111;
        else if (!isLetter && *p >= '0' && *p <= '7' && bits <= 077) bits = bits * 8 + (u32)(*p - '0');
        else return fail("chmod", "use a number such as 644, or +r -w +x");
    }
    for (u32 i = 2; i < argc; i++) {
        VfsNode* node = Vfs::resolvePath(cwd, argv[i]);
        if (node == nullptr) fail("chmod", "not found");
        else if (Vfs::user != Vfs::ROOT && Vfs::user != node->owner) fail("chmod", "only the owner can do this (try sudo)");
        else node->mode = (u16)(sign == '+' ? node->mode | bits : sign == '-' ? node->mode & ~bits : bits);
    }
}

/**
 * @brief chown command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdChown(u32 argc, char* argv[]) {
    bool isRoot = strEqual(argv[1], "root");
    if (!isRoot && !strEqual(argv[1], "morley")) return fail("chown", "unknown user (root or morley)");
    for (u32 i = 2; i < argc; i++) {
        VfsNode* node = Vfs::resolvePath(cwd, argv[i]);
        if (node == nullptr) fail("chown", "not found");
        else node->owner = isRoot ? Vfs::ROOT : Vfs::MORLEY;
    }
}

/**
 * @brief cksum and sha256sum commands.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdSum(u32 argc, char* argv[]) {
    Text text;
    if (!loadInput(argc, argv, 1, &text)) return;
    if (argv[0][0] == 'c') {
        outHex(crc32(0, text.data, text.length), 8);
        outChar(' ');
        outU32(text.length);
    } else {
        Sha256 hash;
        u8 digest[32];
        hash.update(text.data, text.length);
        hash.finish(digest);
        for (u8 byte : digest) outHex(byte, 2);
    }
    out("  ");
    outLine(argc > 1 ? argv[1] : "-");
    kernelHeapFree(text.owned);
}

/**
 * @brief base64 command: encodes, or decodes with -d.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdBase64(u32 argc, char* argv[]) {
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    u32 flags;
    Text text;
    if (!takeOptions(&argc, argv, "d", &flags) || !loadInput(argc, argv, 1, &text)) return;
    u32 value = 0, bits = 0;
    if (flags == 0) {
        for (u32 i = 0; i < text.length; i += 3) {
            u32 n = text.length - i;
            value = (u32)text.data[i] << 16 | (n > 1 ? (u32)text.data[i + 1] << 8 : 0) | (n > 2 ? text.data[i + 2] : 0);
            for (u32 k = 0; k < 4; k++) outChar(k <= n ? digits[value >> (18 - 6 * k) & 63] : '=');
            if (i % 57 == 54) outChar('\n');
        }
        if (text.length % 57 != 0) outChar('\n');
    } else {
        for (u32 i = 0; i < text.length && text.data[i] != '='; i++) {
            u8 c = text.data[i];
            if (c == '\n' || c == '\r') continue;
            u32 k = 0;
            while (k < 64 && (u8)digits[k] != c) k++;
            if (k == 64) {
                fail("base64", "invalid input");
                break;
            }
            value = value << 6 | k;
            bits += 6;
            if (bits < 8) continue;
            bits -= 8;
            outChar((char)(value >> bits));
        }
    }
    kernelHeapFree(text.owned);
}

/**
 * @brief seq command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdSeq(u32 argc, char* argv[]) {
    u32 first = 1, last;
    if ((argc > 2 && !parseU32(argv[1], &first)) || !parseU32(argv[argc > 2 ? 2 : 1], &last)) return fail("seq", "invalid number");
    for (u32 i = first; i >= first && i <= last && !interrupted(); i++) outField("", i, "");
}

#define SCREEN_ROWS 22u
#define SCREEN_COLUMNS 79u

/**
 * @brief less and more commands: one page at a time.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdLess(u32 argc, char* argv[]) {
    Text text;
    if (!loadInput(argc, argv, 1, &text)) return;
    const u8* line;
    u32 at = 0, length, room = SCREEN_ROWS;
    while (nextLine(text, &at, &line, &length)) {
        outBytes(line, length);
        outChar('\n');
        u32 rows = length / (SCREEN_COLUMNS + 1) + 1;
        room = room > rows ? room - rows : 0;
        if (room > 0 || capture != nullptr || at >= text.length) continue;
        out("-- space: next page, Enter: next line, q: quit --");
        terminal.flush();
        char key = '\0';
        while (!terminal.get(&key)) {
            if (!terminal.isOpen()) key = 'q';
            if (key == 'q') break;
            Scheduler::sleepTicks(5);
        }
        out("\r\x1b[K");
        if (key == 'q' || key == CTRL_C) break;
        room = key == '\r' || key == '\n' ? 1 : SCREEN_ROWS;
    }
    kernelHeapFree(text.owned);
}

/* ---------------------------------------------------------------- editor */

#define CTRL(letter) ((letter) - 'A' + 1)
#define EDITOR_SPARE 4096u /* bytes that can be added before saving and opening again */

/**
 * @brief Keys that arrive as several characters.
 * @author Érick Radmann
 */
enum EditorKey : u32 { KEY_NONE = 0, KEY_UP = 256, KEY_DOWN, KEY_RIGHT, KEY_LEFT, KEY_HOME, KEY_END, KEY_PAGE_UP, KEY_PAGE_DOWN, KEY_DELETE };

/**
 * @brief Text being edited.
 * @author Érick Radmann
 */
struct Editor {
    u8* text;
    u32 length, capacity;
    u32 cursor;             /* position in the text */
    u32 top;                /* first line on the screen */
    u32 drawn[SCREEN_ROWS]; /* checksum of what each row shows */
    bool isChanged;
};

/**
 * @brief Waits for a key.
 * @return character or KEY_...; CTRL('X') if the session ended
 * @author Érick Radmann
 */
static u32 readKey() {
    char c;
    while (!terminal.get(&c)) {
        if (!terminal.isOpen()) return CTRL('X');
        Scheduler::sleepTicks(2);
    }
    if (c != 0x1B) return (u8)c;
    char code[3] = {};
    for (u32 i = 0; i < 3; i++) {
        u32 start = Scheduler::currentTick();
        while (!terminal.get(&code[i])) {
            if (Scheduler::currentTick() - start > 50) return KEY_NONE;
            Scheduler::sleepTicks(1);
        }
        if (i == 1 && (code[1] < '0' || code[1] > '9')) break;
    }
    switch (code[1]) {
        case 'A': return KEY_UP;
        case 'B': return KEY_DOWN;
        case 'C': return KEY_RIGHT;
        case 'D': return KEY_LEFT;
        case 'H': case '1': case '7': return KEY_HOME;
        case 'F': case '4': case '8': return KEY_END;
        case '3': return KEY_DELETE;
        case '5': return KEY_PAGE_UP;
        case '6': return KEY_PAGE_DOWN;
        default: return KEY_NONE;
    }
}

/**
 * @brief Start of the line that contains a position.
 * @param e editor
 * @param at position
 * @return position of its first character
 * @author Érick Radmann
 */
static u32 lineStart(const Editor& e, u32 at) {
    while (at > 0 && e.text[at - 1] != '\n') at--;
    return at;
}

/**
 * @brief End of the line that contains a position.
 * @param e editor
 * @param at position
 * @return position of its line break, or the end of the text
 * @author Érick Radmann
 */
static u32 lineEnd(const Editor& e, u32 at) {
    while (at < e.length && e.text[at] != '\n') at++;
    return at;
}

/**
 * @brief Moves the cursor one line up or down, keeping the column if possible.
 * @param e editor
 * @param isDown direction
 * @author Érick Radmann
 */
static void moveLine(Editor& e, bool isDown) {
    u32 start = lineStart(e, e.cursor), column = e.cursor - start;
    if (isDown) {
        u32 end = lineEnd(e, e.cursor);
        if (end == e.length) return;
        start = end + 1;
    } else {
        if (start == 0) return;
        start = lineStart(e, start - 1);
    }
    u32 end = lineEnd(e, start);
    e.cursor = start + column < end ? start + column : end;
}

/**
 * @brief Puts the terminal cursor somewhere.
 * @param row row, from 1
 * @param column column, from 1
 * @author Érick Radmann
 */
static void placeCursor(u32 row, u32 column) {
    out("\x1b[");
    outU32(row);
    outChar(';');
    outU32(column);
    outChar('H');
}

/**
 * @brief Draws the rows that changed since the last time.
 * @param e editor
 * @param name file name
 * @author Érick Radmann
 */
static void draw(Editor& e, const char* name) {
    u32 line = 0, start = lineStart(e, e.cursor), column = e.cursor - start;
    for (u32 i = 0; i < start; i++) line += e.text[i] == '\n';
    if (line < e.top) e.top = line;
    if (line >= e.top + SCREEN_ROWS) e.top = line - SCREEN_ROWS + 1;
    u32 shift = column >= SCREEN_COLUMNS ? column - SCREEN_COLUMNS + 1 : 0; /* long lines slide sideways */

    u32 at = 0;
    for (u32 skipped = 0; skipped < e.top; skipped++) at = lineEnd(e, at) + 1;
    for (u32 row = 0; row < SCREEN_ROWS; row++) {
        u32 end = at <= e.length ? lineEnd(e, at) : at, from = at + shift < end ? at + shift : end;
        u32 shown = end - from < SCREEN_COLUMNS ? end - from : SCREEN_COLUMNS;
        u32 sum = crc32(at <= e.length ? 1 : 0, e.text + (from <= e.length ? from : 0), shown);
        if (sum != e.drawn[row]) {
            placeCursor(row + 1, 1);
            if (at > e.length) outChar('~');
            for (u32 i = 0; i < shown; i++) outChar(e.text[from + i] == '\t' ? ' ' : (char)e.text[from + i]);
            out("\x1b[K");
            e.drawn[row] = sum;
        }
        at = at <= e.length ? end + 1 : at;
    }
    placeCursor(SCREEN_ROWS + 1, 1);
    out("\x1b[7m ");
    out(name);
    out(e.isChanged ? " (changed)" : "");
    out("  line ");
    outU32(line + 1);
    out("  Ctrl+S save  Ctrl+X exit  Ctrl+K delete line \x1b[0m\x1b[K");
    placeCursor(line - e.top + 1, column - shift + 1);
    terminal.flush();
}

/**
 * @brief Removes bytes at a position.
 * @param e editor
 * @param at position
 * @param count number of bytes
 * @author Érick Radmann
 */
static void erase(Editor& e, u32 at, u32 count) {
    for (u32 i = at; i + count < e.length; i++) e.text[i] = e.text[i + count];
    e.length -= count;
    e.isChanged = true;
}

/**
 * @brief nano command: full-screen editor.
 * @param argv command arguments
 * @author Érick Radmann
 */
void cmdNano(u32, char* argv[]) {
    if (capture != nullptr || hasPipe) return fail("nano", "needs the terminal");
    VfsNode* node = Vfs::resolvePath(cwd, argv[1]);
    if (node != nullptr && node->type != VfsNodeType::File) return fail("nano", "not a file");
    if (node != nullptr && !checkAllowed("nano", node, 4)) return;
    Editor* e = (Editor*)kernelHeapAlloc(sizeof(Editor), 4);
    u32 length = node != nullptr ? node->dataSize : 0;
    u8* text = e != nullptr ? kernelHeapAlloc(length + EDITOR_SPARE, 4) : nullptr;
    if (text == nullptr) {
        kernelHeapFree((u8*)e);
        return fail("nano", "out of memory");
    }
    *e = { text, length, length + EDITOR_SPARE, 0, 0, {}, false };
    for (u32 i = 0; i < length; i++) text[i] = node->dataBuffer[i];
    out("\x1b[2J");
    for (u32& sum : e->drawn) sum = 0xFFFFFFFF;

    for (bool isOpen = true; isOpen;) {
        draw(*e, argv[1]);
        u32 key = readKey(), start = lineStart(*e, e->cursor);
        if (key == KEY_UP || key == KEY_DOWN) moveLine(*e, key == KEY_DOWN);
        else if (key == KEY_PAGE_UP || key == KEY_PAGE_DOWN) for (u32 i = 0; i < SCREEN_ROWS; i++) moveLine(*e, key == KEY_PAGE_DOWN);
        else if (key == KEY_LEFT && e->cursor > 0) e->cursor--;
        else if (key == KEY_RIGHT && e->cursor < e->length) e->cursor++;
        else if (key == KEY_HOME) e->cursor = start;
        else if (key == KEY_END) e->cursor = lineEnd(*e, e->cursor);
        else if (key == KEY_DELETE && e->cursor < e->length) erase(*e, e->cursor, 1);
        else if ((key == 0x7F || key == 0x08) && e->cursor > 0) erase(*e, --e->cursor, 1);
        else if (key == CTRL('K') && e->length > 0) {
            u32 end = lineEnd(*e, e->cursor);
            erase(*e, start, end - start + (end < e->length));
            e->cursor = start;
        } else if (key == CTRL('S') || key == CTRL('O')) {
            placeCursor(SCREEN_ROWS + 2, 1);
            if (writePath("nano", argv[1], e->text, e->length, false)) {
                e->isChanged = false;
                out("saved (use sync to keep it after a reset)\x1b[K");
            }
        } else if (key == CTRL('X') || key == CTRL_C) {
            isOpen = false;
            if (!e->isChanged || !terminal.isOpen()) continue;
            placeCursor(SCREEN_ROWS + 2, 1);
            out("Save the changes? y: yes, n: no, other key: go back\x1b[K");
            terminal.flush();
            u32 answer = readKey();
            if (answer == 'y') isOpen = !writePath("nano", argv[1], e->text, e->length, false);
            else isOpen = answer != 'n' && terminal.isOpen();
        } else if (key == '\r' || key == '\n' || key == '\t' || (key >= ' ' && key < 256 && key != 0x7F)) {
            if (e->length == e->capacity) {
                placeCursor(SCREEN_ROWS + 2, 1);
                out("no more room: save and open the file again\x1b[K");
                continue;
            }
            for (u32 i = e->length; i > e->cursor; i--) e->text[i] = e->text[i - 1];
            e->text[e->cursor++] = key == '\r' ? '\n' : (u8)key;
            e->length++;
            e->isChanged = true;
        }
    }
    placeCursor(SCREEN_ROWS + 2, 1);
    out("\x1b[K\n");
    kernelHeapFree(e->text);
    kernelHeapFree((u8*)e);
}
