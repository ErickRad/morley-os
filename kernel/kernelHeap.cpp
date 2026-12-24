/**
 * @file kernelHeap.cpp
 * @brief First-fit heap that merges free blocks.
 * @author Érick Radmann
 */

#include "kernelHeap.h"
#include "spinlock.h"

/**
 * @brief Header stored before each block.
 * @author Érick Radmann
 */
struct HeapBlockHeader {
    u32 size;              /* usable size (without the header) */
    bool isFree;
    HeapBlockHeader* next;
    HeapBlockHeader* prev;
};

static HeapBlockHeader* heapListHead = nullptr;
static Spinlock heapLock;
static u32 totalUsed = 0;

#define HEAP_HEADER_SIZE (sizeof(HeapBlockHeader))
#define HEAP_MIN_SPLIT_SIZE 32

extern "C" void kernelHeapInit(u8* heapStart, u32 heapSize) {
    heapListHead = (HeapBlockHeader*)heapStart;
    heapListHead->size = heapSize - HEAP_HEADER_SIZE;
    heapListHead->isFree = true;
    heapListHead->next = nullptr;
    heapListHead->prev = nullptr;
    totalUsed = 0;
}

extern "C" void kernelHeapAdd(u8* start, u32 size) {
    IrqSafeLockGuard guard(heapLock);
    HeapBlockHeader* last = heapListHead;
    while (last->next != nullptr) last = last->next;
    HeapBlockHeader* block = (HeapBlockHeader*)start;
    *block = { size - (u32)HEAP_HEADER_SIZE, true, nullptr, last };
    last->next = block;
}

/**
 * @brief Tells whether the next block is free and in the same region, right after this one.
 * @param block heap block
 * @return true if the two can become one
 * @author Érick Radmann
 */
static bool canGrow(const HeapBlockHeader* block) {
    return block->next != nullptr && block->next->isFree && (const u8*)block + HEAP_HEADER_SIZE + block->size == (const u8*)block->next;
}

/**
 * @brief Rounds up.
 * @param value value
 * @param alignment power of 2
 * @return aligned value
 * @author Érick Radmann
 */
static u32 alignUp(u32 value, u32 alignment) {
    return (value + (alignment - 1)) & ~(alignment - 1);
}

static const HeapPlace* avoided;
static u32 avoidedCount = 0;

extern "C" void kernelHeapAvoid(const HeapPlace* places, u32 count) {
    avoided = places;
    avoidedCount = count;
}

/**
 * @brief Tells whether a block would prevent a place from being taken.
 * @param start address of the data
 * @param size bytes
 * @param place place
 * @return true if so
 * @author Érick Radmann
 */
static bool disturbs(u32 start, u32 size, const HeapPlace& place) {
    /* the header of the place goes right before it; if there is more room, it must be enough for a free block */
    u32 limit = place.start - HEAP_HEADER_SIZE;
    return start < place.end && start + size != limit && start + size + HEAP_HEADER_SIZE > limit;
}

/**
 * @brief Divides a block in two; the second one is free.
 * @param block heap block, larger than size + HEAP_HEADER_SIZE
 * @param size bytes that remain in the first one
 * @author Érick Radmann
 */
static void cut(HeapBlockHeader* block, u32 size) {
    HeapBlockHeader* newBlock = (HeapBlockHeader*)((u8*)block + HEAP_HEADER_SIZE + size);
    newBlock->size = block->size - size - HEAP_HEADER_SIZE;
    newBlock->isFree = true;
    newBlock->next = block->next;
    newBlock->prev = block;
    if (block->next != nullptr) block->next->prev = newBlock;
    block->next = newBlock;
    block->size = size;
}

/**
 * @brief Leaves a block with the size needed, if what remains is enough for another useful one.
 * @param block heap block
 * @param size bytes needed
 * @author Érick Radmann
 */
static void split(HeapBlockHeader* block, u32 size) {
    if (block->size >= size + HEAP_HEADER_SIZE + HEAP_MIN_SPLIT_SIZE) cut(block, size);
}

/**
 * @brief Puts data in a free block; what is before it, if anything, becomes another free block.
 * @param block free block
 * @param start address of the data, at the start of the block or at least HEAP_HEADER_SIZE after it
 * @param size bytes needed after start
 * @author Érick Radmann
 */
static void occupy(HeapBlockHeader* block, u32 start, u32 size) {
    u32 before = start - ((u32)block + HEAP_HEADER_SIZE);
    if (before > 0) {
        cut(block, before - HEAP_HEADER_SIZE);
        block = block->next;
    }
    split(block, size);
    block->isFree = false;
    totalUsed += block->size;
}

extern "C" bool kernelHeapTake(const HeapPlace* place) {
    IrqSafeLockGuard guard(heapLock);
    for (HeapBlockHeader* block = heapListHead; block != nullptr; block = block->next) {
        u32 first = (u32)block + HEAP_HEADER_SIZE;
        if (!block->isFree || place->end > first + block->size) continue;
        if (place->start != first && place->start < first + HEAP_HEADER_SIZE) continue;
        occupy(block, place->start, place->end - place->start);
        return true;
    }
    return false;
}

/**
 * @brief Allocates memory in the first block where it fits.
 * @param size bytes
 * @param alignment power of 2
 * @param count how many of the avoided places to keep away from, while there is other room
 * @return aligned pointer, or nullptr if there is no room
 * @author Érick Radmann
 */
static u8* allocate(u32 size, u32 alignment, u32 count) {
    size = alignUp(size, 4); /* keeps every header aligned */

    IrqSafeLockGuard guard(heapLock);
    for (;; count = 0) {
        for (HeapBlockHeader* block = heapListHead; block != nullptr; block = block->next) {
            if (!block->isFree) continue;
            u32 first = (u32)block + HEAP_HEADER_SIZE, data = first;
            u32 start = alignUp(first, alignment);
            for (u32 i = 0; i < count; i++) {
                if (!disturbs(start, size, avoided[i])) continue;
                data = start = alignUp(avoided[i].end + HEAP_HEADER_SIZE, alignment < 16 ? 16 : alignment);
            }
            if (start + size > first + block->size) continue;
            occupy(block, data, start - data + size);
            return (u8*)start;
        }
        if (count == 0) return nullptr; /* out of memory */
    }
}

extern "C" u8* kernelHeapAlloc(u32 size, u32 alignment) {
    return allocate(size, alignment == 0 ? 4 : alignment, avoidedCount);
}

extern "C" u8* kernelHeapBorrow(u32 size) { return allocate(size, 4, 0); }

/**
 * @brief Merges the block with the next one, if that is free.
 * @param block heap block
 * @author Érick Radmann
 */
static void tryCoalesceWithNext(HeapBlockHeader* block) {
    if (canGrow(block)) {
        HeapBlockHeader* nextBlock = block->next;
        block->size += HEAP_HEADER_SIZE + nextBlock->size;
        block->next = nextBlock->next;
        if (nextBlock->next != nullptr) {
            nextBlock->next->prev = block;
        }
    }
}

extern "C" bool kernelHeapResize(u8* ptr, u32 size) {
    if (ptr == nullptr) return false;
    size = alignUp(size, 4);

    IrqSafeLockGuard guard(heapLock);
    HeapBlockHeader* block = heapListHead;
    while (block != nullptr && (block->isFree || ptr != (u8*)block + HEAP_HEADER_SIZE)) block = block->next;
    if (block == nullptr) return false;
    u32 before = block->size;
    u32 available = before + (canGrow(block) ? HEAP_HEADER_SIZE + block->next->size : 0);
    if (available < size) return false;
    for (u32 i = 0; i < avoidedCount; i++) { /* the caller moves to another block instead */
        if (disturbs((u32)ptr, size, avoided[i]) && !disturbs((u32)ptr, before, avoided[i])) return false;
    }
    tryCoalesceWithNext(block);
    split(block, size);
    totalUsed += block->size - before;
    return true;
}

extern "C" void kernelHeapFree(u8* ptr) {
    if (ptr == nullptr) return;

    IrqSafeLockGuard guard(heapLock);

    /* walks the list looking for the block whose data area contains ptr,
       since there may be alignment padding between the header and ptr */
    HeapBlockHeader* block = heapListHead;
    while (block != nullptr) {
        u8* dataStart = (u8*)block + HEAP_HEADER_SIZE;
        u8* dataEnd = dataStart + block->size;
        if (!block->isFree && ptr >= dataStart && ptr < dataEnd) {
            block->isFree = true;
            if (totalUsed >= block->size) {
                totalUsed -= block->size;
            }
            tryCoalesceWithNext(block);
            if (block->prev != nullptr && block->prev->isFree) {
                tryCoalesceWithNext(block->prev);
            }
            return;
        }
        block = block->next;
    }
}

extern "C" u32 kernelHeapFreeBytes() {
    IrqSafeLockGuard guard(heapLock);
    u32 free = 0;
    HeapBlockHeader* block = heapListHead;
    while (block != nullptr) {
        if (block->isFree) free += block->size;
        block = block->next;
    }
    return free;
}

extern "C" u32 kernelHeapUsedBytes() {
    IrqSafeLockGuard guard(heapLock);
    return totalUsed;
}
