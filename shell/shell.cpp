/**
 * @file shell.cpp
 * @brief Shell: leitura de linha, pipes, redirecionamento e comandos.
 * @author Érick Radmann
 */

#include "shell.h"
#include "vfs.h"
#include "uartDriver.h"
#include "scheduler.h"
#include "kernelHeap.h"
#include "gpioDriver.h"
#include "hwRegs.h"
#include "persist.h"
#include "sshServer.h"

#define MORLEY_VERSION "0.3"
#define BOARD_LED_PIN 2u
#define CTRL_C 0x03

/* ---------------------------------------------------------------- strings */

/**
 * @brief Compara dois textos.
 * @param a primeiro texto
 * @param b segundo texto
 * @return true se forem iguais
 * @author Érick Radmann
 */
static bool strEqual(const char* a, const char* b) {
    while (*a != '\0' && *a == *b) {
        a++; b++;
    }
    return *a == *b;
}

/**
 * @brief Tamanho de um texto.
 * @param s texto terminado em zero
 * @return caracteres, sem o zero final
 * @author Érick Radmann
 */
static u32 strLength(const char* s) {
    u32 n = 0;
    while (s[n] != '\0') n++;
    return n;
}

/**
 * @brief Procura um texto dentro de outro.
 * @param text bytes onde procurar
 * @param textLen tamanho de text
 * @param needle texto procurado
 * @return true se encontrou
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
 * @brief Interpreta um numero sem sinal.
 *
 * decimal ou 0x...; false se invalido ou maior que 32 bits
 * @param s texto terminado em zero
 * @param out recebe o numero
 * @return true se for valido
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

/* ------------------------------------------------------------------ saida */

/**
 * @brief Terminal em uso: o console da UART ou uma sessao SSH.
 * @author Érick Radmann
 */
struct Terminal {
    bool (*get)(char* c);
    void (*put)(char c);
    void (*flush)();
    bool (*isOpen)();
    bool crlf; /* '\n' vira "\r\n" */
};

/**
 * @brief A UART envia na hora: nada a fazer.
 * @author Érick Radmann
 */
static void uartFlush() {}

/**
 * @brief O console da UART nunca fecha.
 * @return sempre true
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
 * @brief Buffer que cresce conforme a saida.
 *
 * Saida dos comandos: UART, ou um buffer quando ha '>' ou '|'.
 * Usada so pela thread do shell. Erros vao sempre para o terminal (fail).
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
 * @brief Escreve um caractere na saida do comando.
 * @param c caractere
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
 * @brief Escreve um texto na saida do comando.
 * @param s texto terminado em zero
 * @author Érick Radmann
 */
static void out(const char* s) {
    while (*s != '\0') outChar(*s++);
}

/**
 * @brief Escreve um texto e uma quebra de linha.
 * @param s texto terminado em zero
 * @author Érick Radmann
 */
static void outLine(const char* s) {
    out(s);
    outChar('\n');
}

/**
 * @brief Escreve um numero em decimal.
 * @param value valor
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
 * @brief Escreve um numero em hexadecimal.
 * @param value valor
 * @param digits quantidade de digitos
 * @author Érick Radmann
 */
static void outHex(u32 value, u32 digits) {
    while (digits > 0) outChar("0123456789abcdef"[(value >> (4 * --digits)) & 0xF]);
}

/**
 * @brief Escreve um texto completado com espacos.
 * @param s texto terminado em zero
 * @param width largura minima
 * @author Érick Radmann
 */
static void outPadded(const char* s, u32 width) {
    out(s);
    for (u32 n = strLength(s); n < width; n++) outChar(' ');
}

/**
 * @brief Escreve uma linha "rotulo numero unidade".
 * @param label rotulo
 * @param value valor
 * @param unit unidade
 * @author Érick Radmann
 */
static void outField(const char* label, u32 value, const char* unit) {
    out(label);
    outU32(value);
    outLine(unit);
}

/**
 * @brief Mostra um erro no terminal, mesmo com a saida redirecionada.
 * @param cmd nome do comando, usado na mensagem de erro
 * @param message descricao do erro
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
}

/* --------------------------------------------------------------- arquivos */

static VfsNode* cwd = nullptr;
static VfsNode* homeDir = nullptr;

/* entrada vinda de um pipe */
static const u8* pipeData = nullptr;
static u32 pipeLength = 0;
static bool hasPipe = false;

/**
 * @brief Conteudo lido de um arquivo, dispositivo ou pipe.
 * @author Érick Radmann
 */
struct Text {
    const u8* data;
    u32 length;
    u8* owned; /* liberar depois de usar; nullptr se o dono e o arquivo/pipe */
};

/**
 * @brief Le o conteudo de um no.
 * @param cmd nome do comando, usado na mensagem de erro
 * @param node no do sistema de arquivos
 * @param text recebe o conteudo
 * @return false se falhou (o erro ja foi mostrado)
 * @author Érick Radmann
 */
static bool loadNode(const char* cmd, VfsNode* node, Text* text) {
    if (node == nullptr) {
        fail(cmd, "arquivo nao encontrado");
        return false;
    }
    if (node->type == VfsNodeType::Directory) {
        fail(cmd, "e um diretorio");
        return false;
    }
    if (node->type == VfsNodeType::File) {
        *text = { node->dataBuffer, node->dataSize, nullptr };
        return true;
    }
    if (node->readFn == nullptr) {
        fail(cmd, "dispositivo nao permite leitura");
        return false;
    }
    Capture local = {};
    Capture* previous = capture;
    capture = &local;
    node->readFn(node->deviceArg);
    capture = previous;
    if (local.outOfMemory) {
        kernelHeapFree(local.data);
        fail(cmd, "sem memoria");
        return false;
    }
    *text = { local.data, local.length, local.data };
    return true;
}

/**
 * @brief Le a entrada de um comando.
 *
 * argumento 'index' se existir; senao, a entrada do pipe
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @param index indice do argumento
 * @param text recebe o conteudo
 * @return false se falhou (o erro ja foi mostrado)
 * @author Érick Radmann
 */
static bool loadInput(u32 argc, char* argv[], u32 index, Text* text) {
    if (argc > index) return loadNode(argv[0], Vfs::resolvePath(cwd, argv[index]), text);
    if (hasPipe) {
        *text = { pipeData, pipeLength, nullptr };
        return true;
    }
    fail(argv[0], "falta o arquivo (veja 'help')");
    return false;
}

/**
 * @brief Divide um caminho em pai e nome.
 *
 * separa "a/b/c" em diretorio pai (a/b) e nome (c); avisa se for invalido
 * @param cmd nome do comando, usado na mensagem de erro
 * @param path caminho absoluto ou relativo
 * @param parent recebe o diretorio pai
 * @param name recebe o nome (MAX_FILENAME_LEN bytes)
 * @return false se for invalido (o erro ja foi mostrado)
 * @author Érick Radmann
 */
static bool splitPath(const char* cmd, const char* path, VfsNode** parent, char* name) {
    u32 end = strLength(path);
    while (end > 1 && path[end - 1] == '/') end--;
    u32 start = end;
    while (start > 0 && path[start - 1] != '/') start--;

    if (end - start >= MAX_FILENAME_LEN) {
        fail(cmd, "nome longo demais (maximo 63 caracteres)");
        return false;
    }
    for (u32 i = start; i < end; i++) name[i - start] = path[i];
    name[end - start] = '\0';
    if (!Vfs::isValidName(name)) {
        fail(cmd, "nome invalido");
        return false;
    }

    static char dirPath[SHELL_LINE_MAX];
    for (u32 i = 0; i < start; i++) dirPath[i] = path[i];
    dirPath[start] = '\0';
    *parent = Vfs::resolvePath(cwd, dirPath);
    if (*parent == nullptr || (*parent)->type != VfsNodeType::Directory) {
        fail(cmd, "diretorio nao encontrado");
        return false;
    }
    return true;
}

/**
 * @brief Cria um arquivo ou diretorio pelo caminho.
 * @param cmd nome do comando, usado na mensagem de erro
 * @param path caminho absoluto ou relativo
 * @param directory true para diretorio
 * @return no criado, ou nullptr (o erro ja foi mostrado)
 * @author Érick Radmann
 */
static VfsNode* createAt(const char* cmd, const char* path, bool directory) {
    VfsNode* parent;
    char name[MAX_FILENAME_LEN];
    if (!splitPath(cmd, path, &parent, name)) return nullptr;
    VfsNode* node = directory ? Vfs::createDirectory(parent, name) : Vfs::createFile(parent, name);
    if (node == nullptr) fail(cmd, "ja existe ou limite de arquivos atingido");
    return node;
}

/**
 * @brief Grava em um caminho, criando o arquivo se preciso.
 * @param cmd nome do comando, usado na mensagem de erro
 * @param path caminho absoluto ou relativo
 * @param data bytes de origem
 * @param length quantidade de bytes
 * @param append true adiciona ao final, false sobrescreve
 * @return false se falhou (o erro ja foi mostrado)
 * @author Érick Radmann
 */
static bool writePath(const char* cmd, const char* path, const u8* data, u32 length, bool append) {
    VfsNode* node = Vfs::resolvePath(cwd, path);
    if (node == nullptr) node = createAt(cmd, path, false);
    if (node == nullptr) return false;
    if (node->type == VfsNodeType::Directory) {
        fail(cmd, "e um diretorio");
        return false;
    }
    if (node->type == VfsNodeType::Device) {
        if (node->writeFn == nullptr || !node->writeFn(node->deviceArg, data, length)) {
            fail(cmd, "escrita recusada pelo dispositivo");
            return false;
        }
        return true;
    }
    if (Vfs::writeFile(node, data, length, append) < 0) {
        fail(cmd, "sem memoria, nada foi gravado");
        return false;
    }
    return true;
}

/**
 * @brief Escreve o caminho absoluto de um no.
 * @param node no do sistema de arquivos
 * @author Érick Radmann
 */
static void outPath(VfsNode* node) {
    char path[MAX_PATH_LEN];
    Vfs::buildFullPath(node, path, MAX_PATH_LEN);
    out(path);
}

/* ---------------------------------------------- arquivos virtuais (/proc) */

/**
 * @brief Conteudo de /proc/uptime.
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
 * @brief Conteudo de /proc/meminfo.
 * @author Érick Radmann
 */
static void readMeminfo(u32) {
    outField("Heap livre:  ", kernelHeapFreeBytes(), " bytes");
    outField("Heap em uso: ", kernelHeapUsedBytes(), " bytes");
}

/**
 * @brief Conteudo de /proc/cpuinfo.
 * @author Érick Radmann
 */
static void readCpuinfo(u32) {
    outLine("Modelo:  ESP32 (Xtensa LX6)");
    outField("Nucleos: ", NUM_CORES, "");
    outField("Clock:   ", XTAL_FREQ_HZ / 1000000u, " MHz");
}

/**
 * @brief Conteudo de /proc/version.
 * @author Érick Radmann
 */
static void readVersion(u32) {
    outLine("Morley " MORLEY_VERSION " esp32 xtensa-lx6 (" __DATE__ ")");
}

/**
 * @brief Conteudo de /proc/tasks.
 * @author Érick Radmann
 */
static void readTasks(u32) {
    static const char* const stateNames[] = { "-", "READY", "RUNNING", "BLOCKED", "SLEEPING", "ZOMBIE" };
    static Thread t;
    outLine("ID    NOME        ESTADO    PRIO  CORE  CPU(ms)");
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
 * @brief Leitura de /dev/null (vazia).
 * @author Érick Radmann
 */
static void readNull(u32) {}

/**
 * @brief Escrita em /dev/null (descartada).
 * @return sempre true
 * @author Érick Radmann
 */
static bool writeNull(u32, const u8*, u32) {
    return true;
}

/**
 * @brief Conteudo de /dev/random.
 *
 * RNG de hardware. Com o radio desligado a entropia e baixa: nao usar em criptografia
 * @author Érick Radmann
 */
static void readRandom(u32) {
    outU32(readReg32(0x3FF75144));
    outChar('\n');
}

/**
 * @brief Conteudo de /dev/gpioN.
 * @param pin numero do GPIO
 * @author Érick Radmann
 */
static void readGpio(u32 pin) {
    outLine(GpioDriver::read(pin) ? "1" : "0");
}

/**
 * @brief Escrita em /dev/gpioN: '0' ou '1'.
 * @param pin numero do GPIO
 * @param data bytes de origem
 * @param length quantidade de bytes
 * @return false se o valor ou o pino for invalido
 * @author Érick Radmann
 */
static bool writeGpio(u32 pin, const u8* data, u32 length) {
    if (!GpioDriver::isOutputCapable(pin) || length == 0 || (data[0] != '0' && data[0] != '1')) return false;
    GpioDriver::write(pin, data[0] == '1');
    return true;
}

/* --------------------------------------------------------------- comandos */

/**
 * @brief Funcao que executa um comando.
 * @author Érick Radmann
 */
typedef void (*CommandFn)(u32 argc, char* argv[]);
/**
 * @brief Entrada da tabela de comandos.
 * @author Érick Radmann
 */
struct Command {
    const char* name;
    CommandFn run;
    u32 minArgs; /* sem contar o nome */
    const char* usage;
    const char* description;
};
extern const Command commands[];
extern const u32 commandCount;

/**
 * @brief Comando help.
 * @author Érick Radmann
 */
static void cmdHelp(u32, char*[]) {
    for (u32 i = 0; i < commandCount; i++) {
        out("  ");
        outPadded(commands[i].usage, 40);
        outLine(commands[i].description);
    }
    outLine("Use '>' e '>>' para gravar em arquivo, '|' para encadear e aspas para manter espacos.");
}

/**
 * @brief Conteudo de /bin/comando.
 * @param index posicao na tabela de comandos
 * @author Érick Radmann
 */
static void readBin(u32 index) {
    out("uso: ");
    outLine(commands[index].usage);
    outLine(commands[index].description);
}

/**
 * @brief Comando ls.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdLs(u32 argc, char* argv[]) {
    VfsNode* target = argc > 1 ? Vfs::resolvePath(cwd, argv[1]) : cwd;
    if (target == nullptr) return fail("ls", "caminho nao encontrado");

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
 * @brief Comando tree.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdTree(u32 argc, char* argv[]) {
    VfsNode* root = argc > 1 ? Vfs::resolvePath(cwd, argv[1]) : cwd;
    if (root == nullptr) return fail("tree", "caminho nao encontrado");
    u32 depth = 0;
    for (VfsNode* n = root; n != nullptr; n = Vfs::nextInTree(n, root, &depth)) {
        for (u32 i = 0; i < depth; i++) out("  ");
        out(n->name);
        outLine(n->type == VfsNodeType::Directory && n->parent != nullptr ? "/" : "");
    }
}

/**
 * @brief Comando find.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdFind(u32 argc, char* argv[]) {
    VfsNode* root = Vfs::resolvePath(cwd, argv[1]);
    if (root == nullptr) return fail("find", "caminho nao encontrado");
    u32 depth = 0;
    for (VfsNode* n = root; n != nullptr; n = Vfs::nextInTree(n, root, &depth)) {
        if (argc > 2 && !contains((const u8*)n->name, strLength(n->name), argv[2])) continue;
        outPath(n);
        outChar('\n');
    }
}

/**
 * @brief Comando cd.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdCd(u32 argc, char* argv[]) {
    VfsNode* target = argc > 1 && !strEqual(argv[1], "~") ? Vfs::resolvePath(cwd, argv[1]) : homeDir;
    if (target == nullptr) return fail("cd", "caminho nao encontrado");
    if (target->type != VfsNodeType::Directory) return fail("cd", "nao e um diretorio");
    cwd = target;
}

/**
 * @brief Comando pwd.
 * @author Érick Radmann
 */
static void cmdPwd(u32, char*[]) {
    outPath(cwd);
    outChar('\n');
}

/**
 * @brief Comando mkdir.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdMkdir(u32 argc, char* argv[]) {
    for (u32 i = 1; i < argc; i++) createAt("mkdir", argv[i], true);
}

/**
 * @brief Comando touch.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdTouch(u32 argc, char* argv[]) {
    for (u32 i = 1; i < argc; i++) {
        if (Vfs::resolvePath(cwd, argv[i]) == nullptr) createAt("touch", argv[i], false);
    }
}

/**
 * @brief Comando rm.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdRm(u32 argc, char* argv[]) {
    bool recursive = strEqual(argv[1], "-r");
    if (recursive && argc < 3) return fail("rm", "falta o nome");
    for (u32 i = recursive ? 2 : 1; i < argc; i++) {
        VfsNode* node = Vfs::resolvePath(cwd, argv[i]);
        if (node == nullptr) {
            fail("rm", "nao encontrado");
        } else if (node->builtin) {
            fail("rm", "faz parte do sistema, nao pode ser removido");
        } else if (Vfs::isInside(cwd, node)) {
            fail("rm", "voce esta dentro deste diretorio");
        } else if (node->firstChild != nullptr && !recursive) {
            fail("rm", "diretorio nao vazio (use rm -r)");
        } else {
            /* apaga sempre a folha mais funda, ate chegar em 'node' */
            for (bool done = false; !done;) {
                VfsNode* leaf = node;
                while (leaf->firstChild != nullptr) leaf = leaf->firstChild;
                done = (leaf == node);
                if (!Vfs::removeNode(leaf)) return fail("rm", "falha ao remover");
            }
        }
    }
}

/**
 * @brief Comando rmdir.
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdRmdir(u32, char* argv[]) {
    VfsNode* node = Vfs::resolvePath(cwd, argv[1]);
    if (node == nullptr || node->type != VfsNodeType::Directory) return fail("rmdir", "diretorio nao encontrado");
    if (Vfs::isInside(cwd, node)) return fail("rmdir", "voce esta dentro deste diretorio");
    if (!Vfs::removeNode(node)) fail("rmdir", "nao esta vazio ou faz parte do sistema");
}

/**
 * @brief Comando cp.
 * @param argv argumentos do comando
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
            fail("cp", "nao foi possivel criar o destino");
            ok = false;
        }
    }
    if (ok && target == source) {
        fail("cp", "origem e destino sao o mesmo arquivo");
    } else if (ok && target != nullptr && target->type == VfsNodeType::File) {
        if (Vfs::writeFile(target, text.data, text.length, false) < 0) fail("cp", "sem memoria, nada foi gravado");
    } else if (ok) {
        writePath("cp", argv[2], text.data, text.length, false);
    }
    kernelHeapFree(text.owned);
}

/**
 * @brief Comando mv.
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdMv(u32, char* argv[]) {
    VfsNode* node = Vfs::resolvePath(cwd, argv[1]);
    if (node == nullptr) return fail("mv", "nao encontrado");
    if (node->builtin) return fail("mv", "faz parte do sistema, nao pode ser movido");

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
    /* como no Unix, arquivo substitui arquivo */
    if (target != nullptr && (target->type != VfsNodeType::File || node->type != VfsNodeType::File)) {
        return fail("mv", "destino ja existe");
    }
    if (target != nullptr) Vfs::removeNode(target);
    if (!Vfs::moveNode(node, parent, name)) fail("mv", "destino invalido");
}

/**
 * @brief Escreve bytes, garantindo uma quebra de linha no fim.
 * @param data bytes de origem
 * @param length quantidade de bytes
 * @author Érick Radmann
 */
static void outText(const u8* data, u32 length) {
    for (u32 i = 0; i < length; i++) outChar((char)data[i]);
    if (length > 0 && data[length - 1] != '\n') outChar('\n');
}

/**
 * @brief Comando cat.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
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
 * @brief Comando head.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdHead(u32 argc, char* argv[]) {
    u32 lines = 10;
    u32 fileArg = 1;
    if (argc > 1 && strEqual(argv[1], "-n")) {
        if (argc < 3 || !parseU32(argv[2], &lines)) return fail("head", "numero de linhas invalido");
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
 * @brief Comando wc.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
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
    out(" linhas, ");
    outU32(words);
    outField(" palavras, ", text.length, " bytes");
    kernelHeapFree(text.owned);
}

/**
 * @brief Comando grep.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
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
 * @brief Comando hexdump.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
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
 * @brief Comando stat.
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdStat(u32, char* argv[]) {
    VfsNode* node = Vfs::resolvePath(cwd, argv[1]);
    if (node == nullptr) return fail("stat", "nao encontrado");
    out("Caminho: ");
    outPath(node);
    out("\nTipo:    ");
    outLine(node->type == VfsNodeType::Directory ? "diretorio" : node->type == VfsNodeType::Device ? "dispositivo" : "arquivo");
    outField("Tamanho: ", node->dataSize, " bytes");
}

/**
 * @brief Junta os argumentos com espacos e grava no arquivo argv[1].
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @param append true adiciona ao final, false sobrescreve
 * @author Érick Radmann
 */
static void writeWords(u32 argc, char* argv[], bool append) {
    static u8 buffer[SHELL_LINE_MAX]; /* a linha inteira sempre cabe */
    u32 length = 0;
    for (u32 i = 2; i < argc; i++) {
        for (const char* s = argv[i]; *s != '\0'; s++) buffer[length++] = (u8)*s;
        if (i + 1 < argc) buffer[length++] = ' ';
    }
    writePath(argv[0], argv[1], buffer, length, append);
}

/**
 * @brief Comando write.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdWrite(u32 argc, char* argv[]) {
    writeWords(argc, argv, false);
}

/**
 * @brief Comando append.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdAppend(u32 argc, char* argv[]) {
    writeWords(argc, argv, true);
}

/**
 * @brief Comando echo.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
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
 * @brief Comando df.
 * @author Érick Radmann
 */
static void cmdDf(u32, char*[]) {
    outField("Arquivos e diretorios: ", Vfs::usedNodes(), " de 256");
    readMeminfo(0);
    outLine("Use 'sync' para gravar na flash; sem isso, some no reset.");
}

/**
 * @brief Comando ps.
 * @author Érick Radmann
 */
static void cmdPs(u32, char*[]) { readTasks(0); }
/**
 * @brief Comandos free e meminfo.
 * @author Érick Radmann
 */
static void cmdFree(u32, char*[]) { readMeminfo(0); }
/**
 * @brief Comando uptime.
 * @author Érick Radmann
 */
static void cmdUptime(u32, char*[]) { readUptime(0); }
/**
 * @brief Comando uname.
 * @author Érick Radmann
 */
static void cmdUname(u32, char*[]) { readVersion(0); }
/**
 * @brief Comando random.
 * @author Érick Radmann
 */
static void cmdRandom(u32, char*[]) { readRandom(0); }
/**
 * @brief Comando whoami.
 * @author Érick Radmann
 */
static void cmdWhoami(u32, char*[]) { outLine("root"); }
/**
 * @brief Comando clear.
 * @author Érick Radmann
 */
static void cmdClear(u32, char*[]) { out("\x1b[2J\x1b[H"); }

/**
 * @brief Comando hostname.
 * @author Érick Radmann
 */
static void cmdHostname(u32, char*[]) {
    char* args[] = { (char*)"hostname", (char*)"/etc/hostname" };
    cmdCat(2, args);
}

/**
 * @brief Mostra o erro de uma operacao com threads.
 * @param cmd nome do comando, usado na mensagem de erro
 * @param result resultado do scheduler
 * @author Érick Radmann
 */
static void reportResult(const char* cmd, Scheduler::Result result) {
    if (result == Scheduler::Result::NotFound) fail(cmd, "tarefa nao encontrada");
    if (result == Scheduler::Result::Critical) fail(cmd, "tarefa do sistema, nao pode ser alterada");
}

/**
 * @brief Comando kill.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdKill(u32 argc, char* argv[]) {
    for (u32 i = 1; i < argc; i++) {
        u32 id;
        if (!parseU32(argv[i], &id)) fail("kill", "id invalido");
        else reportResult("kill", Scheduler::killThread(id));
    }
}

/**
 * @brief Comando renice.
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdRenice(u32, char* argv[]) {
    u32 id, priority;
    if (!parseU32(argv[1], &id) || !parseU32(argv[2], &priority) || priority > SCHEDULER_MAX_PRIORITY) {
        return fail("renice", "uso: renice <id> <prioridade 0-31>");
    }
    reportResult("renice", Scheduler::setPriority(id, priority));
}

/**
 * @brief Comando sleep.
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdSleep(u32, char* argv[]) {
    u32 seconds;
    if (!parseU32(argv[1], &seconds) || seconds > 86400) return fail("sleep", "segundos invalidos (0-86400)");
    u32 start = Scheduler::currentTick();
    while (Scheduler::currentTick() - start < seconds * KERNEL_TICK_HZ) {
        char c;
        if ((terminal.get(&c) && c == CTRL_C) || !terminal.isOpen()) return outLine("^C");
        Scheduler::sleepTicks(5);
    }
}

/**
 * @brief Tarefa de exemplo: soma uma sequencia.
 *
 * conta ate N gerando carga de CPU, para demonstrar o multithreading
 * @param arg quantidade de iteracoes
 * @author Érick Radmann
 */
static void demoProcessingTask(void* arg) {
    u32 iterations = (u32)(uintptr_t)arg;
    volatile u32 accumulator = 0;
    for (u32 i = 0; i < iterations; i++) {
        accumulator = accumulator + i;
    }
    UartDriver::putString("[thread] processamento concluido, resultado=");
    UartDriver::putU32(accumulator);
    UartDriver::putString("\r\n");
}

/**
 * @brief Tarefa de exemplo: ocupa a CPU ate levar kill.
 * @author Érick Radmann
 */
static void spinTask(void*) {
    for (volatile u32 i = 0;; i = i + 1) {
    }
}

/**
 * @brief Tarefa que pisca um pino.
 *
 * arg = pino | periodo em ms << 8
 * @param arg pino e periodo compactados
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
 * @brief Cria uma tarefa em segundo plano e mostra o id.
 * @param name nome mostrado no ps
 * @param entry funcao de entrada
 * @param arg argumento
 * @param core nucleo ou SCHEDULER_ANY_CORE
 * @author Érick Radmann
 */
static void startTask(const char* name, ThreadEntryFunc entry, u32 arg, u32 core) {
    s32 id = Scheduler::createThread(name, entry, (void*)(uintptr_t)arg, 10, 2048, core);
    if (id < 0) return fail("run", "sem memoria ou sem vagas para tarefas");
    outField("Tarefa criada, id=", (u32)id, "");
}

/**
 * @brief Interpreta e valida um pino.
 * @param cmd nome do comando, usado na mensagem de erro
 * @param text texto a interpretar
 * @param output true exige pino com saida
 * @param pin recebe o pino
 * @return false se for invalido (o erro ja foi mostrado)
 * @author Érick Radmann
 */
static bool parsePin(const char* cmd, const char* text, bool output, u32* pin) {
    if (!parseU32(text, pin) || !GpioDriver::isUsable(*pin)) {
        fail(cmd, "pino invalido ou reservado (flash: 6-11, UART: 1 e 3)");
        return false;
    }
    if (output && !GpioDriver::isOutputCapable(*pin)) {
        fail(cmd, "pinos 34-39 sao so entrada");
        return false;
    }
    return true;
}

/**
 * @brief Comando blink.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdBlink(u32 argc, char* argv[]) {
    u32 pin = BOARD_LED_PIN, period = 500;
    if (argc > 1 && !parsePin("blink", argv[1], true, &pin)) return;
    if (argc > 2 && (!parseU32(argv[2], &period) || period == 0 || period > 60000)) {
        return fail("blink", "periodo invalido (1-60000 ms)");
    }
    startTask("blink", blinkTask, pin | period << 8, SCHEDULER_ANY_CORE);
}

/**
 * @brief Comando run.
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdRun(u32, char* argv[]) {
    if (strEqual(argv[1], "processamento")) startTask("demo-proc", demoProcessingTask, 2000000, SCHEDULER_ANY_CORE);
    else if (strEqual(argv[1], "core0")) startTask("demo-core0", demoProcessingTask, 500000, CORE_PRO);
    else if (strEqual(argv[1], "core1")) startTask("demo-core1", demoProcessingTask, 500000, CORE_APP);
    else if (strEqual(argv[1], "spin")) startTask("spin", spinTask, 0, SCHEDULER_ANY_CORE);
    else fail("run", "alvo desconhecido");
}

/**
 * @brief Comando gpio.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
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
        if (!GpioDriver::isPullCapable(pin)) return fail("gpio", "pull-up/down so nos pinos 5, 16-19 e 21-23");
        return GpioDriver::setInput(pin, action[0] == 'u' ? GpioDriver::Pull::Up : GpioDriver::Pull::Down);
    }
    if (!parsePin("gpio", argv[1], true, &pin)) return;
    if (strEqual(action, "1")) return GpioDriver::write(pin, true);
    if (strEqual(action, "0")) return GpioDriver::write(pin, false);
    if (strEqual(action, "toggle")) return GpioDriver::write(pin, !GpioDriver::read(pin));
    fail("gpio", "acao invalida (in, up, down, 0, 1, toggle)");
}

/**
 * @brief Testa se um endereco pode ser acessado.
 *
 * fora destas faixas o acesso trava a CPU
 * @param address endereco
 * @return true se puder
 * @author Érick Radmann
 */
static bool isMapped(u32 address) {
    return (address & 3) == 0 &&
           ((address >= 0x3FF00000 && address < 0x3FF80000) ||  /* perifericos */
            (address >= 0x3FFAE000 && address < 0x40000000) ||  /* DRAM */
            (address >= 0x40080000 && address < 0x400A0000));   /* IRAM */
}

/**
 * @brief Interpreta e valida um endereco.
 * @param cmd nome do comando, usado na mensagem de erro
 * @param text texto a interpretar
 * @param address recebe o endereco
 * @return false se for invalido (o erro ja foi mostrado)
 * @author Érick Radmann
 */
static bool parseAddress(const char* cmd, const char* text, u32* address) {
    if (parseU32(text, address) && isMapped(*address)) return true;
    fail(cmd, "endereco invalido ou nao alinhado em 4");
    return false;
}

/**
 * @brief Comando peek.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdPeek(u32 argc, char* argv[]) {
    u32 address, count = 1;
    if (!parseAddress("peek", argv[1], &address)) return;
    if (argc > 2 && (!parseU32(argv[2], &count) || count > 64)) return fail("peek", "quantidade invalida (ate 64)");
    /* a faixa inteira precisa ser valida, nao so o inicio */
    if (count == 0 || !isMapped(address + 4 * (count - 1))) return fail("peek", "faixa invalida");
    for (u32 i = 0; i < count; i++) {
        outHex(address + 4 * i, 8);
        out(": ");
        outHex(readReg32(address + 4 * i), 8);
        outChar('\n');
    }
}

/**
 * @brief Comando poke.
 * @param argv argumentos do comando
 * @author Érick Radmann
 */
static void cmdPoke(u32, char* argv[]) {
    u32 address, value;
    if (!parseAddress("poke", argv[1], &address)) return;
    if (!parseU32(argv[2], &value)) return fail("poke", "valor invalido");
    writeReg32(address, value);
}

/**
 * @brief Grava os arquivos na flash.
 * @param cmd nome do comando, usado na mensagem de erro
 * @return false se falhou (o erro ja foi mostrado)
 * @author Érick Radmann
 */
static bool saveFiles(const char* cmd) {
    Persist::Result result = Persist::save();
    if (result == Persist::Result::NoFlash) fail(cmd, "a flash nao respondeu");
    if (result == Persist::Result::TooBig) fail(cmd, "arquivos demais para a area da flash (128 KB)");
    if (result == Persist::Result::WriteError) fail(cmd, "erro ao gravar; a copia anterior continua valida");
    return result == Persist::Result::Ok;
}

/**
 * @brief Comando sync.
 * @author Érick Radmann
 */
static void cmdSync(u32, char*[]) {
    saveFiles("sync");
}

/**
 * @brief Comando exit: encerra a sessao SSH.
 * @author Érick Radmann
 */
static void cmdExit(u32, char*[]) {
    if (terminal.get == SshServer::tryGetChar) exitRequested = true;
    else fail("exit", "o console nao pode ser encerrado");
}

/**
 * @brief Comando sshd: atende uma conexao SSH pela UART.
 * @author Érick Radmann
 */
static void cmdSshd(u32, char*[]) {
    if (terminal.get == SshServer::tryGetChar) fail("sshd", "ja esta em uma sessao SSH");
    else sshRequested = true; /* atendido por runLoop, fora do comando atual */
}

/**
 * @brief Comando reboot.
 * @author Érick Radmann
 */
static void cmdReboot(u32, char*[]) {
    if (!saveFiles("reboot")) return;
    outLine("Reiniciando...");
    terminal.flush();
    Scheduler::sleepTicks(20); /* deixa a UART terminar de enviar */
    setRegBits(RTC_CNTL_OPTIONS0_REG, RTC_CNTL_SW_SYS_RST_BIT);
    for (;;) {
    }
}

/**
 * @brief Comando panic: executa uma instrucao ilegal.
 * @author Érick Radmann
 */
static void cmdPanic(u32, char*[]) {
    __asm__ volatile("ill");
}

static void cmdHistory(u32, char*[]);

const Command commands[] = {
    { "help",     cmdHelp,     0, "help",                         "mostra esta lista" },
    { "ls",       cmdLs,       0, "ls [caminho]",                 "lista um diretorio" },
    { "tree",     cmdTree,     0, "tree [dir]",                   "mostra a arvore de diretorios" },
    { "find",     cmdFind,     1, "find <dir> [texto]",           "procura por parte do nome" },
    { "cd",       cmdCd,       0, "cd [dir]",                     "muda de diretorio (sem dir: /home)" },
    { "pwd",      cmdPwd,      0, "pwd",                          "mostra o diretorio atual" },
    { "mkdir",    cmdMkdir,    1, "mkdir <dir...>",               "cria diretorios" },
    { "rmdir",    cmdRmdir,    1, "rmdir <dir>",                  "remove diretorio vazio" },
    { "touch",    cmdTouch,    1, "touch <arquivo...>",           "cria arquivos vazios" },
    { "rm",       cmdRm,       1, "rm [-r] <nome...>",            "remove (-r: com o conteudo)" },
    { "cp",       cmdCp,       2, "cp <arquivo> <destino>",       "copia arquivo" },
    { "mv",       cmdMv,       2, "mv <origem> <destino>",        "move ou renomeia" },
    { "cat",      cmdCat,      0, "cat <arquivo...>",             "mostra o conteudo" },
    { "head",     cmdHead,     0, "head [-n N] <arquivo>",        "mostra as primeiras linhas" },
    { "grep",     cmdGrep,     1, "grep <texto> <arquivo>",       "mostra linhas que contem o texto" },
    { "wc",       cmdWc,       0, "wc <arquivo>",                 "conta linhas, palavras e bytes" },
    { "hexdump",  cmdHexdump,  0, "hexdump <arquivo>",            "mostra os bytes em hexadecimal" },
    { "stat",     cmdStat,     1, "stat <caminho>",               "tipo e tamanho" },
    { "write",    cmdWrite,    2, "write <arquivo> <texto>",      "grava texto (sobrescreve)" },
    { "append",   cmdAppend,   2, "append <arquivo> <texto>",     "adiciona texto ao final" },
    { "echo",     cmdEcho,     0, "echo <texto>",                 "mostra o texto" },
    { "df",       cmdDf,       0, "df",                           "uso do sistema de arquivos" },
    { "ps",       cmdPs,       0, "ps",                           "lista as tarefas" },
    { "kill",     cmdKill,     1, "kill <id...>",                 "encerra tarefas" },
    { "renice",   cmdRenice,   2, "renice <id> <0-31>",           "muda a prioridade" },
    { "run",      cmdRun,      1, "run <processamento|core0|core1|spin>", "inicia tarefa de exemplo" },
    { "sleep",    cmdSleep,    1, "sleep <segundos>",             "espera (Ctrl+C cancela)" },
    { "gpio",     cmdGpio,     0, "gpio [pino] [in|up|down|0|1|toggle]", "le ou controla pinos" },
    { "blink",    cmdBlink,    0, "blink [pino] [ms]",            "pisca um pino em segundo plano" },
    { "peek",     cmdPeek,     1, "peek <endereco> [palavras]",   "le registradores ou memoria" },
    { "poke",     cmdPoke,     2, "poke <endereco> <valor>",      "escreve em registrador ou memoria" },
    { "random",   cmdRandom,   0, "random",                       "numero aleatorio do hardware" },
    { "free",     cmdFree,     0, "free",                         "uso de memoria" },
    { "meminfo",  cmdFree,     0, "meminfo",                      "igual a free" },
    { "uptime",   cmdUptime,   0, "uptime",                       "tempo desde o boot" },
    { "uname",    cmdUname,    0, "uname",                        "versao do sistema" },
    { "hostname", cmdHostname, 0, "hostname",                     "nome da maquina" },
    { "whoami",   cmdWhoami,   0, "whoami",                       "usuario atual" },
    { "history",  cmdHistory,  0, "history",                      "ultimos comandos" },
    { "clear",    cmdClear,    0, "clear",                        "limpa a tela" },
    { "sync",     cmdSync,     0, "sync",                         "grava os arquivos na flash" },
    { "sshd",     cmdSshd,     0, "sshd",                         "atende uma conexao SSH (use tools/morley-ssh.py)" },
    { "exit",     cmdExit,     0, "exit",                         "encerra a sessao SSH" },
    { "reboot",   cmdReboot,   0, "reboot",                       "grava os arquivos e reinicia a placa" },
    { "panic",    cmdPanic,    0, "panic",                        "trava o kernel de proposito (teste)" },
};
const u32 commandCount = sizeof(commands) / sizeof(commands[0]);

/* ------------------------------------------------------- linha de comando */

static char lineBuffer[SHELL_LINE_MAX];
static char historyLines[SHELL_HISTORY_MAX][SHELL_LINE_MAX];
static u32 historyCount = 0; /* total ja digitado; o buffer e circular */

/**
 * @brief Comando history.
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

/* operadores sao reconhecidos pelo ponteiro, entao "|" entre aspas e texto comum */
static char opPipe[] = "|";
static char opWrite[] = ">";
static char opAppend[] = ">>";

/**
 * @brief Separa uma linha em argumentos e operadores.
 *
 * false se faltar fechar aspas
 * @param line linha digitada
 * @param argv recebe os argumentos
 * @param argc recebe a quantidade
 * @return false se faltar fechar aspas
 * @author Érick Radmann
 */
static bool tokenize(const char* line, char* argv[], u32* argc) {
    static char words[SHELL_LINE_MAX * 2]; /* pior caso: cada caractere com seu '\0' */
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
 * @brief Procura e executa um comando.
 * @param argc quantidade de argumentos, contando o nome do comando
 * @param argv argumentos do comando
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
            fail("uso", commands[i].usage);
        } else {
            commands[i].run(argc, argv);
        }
        return;
    }
    fail(name, "comando desconhecido (digite 'help')");
}

/**
 * @brief Executa uma linha, com pipes e redirecionamento.
 * @param line linha digitada
 * @author Érick Radmann
 */
static void processLine(const char* line) {
    static char* argv[SHELL_LINE_MAX + 1]; /* "|||..." gera um token por caractere */
    u32 argc;
    if (!tokenize(line, argv, &argc)) return fail("shell", "faltou fechar aspas");

    Capture input = {};
    hasPipe = false;
    for (u32 start = 0; start < argc;) {
        u32 end = start;
        while (end < argc && argv[end] != opPipe) end++;
        bool piped = end < argc;

        /* retira "> arquivo" dos argumentos */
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
            fail("shell", "erro de sintaxe perto de '|' ou '>'");
            break;
        }

        Capture output = {};
        if (piped || target != nullptr) capture = &output;
        runCommand(count, argv + start);
        capture = nullptr;

        kernelHeapFree(input.data);
        input = output;
        if (output.outOfMemory) {
            fail("shell", "sem memoria para a saida, nada foi gravado");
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
 * @brief Mostra o prompt.
 * @author Érick Radmann
 */
static void printPrompt() {
    outPath(cwd);
    out(" $ ");
}

/**
 * @brief Troca a linha em edicao na tela e no buffer.
 * @param oldLength tamanho da linha atual
 * @param text nova linha
 * @return tamanho da nova linha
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
 * @brief Executa uma sessao SSH ja autenticada.
 * @param command comando a executar, ou nullptr para o modo interativo
 * @param hasTerminal true se o cliente pediu um terminal
 * @return 0, ou 1 se o comando falhou
 * @author Érick Radmann
 */
static u32 sshSession(const char* command, bool hasTerminal) {
    VfsNode* consoleDirectory = cwd;
    terminal = { SshServer::tryGetChar, SshServer::putChar, SshServer::flush, SshServer::isOpen, hasTerminal };
    cwd = homeDir;
    commandFailed = false;
    exitRequested = false;
    if (command != nullptr) {
        processLine(command);
    } else {
        interact();
        commandFailed = false;
    }
    terminal.flush();
    terminal = uartTerminal;
    exitRequested = false;
    /* a sessao pode ter removido o diretorio em que o console estava */
    bool exists = false;
    u32 depth = 0;
    for (VfsNode* n = Vfs::getRoot(); n != nullptr; n = Vfs::nextInTree(n, Vfs::getRoot(), &depth)) {
        if (n == consoleDirectory && n->type == VfsNodeType::Directory) exists = true;
    }
    cwd = exists ? consoleDirectory : homeDir;
    return commandFailed ? 1 : 0;
}

/**
 * @brief Entrega a UART ao servidor SSH ate a conexao terminar.
 * @author Érick Radmann
 */
static void serveSsh() {
    sshRequested = false;
    const char* problem = SshServer::serve(sshSession);
    if (problem != nullptr) fail("sshd", problem);
}

/**
 * @brief Le e executa linhas ate a sessao terminar (o console nunca termina).
 * @author Érick Radmann
 */
static void interact() {
    outChar('\n');
    char* motd[] = { (char*)"cat", (char*)"/etc/motd" };
    cmdCat(2, motd);
    printPrompt();

    u32 length = 0;
    u32 historyPosition = 0;
    u32 escapeState = 0; /* setas chegam como ESC [ A */
    char previous = '\0';

    while (terminal.isOpen() && !exitRequested) {
        char c;
        if (!terminal.get(&c)) {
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
            /* segunda metade de um "\r\n" */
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
        } else if (c == 0x7F || c == 0x08) {
            if (length > 0) {
                length--;
                out("\b \b");
            }
        } else if ((u8)c >= ' ' && length < SHELL_LINE_MAX - 1) {
            lineBuffer[length++] = c;
            outChar(c);
        } else {
            outChar('\a'); /* linha cheia ou tecla sem funcao */
        }
    }
}

void Shell::runLoop(void*) {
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
    Vfs::createDevice(dev, "led", readGpio, writeGpio, BOARD_LED_PIN);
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
    static const char motd[] = "hello from morley!\nDigite 'help' para ver os comandos.\n";
    writePath("init", "/etc/hostname", (const u8*)hostname, sizeof(hostname) - 1, false);
    writePath("init", "/etc/motd", (const u8*)motd, sizeof(motd) - 1, false);
    Vfs::createDirectory(Vfs::resolvePath(root, "/etc"), "ssh")->builtin = true;
    if (Persist::load()) UartDriver::putStringLine("Arquivos restaurados da flash");
}
