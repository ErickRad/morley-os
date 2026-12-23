/**
 * @file vfs.h
 * @brief In-memory file system.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"
#include "spinlock.h"

/**
 * @brief Node types.
 * @author Érick Radmann
 */
enum class VfsNodeType : u8 {
    File = 0,
    Directory = 1,
    Device = 2      /* contents produced/consumed by functions (/dev, /proc, /bin) */
};

/**
 * @brief File, directory or device.
 * @author Érick Radmann
 */
struct VfsNode {
    const char* name;      /* Device: constant text; the others: memory of the heap */
    VfsNode* parent;
    VfsNode* firstChild;   /* if Directory: first child of the linked list */
    VfsNode* nextSibling;  /* next sibling in the parent directory's linked list */

    u32 dataSize;          /* 0 if it is not a File */
    /* the first of each pair is only for a File, the second only for a Device (nullptr = operation not supported) */
    union {
        u8* dataBuffer;
        void (*readFn)(u32 arg);
    };
    union {
        u32 dataCapacity;
        bool (*writeFn)(u32 arg, const u8* data, u32 length);
    };
    u16 deviceArg;

    VfsNodeType type;
    bool builtin;          /* created at boot: cannot be removed or moved */
    u8 owner;              /* Vfs::ROOT or Vfs::MORLEY */
    u16 mode;              /* permissions, as in chmod: 0644 */
};

/**
 * @brief File tree kept in RAM.
 * @author Érick Radmann
 */
class Vfs {
public:
    static const u8 ROOT = 0, MORLEY = 1; /* users */
    static u8 user;                       /* who is using the shell; owns what is created */

    /**
     * @brief Tells whether the current user may use a node.
     * @param node file system node
     * @param permission 4 to read, 2 to write
     * @return true if allowed; root always is
     * @author Érick Radmann
     */
    static bool isAllowed(const VfsNode* node, u32 permission);

    /**
     * @brief Creates the root directory.
     * @author Érick Radmann
     */
    static void init();

    /**
     * @brief Root directory.
     * @return node of "/"
     * @author Érick Radmann
     */
    static VfsNode* getRoot();

    /**
     * @brief Looks up a path.
     *
     * resolves a path that is absolute or relative to the given 'cwd'.
     * returns nullptr if not found
     * @param cwd current directory
     * @param path absolute or relative path
     * @return node found, or nullptr
     * @author Érick Radmann
     */
    static VfsNode* resolvePath(VfsNode* cwd, const char* path);

    /**
     * @brief Creates an empty file.
     * @param parentDir parent directory
     * @param name name
     * @return file, or nullptr if the name is invalid, already exists or there is no room
     * @author Érick Radmann
     */
    static VfsNode* createFile(VfsNode* parentDir, const char* name);
    /**
     * @brief Creates a directory.
     * @param parentDir parent directory
     * @param name name
     * @return directory, or nullptr in the same cases as createFile
     * @author Érick Radmann
     */
    static VfsNode* createDirectory(VfsNode* parentDir, const char* name);
    /**
     * @brief Creates a device.
     * @param parentDir parent directory
     * @param name name, which must remain valid: it is not copied
     * @param readFn produces the contents, or nullptr
     * @param writeFn receives data, or nullptr
     * @param arg value passed to the functions
     * @return device, or nullptr on failure
     * @author Érick Radmann
     */
    static VfsNode* createDevice(VfsNode* parentDir, const char* name, void (*readFn)(u32),
                                 bool (*writeFn)(u32, const u8*, u32), u16 arg);

    /**
     * @brief Validates a node name.
     *
     * 1 to 63 characters, without '/', other than "." and ".."
     * @param name name
     * @return true if valid
     * @author Érick Radmann
     */
    static bool isValidName(const char* name);

    /**
     * @brief Removes a node.
     *
     * removes a file or an empty directory
     * @param node file system node
     * @return false if it belongs to the system or is not empty
     * @author Érick Radmann
     */
    static bool removeNode(VfsNode* node);
    /**
     * @brief Moves or renames a node.
     *
     * newName must be free in newParent
     * @param node file system node
     * @param newParent destination directory
     * @param newName new name
     * @return false if the destination is invalid
     * @author Érick Radmann
     */
    static bool moveNode(VfsNode* node, VfsNode* newParent, const char* newName);
    /**
     * @brief Tests whether a node is inside another.
     *
     * true if node == ancestor or is inside it
     * @param node file system node
     * @param ancestor possible ancestor
     * @return true if it is
     * @author Érick Radmann
     */
    static bool isInside(const VfsNode* node, const VfsNode* ancestor);

    /**
     * @brief Nodes in use.
     * @return number of nodes, counting the root
     * @author Érick Radmann
     */
    static u32 usedNodes();

    /**
     * @brief Next node of a tree, in pre-order and without recursion.
     * @param node current node
     * @param root root of the walk
     * @param depth depth, updated at every step
     * @return next node, or nullptr at the end
     * @author Érick Radmann
     */
    static VfsNode* nextInTree(VfsNode* node, VfsNode* root, u32* depth);

    /**
     * @brief Writes to a file.
     *
     * simple read/write of the whole contents at once (small
     * files - suitable for a teaching kernel running in SRAM)
     * @param file file
     * @param data source bytes
     * @param length number of bytes
     * @param append true adds to the end, false overwrites
     * @return bytes written, or -1 if memory is short or it is not a file
     * @author Érick Radmann
     */
    static s32 writeFile(VfsNode* file, const u8* data, u32 length, bool append);
    /**
     * @brief Replaces the contents of a file with a buffer, without copying it.
     * @param file file
     * @param buffer memory from kernelHeapAlloc, which now belongs to the file
     * @param length bytes in use, at least 1
     * @author Érick Radmann
     */
    static void giveBuffer(VfsNode* file, u8* buffer, u32 length);
    /**
     * @brief Reads the beginning of a file.
     * @param file file
     * @param outBuffer destination
     * @param maxLength maximum number of bytes
     * @return bytes read, or -1 if it is not a file
     * @author Érick Radmann
     */
    static s32 readFile(VfsNode* file, u8* outBuffer, u32 maxLength);

    /**
     * @brief Builds the absolute path of a node.
     * @param node file system node
     * @param outBuffer destination
     * @param bufferSize destination size
     * @author Érick Radmann
     */
    static void buildFullPath(VfsNode* node, char* outBuffer, u32 bufferSize);

private:
    /**
     * @brief Finds a direct child.
     * @param dir directory
     * @param name name
     * @return child, or nullptr
     * @author Érick Radmann
     */
    static VfsNode* findChildByName(VfsNode* dir, const char* name);
    /**
     * @brief Allocates an empty node, still outside the tree.
     * @param type node type
     * @return node, or nullptr if there is no memory
     * @author Érick Radmann
     */
    static VfsNode* allocNode(VfsNodeType type);
    /**
     * @brief Creates and links a node of any type.
     * @param parentDir parent directory
     * @param name name
     * @param type node type
     * @return node, or nullptr on failure
     * @author Érick Radmann
     */
    static VfsNode* createNode(VfsNode* parentDir, const char* name, VfsNodeType type);
    /**
     * @brief Unlinks a node from its parent's list (requires the lock).
     * @param node file system node
     * @author Érick Radmann
     */
    static void unlink(VfsNode* node);

    static u32 nodeCount;
    static VfsNode* rootNode;
    static Spinlock vfsLock;
};
