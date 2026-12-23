/**
 * @file persist.cpp
 * @brief File copy implementation (API documented in persist.h).
 * @author Érick Radmann
 */

#include "persist.h"
#include "crc32.h"
#include "vfs.h"
#include "flashDriver.h"
#include "kernelHeap.h"

#define SLOT_BYTES 0x20000u
static const u32 slotAddress[2] = { 0x200000, 0x220000 };
#define MAGIC 0x3153464Du /* "MFS1" */
#define RECORD_DIRECTORY 1u
#define RECORD_HAS_MODE  2u /* missing in copies made by older kernels */

/**
 * @brief Header of a slot; written last.
 * @author Érick Radmann
 */
struct Header {
    u32 magic;
    u32 sequence; /* the highest is the newest */
    u32 length;
    u32 crc;      /* of sequence, length and the contents */
};

/**
 * @brief Header of each file or directory, followed by the path and the data.
 * @author Érick Radmann
 */
struct Record {
    u32 kind; /* RECORD_..., with the mode at bit 8 and the owner at bit 20 */
    u32 pathLength;
    u32 dataLength;
};

/**
 * @brief CRC of a written slot.
 * @param slot slot 0 or 1
 * @param header header already read
 * @return computed CRC
 * @author Érick Radmann
 */
static u32 slotCrc(u32 slot, const Header& header) {
    u8 chunk[64];
    u32 crc = crc32(0, &header.sequence, 8);
    for (u32 at = 0; at < header.length; at += sizeof(chunk)) {
        u32 n = header.length - at < sizeof(chunk) ? header.length - at : sizeof(chunk);
        FlashDriver::read(slotAddress[slot] + sizeof(Header) + at, chunk, n);
        crc = crc32(crc, chunk, n);
    }
    return crc;
}

/**
 * @brief Finds the newest valid copy.
 * @param header receives the header
 * @return slot, or -1 if none is valid
 * @author Érick Radmann
 */
static s32 findLatest(Header* header) {
    s32 best = -1;
    for (u32 slot = 0; slot < 2; slot++) {
        Header h;
        FlashDriver::read(slotAddress[slot], (u8*)&h, sizeof(h));
        if (h.magic != MAGIC || h.length > SLOT_BYTES - sizeof(Header)) continue;
        if (slotCrc(slot, h) != h.crc) continue;
        if (best < 0 || h.sequence > header->sequence) {
            best = (s32)slot;
            *header = h;
        }
    }
    return best;
}

/**
 * @brief Tells whether a node must be saved.
 * @param node file system node
 * @return true for files and directories created outside /tmp
 * @author Érick Radmann
 */
static bool shouldSave(const VfsNode* node) {
    return node->type != VfsNodeType::Device && !node->builtin &&
           !Vfs::isInside(node, Vfs::resolvePath(Vfs::getRoot(), "/tmp"));
}

/**
 * @brief Sequential writer that erases each sector when it enters it.
 * @author Érick Radmann
 */
struct Writer {
    u32 address;
    u32 crc;
    bool ok;

    /**
     * @brief Writes bytes and updates the CRC.
     * @param data bytes
     * @param length number of bytes
     * @author Érick Radmann
     */
    void put(const void* data, u32 length) {
        crc = crc32(crc, data, length);
        const u8* p = (const u8*)data;
        while (ok && length > 0) {
            u32 room = FlashDriver::SECTOR_SIZE - address % FlashDriver::SECTOR_SIZE;
            u32 n = length < room ? length : room;
            if (room == FlashDriver::SECTOR_SIZE) ok = FlashDriver::eraseSector(address);
            ok = ok && FlashDriver::write(address, p, n);
            address += n;
            p += n;
            length -= n;
        }
    }
};

Persist::Result Persist::save() {
    if (!FlashDriver::init()) return Result::NoFlash;
    char path[MAX_PATH_LEN];
    VfsNode* root = Vfs::getRoot();

    Header header = { MAGIC, 0, 0, 0 };
    s32 latest = findLatest(&header);
    header.magic = MAGIC;
    header.sequence++;
    header.length = 0;
    u32 depth = 0;
    for (VfsNode* n = root; n != nullptr; n = Vfs::nextInTree(n, root, &depth)) {
        if (!shouldSave(n)) continue;
        Vfs::buildFullPath(n, path, MAX_PATH_LEN);
        u32 pathLength = 0;
        while (path[pathLength] != '\0') pathLength++;
        header.length += sizeof(Record) + pathLength + n->dataSize;
    }
    if (header.length > SLOT_BYTES - sizeof(Header)) return Result::TooBig;

    u32 slot = latest == 0 ? 1 : 0;
    /* the first sector holds the header, written only at the end */
    bool erased = FlashDriver::eraseSector(slotAddress[slot]);
    Writer writer = { slotAddress[slot] + sizeof(Header), crc32(0, &header.sequence, 8), erased };
    depth = 0;
    for (VfsNode* n = root; n != nullptr; n = Vfs::nextInTree(n, root, &depth)) {
        if (!shouldSave(n)) continue;
        Vfs::buildFullPath(n, path, MAX_PATH_LEN);
        Record record = { (n->type == VfsNodeType::Directory ? RECORD_DIRECTORY : 0) | RECORD_HAS_MODE | (u32)n->mode << 8 | (u32)n->owner << 20,
                          0, n->dataSize };
        while (path[record.pathLength] != '\0') record.pathLength++;
        writer.put(&record, sizeof(record));
        writer.put(path, record.pathLength);
        writer.put(n->dataBuffer, n->dataSize);
    }
    header.crc = writer.crc;
    if (!writer.ok || slotCrc(slot, header) != header.crc) return Result::WriteError;
    if (!FlashDriver::write(slotAddress[slot], (const u8*)&header, sizeof(header))) return Result::WriteError;
    return Result::Ok;
}

bool Persist::load() {
    if (!FlashDriver::init()) return false;
    Header header = {};
    s32 slot = findLatest(&header);
    if (slot < 0) return false;

    u32 at = slotAddress[slot] + sizeof(Header);
    u32 end = at + header.length;
    while (at + sizeof(Record) <= end) {
        Record record;
        FlashDriver::read(at, (u8*)&record, sizeof(record));
        at += sizeof(record);
        if (record.pathLength >= MAX_PATH_LEN || record.pathLength > end - at || record.dataLength > end - at - record.pathLength) return false;
        bool isDirectory = (record.kind & RECORD_DIRECTORY) != 0;
        char path[MAX_PATH_LEN];
        FlashDriver::read(at, (u8*)path, record.pathLength);
        path[record.pathLength] = '\0';
        at += record.pathLength;

        /* a parent directory always comes before its children */
        u32 nameAt = record.pathLength;
        while (nameAt > 0 && path[nameAt - 1] != '/') nameAt--;
        VfsNode* node = Vfs::resolvePath(Vfs::getRoot(), path);
        if (node == nullptr && nameAt > 0) {
            path[nameAt - 1] = '\0';
            VfsNode* parent = nameAt == 1 ? Vfs::getRoot() : Vfs::resolvePath(Vfs::getRoot(), path);
            node = isDirectory ? Vfs::createDirectory(parent, path + nameAt)
                                      : Vfs::createFile(parent, path + nameAt);
        }
        if (node != nullptr && (record.kind & RECORD_HAS_MODE) != 0) {
            node->mode = record.kind >> 8 & 0777;
            node->owner = record.kind >> 20 & 1;
        }
        if (!isDirectory && node != nullptr) {
            u8* data = kernelHeapAlloc(record.dataLength, 4);
            if (data == nullptr) return false;
            FlashDriver::read(at, data, record.dataLength);
            Vfs::writeFile(node, data, record.dataLength, false);
            kernelHeapFree(data);
        }
        at += record.dataLength;
    }
    return true;
}
