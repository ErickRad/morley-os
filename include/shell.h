#pragma once

#include "kernelTypes.h"
#include "vfs.h"

class Shell {
public:
    static void init();

    /* funcao de entrada de thread (loop infinito) */
    static void runLoop(void* arg);

private:
    static void printPrompt();
    static void processLine(char* line);
    static u32 tokenize(char* line, char* argv[], u32 maxArgs);

    static void cmdHelp();
    static void cmdLs(u32 argc, char* argv[]);
    static void cmdCd(u32 argc, char* argv[]);
    static void cmdPwd();
    static void cmdMkdir(u32 argc, char* argv[]);
    static void cmdTouch(u32 argc, char* argv[]);
    static void cmdRm(u32 argc, char* argv[]);
    static void cmdCat(u32 argc, char* argv[]);
    static void cmdWrite(u32 argc, char* argv[]);
    static void cmdAppend(u32 argc, char* argv[]);
    static void cmdPs();
    static void cmdMeminfo();
    static void cmdRun(u32 argc, char* argv[]);
    static void cmdEcho(u32 argc, char* argv[]);
    static void cmdUptime();

    static char lineBuffer[SHELL_LINE_MAX];
    static VfsNode* currentDirectory;
};
