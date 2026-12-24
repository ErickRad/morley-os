/**
 * @file shellCore.h
 * @brief What the command files share: output, input, files and the command table.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"
#include "vfs.h"
#include "scheduler.h"

#define CTRL_C 0x03
#define CTRL_D 0x04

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
    bool needsRoot;
    const char* usage;
    const char* description;
};
extern const Command commands[];
extern const u32 commandCount;

/**
 * @brief Tells whether the current command must stop.
 * @return true after Ctrl+C or a closed session
 * @author Érick Radmann
 */
bool interrupted();

/**
 * @brief Waits, unless interrupted.
 * @param ms time
 * @return false after Ctrl+C or a closed session
 * @author Érick Radmann
 */
bool pauseFor(u32 ms);

/**
 * @brief Refuses an action to a user other than root.
 * @param cmd command name, used in the error message
 * @return true for root; otherwise the error was already shown
 * @author Érick Radmann
 */
bool requireRoot(const char* cmd);

/**
 * @brief Checks the permissions of a node, and of the directories it is in.
 * @param cmd command name, used in the error message
 * @param node file system node
 * @param permission 4 to read, 2 to write, 1 to enter a directory
 * @return false if refused (the error was already shown)
 * @author Érick Radmann
 */
bool checkAllowed(const char* cmd, const VfsNode* node, u32 permission);

/**
 * @brief Tells whether the user may see that a node exists.
 * @param node file system node
 * @return false if it is inside a directory closed to the user
 * @author Érick Radmann
 */
bool isVisible(const VfsNode* node);

/**
 * @brief Asks for something that must not appear on the screen.
 * @param prompt text shown first, on the terminal even inside a pipe
 * @param text receives the line
 * @param capacity size of text
 * @return false after Ctrl+C, Ctrl+D or a closed session
 * @author Érick Radmann
 */
bool readSecret(const char* prompt, char* text, u32 capacity);

#define PASSWORD_MIN 8u
#define PASSWORD_MAX 64u

/**
 * @brief Asks for a new password, twice.
 * @param cmd command name, used in the error message
 * @param password receives the text; erase it after use
 * @return false if they are different, too short, or on Ctrl+C (the error was already shown)
 * @author Érick Radmann
 */
bool readNewPassword(const char* cmd, char password[PASSWORD_MAX + 1]);

/**
 * @brief Reads bytes written in hexadecimal.
 * @param text digits
 * @param length characters available
 * @param bytes receives them
 * @param count bytes wanted
 * @return false if there are not enough digits
 * @author Érick Radmann
 */
bool readHex(const u8* text, u32 length, u8* bytes, u32 count);

/**
 * @brief Removes the leading options, such as -r or -la, from the arguments.
 * @param argc number of arguments; updated
 * @param argv command arguments; updated
 * @param known letters accepted
 * @param flags receives one bit per letter, in the order of known
 * @return false for an unknown option (the error was already shown)
 * @author Érick Radmann
 */
bool takeOptions(u32* argc, char* argv[], const char* known, u32* flags);

/**
 * @brief Takes the next line of a text.
 * @param text text
 * @param at position, starting at 0; updated
 * @param line receives the start of the line
 * @param length receives its size, without the line break
 * @return false at the end
 * @author Érick Radmann
 */
bool nextLine(const Text& text, u32* at, const u8** line, u32* length);

/**
 * @brief Writes bytes to the command output.
 * @param data bytes
 * @param length number of bytes
 * @author Érick Radmann
 */
void outBytes(const u8* data, u32 length);

/**
 * @brief Writes a number aligned to the right.
 * @param value value
 * @param width minimum width
 * @author Érick Radmann
 */
void outAligned(u32 value, u32 width);

/**
 * @brief Runs a line, with pipes, redirection and ; && ||.
 * @param line typed line
 * @author Érick Radmann
 */
void processLine(const char* line);

extern Terminal terminal;
extern bool commandFailed;
extern bool overNetwork;          /* the current session arrived through the Wi-Fi */
extern bool overBluetooth;        /* or through the Bluetooth */
extern Capture* capture;          /* destination of the output, or nullptr for the terminal */
extern VfsNode* cwd;
extern VfsNode* homeDir;
extern const u8* pipeData;        /* input coming from a pipe */
extern u32 pipeLength;
extern bool hasPipe;

/**
 * @brief Compares two strings.
 * @param a first string
 * @param b second string
 * @return true if they are equal
 * @author Érick Radmann
 */
bool strEqual(const char* a, const char* b);

/**
 * @brief Length of a string.
 * @param s zero-terminated text
 * @return characters, without the final zero
 * @author Érick Radmann
 */
u32 strLength(const char* s);

/**
 * @brief Looks for a string inside another.
 * @param text bytes to search
 * @param textLen size of text
 * @param needle text to find
 * @param anyCase true to treat capital and small letters as equal
 * @return true if found
 * @author Érick Radmann
 */
bool contains(const u8* text, u32 textLen, const char* needle, bool anyCase = false);

/**
 * @brief Parses an unsigned number.
 *
 * decimal or 0x...; false if invalid or larger than 32 bits
 * @param s zero-terminated text
 * @param out receives the number
 * @return true if valid
 * @author Érick Radmann
 */
bool parseU32(const char* s, u32* out);

/**
 * @brief Writes a character to the command output.
 * @param c character
 * @author Érick Radmann
 */
void outChar(char c);

/**
 * @brief Writes a string to the command output.
 * @param s zero-terminated text
 * @author Érick Radmann
 */
void out(const char* s);

/**
 * @brief Writes a string and a line break.
 * @param s zero-terminated text
 * @author Érick Radmann
 */
void outLine(const char* s);

/**
 * @brief Writes a number in decimal.
 * @param value value
 * @author Érick Radmann
 */
void outU32(u32 value);

/**
 * @brief Writes a number in hexadecimal.
 * @param value value
 * @param digits number of digits
 * @author Érick Radmann
 */
void outHex(u32 value, u32 digits);

/**
 * @brief Writes a string padded with spaces.
 * @param s zero-terminated text
 * @param width minimum width
 * @author Érick Radmann
 */
void outPadded(const char* s, u32 width);

/**
 * @brief Writes a "label number unit" line.
 * @param label label
 * @param value value
 * @param unit unit
 * @author Érick Radmann
 */
void outField(const char* label, u32 value, const char* unit);

/**
 * @brief Shows an error on the terminal, even with redirected output.
 * @param cmd command name, used in the error message
 * @param message error description
 * @author Érick Radmann
 */
void fail(const char* cmd, const char* message);

/**
 * @brief Reads the contents of a node.
 * @param cmd command name, used in the error message
 * @param node file system node
 * @param text receives the contents
 * @return false on failure (the error was already shown)
 * @author Érick Radmann
 */
bool loadNode(const char* cmd, VfsNode* node, Text* text);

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
bool loadInput(u32 argc, char* argv[], u32 index, Text* text);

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
bool splitPath(const char* cmd, const char* path, VfsNode** parent, char* name);

/**
 * @brief Creates a file or directory from its path.
 * @param cmd command name, used in the error message
 * @param path absolute or relative path
 * @param directory true for a directory
 * @return created node, or nullptr (the error was already shown)
 * @author Érick Radmann
 */
VfsNode* createAt(const char* cmd, const char* path, bool directory);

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
bool writePath(const char* cmd, const char* path, const u8* data, u32 length, bool append);

/**
 * @brief Turns captured output into a file, without a second copy in memory.
 * @param cmd command name, used in the error message
 * @param path absolute or relative path
 * @param text output; may become empty, because its memory goes to the file
 * @param append true adds to the end, false overwrites
 * @return false on failure (the error was already shown)
 * @author Érick Radmann
 */
bool saveCapture(const char* cmd, const char* path, Capture* text, bool append);

/**
 * @brief Writes the absolute path of a node.
 * @param node file system node
 * @author Érick Radmann
 */
void outPath(VfsNode* node);

/**
 * @brief Writes bytes, ensuring a line break at the end.
 * @param data source bytes
 * @param length number of bytes
 * @author Érick Radmann
 */
void outText(const u8* data, u32 length);

/**
 * @brief Parses and validates a pin.
 * @param cmd command name, used in the error message
 * @param text text to parse
 * @param output true requires a pin with output
 * @param pin receives the pin
 * @return false if invalid (the error was already shown)
 * @author Érick Radmann
 */
bool parsePin(const char* cmd, const char* text, bool output, u32* pin);

/**
 * @brief Creates a background task and shows its id.
 * @param name name shown by ps
 * @param entry entry function
 * @param arg argument
 * @param core core or SCHEDULER_ANY_CORE
 * @author Érick Radmann
 */
void startTask(const char* name, ThreadEntryFunc entry, u32 arg, u32 core);

/**
 * @brief Saves the files to flash.
 * @param cmd command name, used in the error message
 * @return false on failure (the error was already shown)
 * @author Érick Radmann
 */
bool saveFiles(const char* cmd);

/**
 * @brief Writes an IPv4 address.
 * @param address address, most significant byte first in the number
 * @author Érick Radmann
 */
void outAddress(u32 address);

/**
 * @brief Finds and runs a command.
 * @param argc number of arguments, counting the command name
 * @param argv command arguments
 * @author Érick Radmann
 */
void runCommand(u32 argc, char* argv[]);
