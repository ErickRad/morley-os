#include "shell.h"
#include "uartDriver.h"
#include "scheduler.h"
#include "kernelHeap.h"

char Shell::lineBuffer[SHELL_LINE_MAX];
VfsNode* Shell::currentDirectory = nullptr;

static bool strEqual(const char* a, const char* b) {
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) return false;
        a++; b++;
    }
    return *a == *b;
}

void Shell::init() {
    currentDirectory = Vfs::getRoot();
}

void Shell::printPrompt() {
    char pathBuf[MAX_PATH_LEN];
    Vfs::buildFullPath(currentDirectory, pathBuf, MAX_PATH_LEN);
    UartDriver::putString(pathBuf);
    UartDriver::putString(" $ ");
}

u32 Shell::tokenize(char* line, char* argv[], u32 maxArgs) {
    u32 argc = 0;
    u32 pos = 0;

    while (line[pos] != '\0' && argc < maxArgs) {
        while (line[pos] == ' ') pos++;
        if (line[pos] == '\0') break;

        argv[argc++] = &line[pos];

        while (line[pos] != '\0' && line[pos] != ' ') pos++;
        if (line[pos] == ' ') {
            line[pos] = '\0';
            pos++;
        }
    }
    return argc;
}

void Shell::runLoop(void*) {
    Shell::init();

    UartDriver::putStringLine("");
    UartDriver::putStringLine("hello from morley!");
    printPrompt();

    u32 lineLength = 0;

    for (;;) {
        char c;
        if (UartDriver::tryGetChar(&c)) {
            if (c == '\r' || c == '\n') {
                UartDriver::putString("\r\n");
                lineBuffer[lineLength] = '\0';
                if (lineLength > 0) {
                    processLine(lineBuffer);
                }
                lineLength = 0;
                printPrompt();
            } else if (c == 0x7F || c == 0x08) {
                if (lineLength > 0) {
                    lineLength--;
                    UartDriver::putString("\b \b");
                }
            } else if (lineLength < SHELL_LINE_MAX - 1) {
                lineBuffer[lineLength++] = c;
                UartDriver::putChar(c);
            }
        } else {
            Scheduler::yield();
        }
    }
}

void Shell::processLine(char* line) {
    char* argv[SHELL_MAX_ARGS];
    u32 argc = tokenize(line, argv, SHELL_MAX_ARGS);
    if (argc == 0) return;

    const char* cmd = argv[0];

    if (strEqual(cmd, "help")) {
        cmdHelp();
    } else if (strEqual(cmd, "ls")) {
        cmdLs(argc, argv);
    } else if (strEqual(cmd, "cd")) {
        cmdCd(argc, argv);
    } else if (strEqual(cmd, "pwd")) {
        cmdPwd();
    } else if (strEqual(cmd, "mkdir")) {
        cmdMkdir(argc, argv);
    } else if (strEqual(cmd, "touch")) {
        cmdTouch(argc, argv);
    } else if (strEqual(cmd, "rm")) {
        cmdRm(argc, argv);
    } else if (strEqual(cmd, "cat")) {
        cmdCat(argc, argv);
    } else if (strEqual(cmd, "write")) {
        cmdWrite(argc, argv);
    } else if (strEqual(cmd, "append")) {
        cmdAppend(argc, argv);
    } else if (strEqual(cmd, "ps")) {
        cmdPs();
    } else if (strEqual(cmd, "meminfo")) {
        cmdMeminfo();
    } else if (strEqual(cmd, "run")) {
        cmdRun(argc, argv);
    } else if (strEqual(cmd, "echo")) {
        cmdEcho(argc, argv);
    } else if (strEqual(cmd, "uptime")) {
        cmdUptime();
    } else {
        UartDriver::putString("Comando desconhecido: ");
        UartDriver::putStringLine(cmd);
        UartDriver::putStringLine("Digite 'help' para lista de comandos.");
    }
}

void Shell::cmdHelp() {
    UartDriver::putStringLine("Comandos disponiveis:");
    UartDriver::putStringLine("  ls [dir]           - lista conteudo do diretorio");
    UartDriver::putStringLine("  cd <dir>           - muda diretorio atual");
    UartDriver::putStringLine("  pwd                - mostra diretorio atual");
    UartDriver::putStringLine("  mkdir <nome>       - cria diretorio");
    UartDriver::putStringLine("  touch <nome>       - cria arquivo vazio");
    UartDriver::putStringLine("  rm <nome>          - remove arquivo/dir vazio");
    UartDriver::putStringLine("  cat <arquivo>      - mostra conteudo do arquivo");
    UartDriver::putStringLine("  write <arq> <txt>  - escreve texto (sobrescreve)");
    UartDriver::putStringLine("  append <arq> <txt> - adiciona texto ao final");
    UartDriver::putStringLine("  ps                 - lista threads do kernel");
    UartDriver::putStringLine("  meminfo            - uso de heap do kernel");
    UartDriver::putStringLine("  run <alvo>         - dispara tarefa de processamento de exemplo");
    UartDriver::putStringLine("  echo <texto>       - ecoa texto");
    UartDriver::putStringLine("  uptime             - ticks desde o boot");
}

void Shell::cmdLs(u32 argc, char* argv[]) {
    VfsNode* target = currentDirectory;
    if (argc >= 2) {
        target = Vfs::resolvePath(currentDirectory, argv[1]);
        if (target == nullptr) {
            UartDriver::putStringLine("ls: caminho nao encontrado");
            return;
        }
    }
    if (target->type != VfsNodeType::Directory) {
        UartDriver::putStringLine("ls: nao e um diretorio");
        return;
    }

    VfsNode* child = target->firstChild;
    if (child == nullptr) {
        UartDriver::putStringLine("(vazio)");
        return;
    }
    while (child != nullptr) {
        if (child->type == VfsNodeType::Directory) {
            UartDriver::putString("[DIR]  ");
        } else {
            UartDriver::putString("[FILE] ");
        }
        UartDriver::putString(child->name);
        if (child->type == VfsNodeType::File) {
            UartDriver::putString("  (");
            UartDriver::putU32(child->dataSize);
            UartDriver::putString(" bytes)");
        }
        UartDriver::putString("\r\n");
        child = child->nextSibling;
    }
}

void Shell::cmdCd(u32 argc, char* argv[]) {
    if (argc < 2) {
        currentDirectory = Vfs::getRoot();
        return;
    }
    VfsNode* target = Vfs::resolvePath(currentDirectory, argv[1]);
    if (target == nullptr) {
        UartDriver::putStringLine("cd: caminho nao encontrado");
        return;
    }
    if (target->type != VfsNodeType::Directory) {
        UartDriver::putStringLine("cd: nao e um diretorio");
        return;
    }
    currentDirectory = target;
}

void Shell::cmdPwd() {
    char pathBuf[MAX_PATH_LEN];
    Vfs::buildFullPath(currentDirectory, pathBuf, MAX_PATH_LEN);
    UartDriver::putStringLine(pathBuf);
}

void Shell::cmdMkdir(u32 argc, char* argv[]) {
    if (argc < 2) {
        UartDriver::putStringLine("uso: mkdir <nome>");
        return;
    }
    VfsNode* node = Vfs::createDirectory(currentDirectory, argv[1]);
    if (node == nullptr) {
        UartDriver::putStringLine("mkdir: falha (ja existe ou sem espaco)");
    }
}

void Shell::cmdTouch(u32 argc, char* argv[]) {
    if (argc < 2) {
        UartDriver::putStringLine("uso: touch <nome>");
        return;
    }
    VfsNode* node = Vfs::createFile(currentDirectory, argv[1]);
    if (node == nullptr) {
        UartDriver::putStringLine("touch: falha (ja existe ou sem espaco)");
    }
}

void Shell::cmdRm(u32 argc, char* argv[]) {
    if (argc < 2) {
        UartDriver::putStringLine("uso: rm <nome>");
        return;
    }
    if (!Vfs::removeNode(currentDirectory, argv[1])) {
        UartDriver::putStringLine("rm: falha (nao encontrado ou diretorio nao vazio)");
    }
}

void Shell::cmdCat(u32 argc, char* argv[]) {
    if (argc < 2) {
        UartDriver::putStringLine("uso: cat <arquivo>");
        return;
    }
    VfsNode* file = Vfs::resolvePath(currentDirectory, argv[1]);
    if (file == nullptr || file->type != VfsNodeType::File) {
        UartDriver::putStringLine("cat: arquivo nao encontrado");
        return;
    }

    static u8 readBuf[1024];
    u32 toRead = file->dataSize < sizeof(readBuf) ? file->dataSize : sizeof(readBuf);
    s32 got = Vfs::readFile(file, readBuf, toRead);
    if (got > 0) {
        for (s32 i = 0; i < got; i++) {
            UartDriver::putChar((char)readBuf[i]);
        }
    }
    UartDriver::putString("\r\n");
}

/* junta argv[from..argc) com espacos, para reconstruir texto de write/append */
static u32 joinArgs(u32 argc, char* argv[], u32 from, u8* outBuf, u32 outCap) {
    u32 pos = 0;
    for (u32 i = from; i < argc; i++) {
        const char* s = argv[i];
        while (*s != '\0' && pos < outCap - 1) {
            outBuf[pos++] = (u8)*s;
            s++;
        }
        if (i != argc - 1 && pos < outCap - 1) {
            outBuf[pos++] = ' ';
        }
    }
    return pos;
}

void Shell::cmdWrite(u32 argc, char* argv[]) {
    if (argc < 3) {
        UartDriver::putStringLine("uso: write <arquivo> <texto...>");
        return;
    }
    VfsNode* file = Vfs::resolvePath(currentDirectory, argv[1]);
    if (file == nullptr || file->type != VfsNodeType::File) {
        UartDriver::putStringLine("write: arquivo nao encontrado (use touch antes)");
        return;
    }
    static u8 buf[1024];
    u32 len = joinArgs(argc, argv, 2, buf, sizeof(buf));
    Vfs::writeFile(file, buf, len, false);
}

void Shell::cmdAppend(u32 argc, char* argv[]) {
    if (argc < 3) {
        UartDriver::putStringLine("uso: append <arquivo> <texto...>");
        return;
    }
    VfsNode* file = Vfs::resolvePath(currentDirectory, argv[1]);
    if (file == nullptr || file->type != VfsNodeType::File) {
        UartDriver::putStringLine("append: arquivo nao encontrado (use touch antes)");
        return;
    }
    static u8 buf[1024];
    u32 len = joinArgs(argc, argv, 2, buf, sizeof(buf));
    Vfs::writeFile(file, buf, len, true);
}

void Shell::cmdPs() {
    Scheduler::listThreads();
}

void Shell::cmdMeminfo() {
    UartDriver::putString("Heap livre: ");
    UartDriver::putU32(kernelHeapFreeBytes());
    UartDriver::putStringLine(" bytes");
    UartDriver::putString("Heap em uso: ");
    UartDriver::putU32(kernelHeapUsedBytes());
    UartDriver::putStringLine(" bytes");
}

/* Tarefa de exemplo de "processamento": conta ate N gerando carga de CPU,
 * demonstrando uma thread real sendo escalonada pelo scheduler enquanto
 * o shell continua respondendo (prova de multithread funcionando). */
static void demoProcessingTask(void* arg) {
    u32 iterations = (u32)(uintptr_t)arg;
    volatile u32 accumulator = 0;
    for (u32 i = 0; i < iterations; i++) {
        accumulator += i;
        if ((i % 100000) == 0) {
            Scheduler::yield();
        }
    }
    UartDriver::putString("[thread] processamento concluido, resultado=");
    UartDriver::putU32(accumulator);
    UartDriver::putString("\r\n");
}

void Shell::cmdRun(u32 argc, char* argv[]) {
    if (argc < 2) {
        UartDriver::putStringLine("uso: run <processamento|core0|core1>");
        return;
    }

    if (strEqual(argv[1], "processamento")) {
        s32 tid = Scheduler::createThread("demo-proc", demoProcessingTask,
                                          (void*)(uintptr_t)2000000,
                                          10, 4096, SCHEDULER_ANY_CORE);
        if (tid < 0) {
            UartDriver::putStringLine("run: falha ao criar thread (sem slots)");
        } else {
            UartDriver::putString("Thread criada, id=");
            UartDriver::putU32((u32)tid);
            UartDriver::putStringLine("");
        }
    } else if (strEqual(argv[1], "core0")) {
        Scheduler::createThread("demo-core0", demoProcessingTask,
                                (void*)(uintptr_t)500000, 15, 4096, CORE_PRO);
        UartDriver::putStringLine("Thread fixada no core 0 criada.");
    } else if (strEqual(argv[1], "core1")) {
        Scheduler::createThread("demo-core1", demoProcessingTask,
                                (void*)(uintptr_t)500000, 15, 4096, CORE_APP);
        UartDriver::putStringLine("Thread fixada no core 1 criada.");
    } else {
        UartDriver::putStringLine("run: alvo desconhecido");
    }
}

void Shell::cmdEcho(u32 argc, char* argv[]) {
    for (u32 i = 1; i < argc; i++) {
        UartDriver::putString(argv[i]);
        if (i != argc - 1) UartDriver::putChar(' ');
    }
    UartDriver::putString("\r\n");
}

void Shell::cmdUptime() {
    UartDriver::putString("Ticks desde o boot: ");
    UartDriver::putU32(Scheduler::currentTick());
    UartDriver::putStringLine("");
}
