/**
 * @file vfs.cpp
 * @brief File system implementation (API documented in vfs.h).
 * @author Érick Radmann
 */

#include "vfs.h"
#include "kernelHeap.h"

#define DEVICES_PER_BLOCK 16u

u32 Vfs::nodeCount = 0;
VfsNode* Vfs::rootNode = nullptr;
Spinlock Vfs::vfsLock;
u8 Vfs::user = Vfs::ROOT;

bool Vfs::isAllowed(const VfsNode* node, u32 permission) {
    return user == ROOT || ((node->owner == user ? node->mode >> 6 : node->mode) & permission) != 0;
}

/**
 * @brief Copies text, cutting it at the limit.
 * @param dst destination
 * @param src source
 * @param maxLen destination size, including the final zero
 * @author Érick Radmann
 */
static void copyStringBounded(char* dst, const char* src, u32 maxLen) {
    u32 i = 0;
    while (src[i] != '\0' && i < maxLen - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

/**
 * @brief Compares two strings.
 * @param a first string
 * @param b second string
 * @return true if they are equal
 * @author Érick Radmann
 */
static bool stringsEqual(const char* a, const char* b) {
    while (*a != '\0' && *b != '\0') {
        if (*a != *b) return false;
        a++;
        b++;
    }
    return *a == *b;
}

/**
 * @brief Length of a string.
 * @param s zero-terminated text
 * @return characters, without the final zero
 * @author Érick Radmann
 */
static u32 stringLength(const char* s) {
    u32 len = 0;
    while (s[len] != '\0') len++;
    return len;
}

void Vfs::init() {
    rootNode = allocNode(VfsNodeType::Directory);
    rootNode->name = "/";
    rootNode->builtin = true;
    rootNode->mode = 0755;
}

VfsNode* Vfs::getRoot() {
    return rootNode;
}

VfsNode* Vfs::allocNode(VfsNodeType type) {
    static VfsNode* block;
    static u32 left;
    VfsNode* node;
    if (type != VfsNodeType::Device) {
        node = (VfsNode*)kernelHeapAlloc(sizeof(VfsNode), 4);
    } else {
        /* devices are never removed: together they need a single heap header */
        if (left == 0) {
            block = (VfsNode*)kernelHeapAlloc(DEVICES_PER_BLOCK * sizeof(VfsNode), 4);
            if (block == nullptr) return nullptr;
            left = DEVICES_PER_BLOCK;
        }
        node = &block[--left];
    }
    if (node == nullptr) return nullptr;
    *node = {};
    node->type = type;
    nodeCount++;
    return node;
}

/**
 * @brief Copies a name to the heap.
 * @param name valid name
 * @return copy, or nullptr if there is no memory
 * @author Érick Radmann
 */
static const char* keepName(const char* name) {
    u32 size = stringLength(name) + 1;
    char* copy = (char*)kernelHeapAlloc(size, 4);
    if (copy != nullptr) copyStringBounded(copy, name, size);
    return copy;
}

VfsNode* Vfs::findChildByName(VfsNode* dir, const char* name) {
    if (dir == nullptr || dir->type != VfsNodeType::Directory) return nullptr;
    VfsNode* child = dir->firstChild;
    while (child != nullptr) {
        if (stringsEqual(child->name, name)) {
            return child;
        }
        child = child->nextSibling;
    }
    return nullptr;
}

VfsNode* Vfs::resolvePath(VfsNode* cwd, const char* path) {
    if (path == nullptr || path[0] == '\0') return cwd;

    VfsNode* current = (path[0] == '/') ? rootNode : cwd;
    u32 pos = (path[0] == '/') ? 1 : 0;

    char segment[MAX_FILENAME_LEN];

    while (path[pos] != '\0') {
        u32 segLen = 0;
        while (path[pos] != '\0' && path[pos] != '/' && segLen < MAX_FILENAME_LEN - 1) {
            segment[segLen++] = path[pos++];
        }
        segment[segLen] = '\0';
        if (path[pos] != '\0' && path[pos] != '/') return nullptr; /* name too long */
        if (path[pos] == '/') pos++;

        if (segLen == 0) continue;

        if (stringsEqual(segment, ".")) {
            continue;
        }
        if (stringsEqual(segment, "..")) {
            if (current->parent != nullptr) {
                current = current->parent;
            }
            continue;
        }

        if (current->type != VfsNodeType::Directory) {
            return nullptr;
        }

        VfsNode* next = findChildByName(current, segment);
        if (next == nullptr) {
            return nullptr;
        }
        current = next;
    }

    return current;
}

bool Vfs::isValidName(const char* name) {
    if (stringsEqual(name, ".") || stringsEqual(name, "..")) return false;
    u32 len = 0;
    for (; name[len] != '\0'; len++) {
        if (name[len] == '/') return false;
    }
    return len > 0 && len < MAX_FILENAME_LEN;
}

VfsNode* Vfs::createNode(VfsNode* parentDir, const char* name, VfsNodeType type) {
    IrqSafeLockGuard guard(vfsLock);

    if (parentDir == nullptr || parentDir->type != VfsNodeType::Directory) return nullptr;
    if (!isValidName(name) || findChildByName(parentDir, name) != nullptr) return nullptr;

    VfsNode* node = allocNode(type);
    if (node == nullptr) return nullptr;

    node->name = type == VfsNodeType::Device ? name : keepName(name);
    if (node->name == nullptr) {
        kernelHeapFree((u8*)node);
        nodeCount--;
        return nullptr;
    }
    node->owner = user;
    node->mode = type == VfsNodeType::Directory ? 0755 : 0644;
    node->parent = parentDir;
    node->nextSibling = parentDir->firstChild;
    parentDir->firstChild = node;
    return node;
}

VfsNode* Vfs::createFile(VfsNode* parentDir, const char* name) {
    return createNode(parentDir, name, VfsNodeType::File);
}

VfsNode* Vfs::createDirectory(VfsNode* parentDir, const char* name) {
    return createNode(parentDir, name, VfsNodeType::Directory);
}

VfsNode* Vfs::createDevice(VfsNode* parentDir, const char* name, void (*readFn)(u32),
                           bool (*writeFn)(u32, const u8*, u32), u16 arg) {
    VfsNode* node = createNode(parentDir, name, VfsNodeType::Device);
    if (node == nullptr) return nullptr;
    node->readFn = readFn;
    node->writeFn = writeFn;
    node->deviceArg = arg;
    node->builtin = true;
    return node;
}

void Vfs::unlink(VfsNode* node) {
    VfsNode** link = &node->parent->firstChild;
    while (*link != node) link = &(*link)->nextSibling;
    *link = node->nextSibling;
}

bool Vfs::removeNode(VfsNode* node) {
    IrqSafeLockGuard guard(vfsLock);

    if (node == nullptr || node->builtin || node->firstChild != nullptr) return false;
    unlink(node);
    kernelHeapFree(node->dataBuffer);
    kernelHeapFree((u8*)node->name);
    kernelHeapFree((u8*)node);
    nodeCount--;
    return true;
}

bool Vfs::isInside(const VfsNode* node, const VfsNode* ancestor) {
    for (; node != nullptr; node = node->parent) {
        if (node == ancestor) return true;
    }
    return false;
}

bool Vfs::moveNode(VfsNode* node, VfsNode* newParent, const char* newName) {
    IrqSafeLockGuard guard(vfsLock);

    if (node->builtin || newParent->type != VfsNodeType::Directory) return false;
    if (!isValidName(newName) || findChildByName(newParent, newName) != nullptr) return false;
    if (isInside(newParent, node)) return false; /* directory into itself */
    const char* name = keepName(newName);
    if (name == nullptr) return false;
    unlink(node);
    kernelHeapFree((u8*)node->name);
    node->name = name;
    node->parent = newParent;
    node->nextSibling = newParent->firstChild;
    newParent->firstChild = node;
    return true;
}

VfsNode* Vfs::nextInTree(VfsNode* node, VfsNode* root, u32* depth) {
    if (node->firstChild != nullptr) {
        (*depth)++;
        return node->firstChild;
    }
    while (node != root) {
        if (node->nextSibling != nullptr) return node->nextSibling;
        node = node->parent;
        (*depth)--;
    }
    return nullptr;
}

u32 Vfs::usedNodes() {
    return nodeCount;
}

s32 Vfs::writeFile(VfsNode* file, const u8* data, u32 length, bool append) {
    IrqSafeLockGuard guard(vfsLock);

    if (file == nullptr || file->type != VfsNodeType::File) return -1;

    u32 writeOffset = append ? file->dataSize : 0;
    u32 requiredCapacity = writeOffset + length;

    if (requiredCapacity > file->dataCapacity) {
        u8* newBuffer = kernelHeapAlloc(requiredCapacity, 4);
        if (newBuffer == nullptr) return -1;

        if (file->dataBuffer != nullptr) {
            for (u32 i = 0; i < file->dataSize; i++) {
                newBuffer[i] = file->dataBuffer[i];
            }
            kernelHeapFree(file->dataBuffer);
        }
        file->dataBuffer = newBuffer;
        file->dataCapacity = requiredCapacity;
    }

    for (u32 i = 0; i < length; i++) {
        file->dataBuffer[writeOffset + i] = data[i];
    }

    if (!append) {
        file->dataSize = length;
    } else {
        file->dataSize = writeOffset + length;
    }

    return (s32)length;
}

void Vfs::giveBuffer(VfsNode* file, u8* buffer, u32 length) {
    kernelHeapResize(buffer, length); /* returns what is left */
    IrqSafeLockGuard guard(vfsLock);
    kernelHeapFree(file->dataBuffer);
    file->dataBuffer = buffer;
    file->dataSize = file->dataCapacity = length;
}

s32 Vfs::readFile(VfsNode* file, u8* outBuffer, u32 maxLength) {
    IrqSafeLockGuard guard(vfsLock);

    if (file == nullptr || file->type != VfsNodeType::File) return -1;

    u32 toCopy = file->dataSize < maxLength ? file->dataSize : maxLength;
    for (u32 i = 0; i < toCopy; i++) {
        outBuffer[i] = file->dataBuffer[i];
    }
    return (s32)toCopy;
}

void Vfs::buildFullPath(VfsNode* node, char* outBuffer, u32 bufferSize) {
    if (node == nullptr) {
        copyStringBounded(outBuffer, "/", bufferSize);
        return;
    }

    /* collects the names from the node up to the root, then reverses them on output */
    const VfsNode* chain[64];
    u32 depth = 0;
    const VfsNode* n = node;
    while (n != nullptr && depth < 64) {
        chain[depth++] = n;
        n = n->parent;
    }

    if (depth == 1) {
        copyStringBounded(outBuffer, "/", bufferSize);
        return;
    }

    u32 pos = 0;
    /* walks from the root (index depth-1, excluded because it is "/") to the node (index 0) */
    for (s32 i = (s32)depth - 2; i >= 0; i--) {
        u32 nameLen = stringLength(chain[i]->name);
        if (pos + 1 + nameLen >= bufferSize) break;
        outBuffer[pos++] = '/';
        for (u32 j = 0; j < nameLen; j++) {
            outBuffer[pos++] = chain[i]->name[j];
        }
    }
    outBuffer[pos] = '\0';
}
