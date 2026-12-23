/**
 * @file vfs.h
 * @brief Sistema de arquivos em memoria.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"
#include "spinlock.h"

/**
 * @brief Tipos de no.
 * @author Érick Radmann
 */
enum class VfsNodeType : u32 {
    File = 0,
    Directory = 1,
    Device = 2      /* conteudo gerado/consumido por funcoes (/dev, /proc, /bin) */
};

/**
 * @brief Arquivo, diretorio ou dispositivo.
 * @author Érick Radmann
 */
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

    /* apenas Device; nullptr = operacao nao suportada */
    void (*readFn)(u32 arg);
    bool (*writeFn)(u32 arg, const u8* data, u32 length);
    u32 deviceArg;

    bool builtin;          /* criado no boot: nao pode ser removido nem movido */
};

/**
 * @brief Arvore de arquivos mantida na RAM.
 * @author Érick Radmann
 */
class Vfs {
public:
    /**
     * @brief Cria o diretorio raiz.
     * @author Érick Radmann
     */
    static void init();

    /**
     * @brief Diretorio raiz.
     * @return no de "/"
     * @author Érick Radmann
     */
    static VfsNode* getRoot();

    /**
     * @brief Procura um caminho.
     *
     * resolve um caminho absoluto ou relativo ao 'cwd' informado.
     * retorna nullptr se nao encontrado
     * @param cwd diretorio atual
     * @param path caminho absoluto ou relativo
     * @return no encontrado, ou nullptr
     * @author Érick Radmann
     */
    static VfsNode* resolvePath(VfsNode* cwd, const char* path);

    /**
     * @brief Cria um arquivo vazio.
     * @param parentDir diretorio pai
     * @param name nome
     * @return arquivo, ou nullptr se o nome for invalido, ja existir ou faltar espaco
     * @author Érick Radmann
     */
    static VfsNode* createFile(VfsNode* parentDir, const char* name);
    /**
     * @brief Cria um diretorio.
     * @param parentDir diretorio pai
     * @param name nome
     * @return diretorio, ou nullptr nos mesmos casos de createFile
     * @author Érick Radmann
     */
    static VfsNode* createDirectory(VfsNode* parentDir, const char* name);
    /**
     * @brief Cria um dispositivo.
     * @param parentDir diretorio pai
     * @param name nome
     * @param readFn gera o conteudo, ou nullptr
     * @param writeFn recebe dados, ou nullptr
     * @param arg valor repassado as funcoes
     * @return dispositivo, ou nullptr em caso de falha
     * @author Érick Radmann
     */
    static VfsNode* createDevice(VfsNode* parentDir, const char* name, void (*readFn)(u32),
                                 bool (*writeFn)(u32, const u8*, u32), u32 arg);

    /**
     * @brief Valida o nome de um no.
     *
     * 1 a 63 caracteres, sem '/', diferente de "." e ".."
     * @param name nome
     * @return true se for valido
     * @author Érick Radmann
     */
    static bool isValidName(const char* name);

    /**
     * @brief Remove um no.
     *
     * remove arquivo ou diretorio vazio
     * @param node no do sistema de arquivos
     * @return false se for do sistema ou nao estiver vazio
     * @author Érick Radmann
     */
    static bool removeNode(VfsNode* node);
    /**
     * @brief Move ou renomeia um no.
     *
     * newName deve estar livre em newParent
     * @param node no do sistema de arquivos
     * @param newParent diretorio de destino
     * @param newName novo nome
     * @return false se o destino for invalido
     * @author Érick Radmann
     */
    static bool moveNode(VfsNode* node, VfsNode* newParent, const char* newName);
    /**
     * @brief Testa se um no esta dentro de outro.
     *
     * true se node == ancestor ou esta dentro dele
     * @param node no do sistema de arquivos
     * @param ancestor possivel ancestral
     * @return true se estiver
     * @author Érick Radmann
     */
    static bool isInside(const VfsNode* node, const VfsNode* ancestor);

    /**
     * @brief Nos em uso.
     * @return quantidade de nos, contando a raiz
     * @author Érick Radmann
     */
    static u32 usedNodes();

    /**
     * @brief Proximo no de uma arvore, em pre-ordem e sem recursao.
     * @param node no atual
     * @param root raiz do percurso
     * @param depth profundidade, atualizada a cada passo
     * @return proximo no, ou nullptr no fim
     * @author Érick Radmann
     */
    static VfsNode* nextInTree(VfsNode* node, VfsNode* root, u32* depth);

    /**
     * @brief Grava em um arquivo.
     *
     * leitura/escrita simples, todo o conteudo de uma vez (arquivos
     * pequenos - adequado para um kernel didatico rodando em SRAM)
     * @param file arquivo
     * @param data bytes de origem
     * @param length quantidade de bytes
     * @param append true adiciona ao final, false sobrescreve
     * @return bytes gravados, ou -1 se faltar memoria ou nao for arquivo
     * @author Érick Radmann
     */
    static s32 writeFile(VfsNode* file, const u8* data, u32 length, bool append);
    /**
     * @brief Le o inicio de um arquivo.
     * @param file arquivo
     * @param outBuffer destino
     * @param maxLength maximo de bytes
     * @return bytes lidos, ou -1 se nao for arquivo
     * @author Érick Radmann
     */
    static s32 readFile(VfsNode* file, u8* outBuffer, u32 maxLength);

    /**
     * @brief Monta o caminho absoluto de um no.
     * @param node no do sistema de arquivos
     * @param outBuffer destino
     * @param bufferSize tamanho do destino
     * @author Érick Radmann
     */
    static void buildFullPath(VfsNode* node, char* outBuffer, u32 bufferSize);

private:
    /**
     * @brief Procura um filho direto.
     * @param dir diretorio
     * @param name nome
     * @return filho, ou nullptr
     * @author Érick Radmann
     */
    static VfsNode* findChildByName(VfsNode* dir, const char* name);
    /**
     * @brief Pega um no livre do pool.
     * @return no, ou nullptr se o pool acabou
     * @author Érick Radmann
     */
    static VfsNode* allocNode();
    /**
     * @brief Cria e liga um no de qualquer tipo.
     * @param parentDir diretorio pai
     * @param name nome
     * @param type tipo do no
     * @return no, ou nullptr em caso de falha
     * @author Érick Radmann
     */
    static VfsNode* createNode(VfsNode* parentDir, const char* name, VfsNodeType type);
    /**
     * @brief Desliga um no da lista do pai (exige o lock).
     * @param node no do sistema de arquivos
     * @author Érick Radmann
     */
    static void unlink(VfsNode* node);

    static VfsNode nodePool[MAX_DIR_ENTRIES * 4];
    static u32 nodePoolUsed;
    static VfsNode* freeNodes;  /* nos removidos, ligados por nextSibling */
    static u32 freeNodeCount;
    static VfsNode* rootNode;
    static Spinlock vfsLock;
};
