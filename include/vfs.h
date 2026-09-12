#pragma once

#include "kernelTypes.h"
#include "spinlock.h"

enum class VfsNodeType : u32 {
    File = 0,
    Directory = 1
};

struct VfsNode {
    char name[MAX_FILENAME_LEN];
    VfsNodeType type;
    VfsNode* parent;
    VfsNode* firstChild;   /* se Directory: primeiro filho da lista ligada */
    VfsNode* nextSibling;  /* proximo irmao na lista ligada do diretorio pai */

    /* dados de arquivo (apenas se type == File) */
    u8* dataBuffer;
    u32 dataSize;
    u32 dataCapacity;
};

class Vfs {
public:
    static void init();

    static VfsNode* getRoot();

    /* resolve um caminho absoluto ou relativo ao 'cwd' informado.
       retorna nullptr se nao encontrado */
    static VfsNode* resolvePath(VfsNode* cwd, const char* path);

    static VfsNode* createFile(VfsNode* parentDir, const char* name);
    static VfsNode* createDirectory(VfsNode* parentDir, const char* name);
    static bool removeNode(VfsNode* parentDir, const char* name);

    /* leitura/escrita simples, todo o conteudo de uma vez (arquivos
       pequenos - adequado para um kernel didatico rodando em SRAM) */
    static s32 writeFile(VfsNode* file, const u8* data, u32 length, bool append);
    static s32 readFile(VfsNode* file, u8* outBuffer, u32 maxLength);

    static void buildFullPath(VfsNode* node, char* outBuffer, u32 bufferSize);

private:
    static VfsNode* findChildByName(VfsNode* dir, const char* name);
    static VfsNode* allocNode();

    static VfsNode nodePool[MAX_DIR_ENTRIES * 4];
    static u32 nodePoolUsed;
    static VfsNode* rootNode;
    static Spinlock vfsLock;
};
